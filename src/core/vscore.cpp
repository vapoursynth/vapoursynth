/*
* Copyright (c) 2012-2020 Fredrik Mellbin
*
* This file is part of VapourSynth.
*
* VapourSynth is free software; you can redistribute it and/or
* modify it under the terms of the GNU Lesser General Public
* License as published by the Free Software Foundation; either
* version 2.1 of the License, or (at your option) any later version.
*
* VapourSynth is distributed in the hope that it will be useful,
* but WITHOUT ANY WARRANTY; without even the implied warranty of
* MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
* Lesser General Public License for more details.
*
* You should have received a copy of the GNU Lesser General Public
* License along with VapourSynth; if not, write to the Free Software
* Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA 02110-1301 USA
*/

#include "vscore.h"
#include "lockorder.h"
#include "VSHelper4.h"
#include "version.h"
#include "cpufeatures.h"
#include "vsvulkanframe.h"
#include <cstddef>
#include <cstdlib>
#include <cassert>
#include <queue>
#include <bitset>
#include <fstream>

#ifdef VS_TARGET_CPU_X86
#include "x86utils.h"
#endif

// Internal filter headers
#include "internalfilters.h"
#include "vstiled.h"

using namespace vsh;

static inline bool isAlpha(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

static inline bool isAlphaNumUnderscore(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
}

static bool isValidIdentifier(const std::string &s) {
    size_t len = s.length();
    if (!len)
        return false;

    if (!isAlpha(s[0]))
        return false;
    for (size_t i = 1; i < len; i++)
        if (!isAlphaNumUnderscore(s[i]))
            return false;
    return true;
}

#ifdef VS_TARGET_OS_WINDOWS
const std::filesystem::path VSCore::libraryExtension = std::filesystem::u8path(".dll");
#elif defined(VS_TARGET_OS_DARWIN)
const std::filesystem::path VSCore::libraryExtension = std::filesystem::u8path(".dylib");
#else
const std::filesystem::path VSCore::libraryExtension = std::filesystem::u8path(".so");
#endif

VSFrameContext::VSFrameContext(NodeOutputKey key, const PVSFrameContext &notify) :
    refcount(1), reqOrder(notify->reqOrder), external(false), lockOnOutput(true), reserveThread(false), frameDone(nullptr),  userData(nullptr), key(key), frameContext() {
    notifyCtxList.push_back(notify);
}

VSFrameContext::VSFrameContext(int n, VSNode *node, VSFrameDoneCallback frameDone, void *userData, bool lockOnOutput, bool reserveThread) :
    refcount(1), reqOrder(0), external(true), lockOnOutput(lockOnOutput), reserveThread(reserveThread), frameDone(frameDone), userData(userData), key(node, n), frameContext() {
}

bool VSFrameContext::setError(const std::string &errorMsg) {
    bool prevState = error;
    error = true;
    if (!prevState)
        errorMessage = errorMsg;
    return prevState;
}

///////////////

VSFunction::VSFunction(VSPublicFunction func, void *userData, VSFreeFunctionData freeFunction, VSCore *core) : refcount(1), func(func), userData(userData), freeFunction(freeFunction), core(core) {
}

VSFunction::~VSFunction() {
    if (freeFunction)
        freeFunction(userData);
}

void VSFunction::call(const VSMap *in, VSMap *out) {
    func(in, out, userData, core, &vs_internal_vsapi);
}

///////////////

VSPlaneData::VSPlaneData(size_t dataSize, vs::MemoryUse &mem) noexcept : refcount(1), mem(&mem), size(dataSize + 2 * VSFrame::guardSpace) {
    data = mem.allocate(size);
    assert(data);
    if (!data)
        VS_FATAL_ERROR("Failed to allocate memory for plane. Out of memory.");

#ifdef VS_FRAME_GUARD
    for (size_t i = 0; i < VSFrame::guardSpace / sizeof(VS_FRAME_GUARD_PATTERN); i++) {
        reinterpret_cast<uint32_t *>(data)[i] = VS_FRAME_GUARD_PATTERN;
        reinterpret_cast<uint32_t *>(data + size - VSFrame::guardSpace)[i] = VS_FRAME_GUARD_PATTERN;
    }
#endif
}

VSPlaneData::VSPlaneData(VSVulkanPlane *plane, VSVulkanDevice *device, size_t dataSize) noexcept
    : refcount(1), mem(nullptr), data(nullptr), size(dataSize), gpu(plane), gpuDevice(device) {
    gpuDevice->addRef();
}

VSPlaneData::VSPlaneData(const VSPlaneData &d) noexcept : refcount(1), mem(d.mem), size(d.size) {
    if (d.gpu)
        VS_FATAL_ERROR("Copy on write of GPU resident planes is not implemented");
    data = mem->allocate(size);
    assert(data);
    if (!data)
        VS_FATAL_ERROR("Failed to allocate memory for plane in copy constructor. Out of memory.");

    memcpy(data, d.data, size);
}

VSPlaneData::~VSPlaneData() {
    if (gpu) {
        /* Only once the producer is known finished: an allocation failure inside the wait
           establishes nothing, and a region recycled under a live read is the one outcome
           worth leaking a buffer to avoid. The accounting is left alone with the buffer, so
           the totals keep describing what is really still held. */
        const bool finished = waitPlaneHost(*gpuDevice, *gpu) || gpuDevice->deviceLost();
        if (finished) {
            /* Buffer before device: returning the region keeps MemoryUse alive until this
               point, so the accounting always lands in live memory. */
            gpuDevice->destroyBuffer(gpu->buffer);
            delete gpu; /* releases every timeline its pairs named */
            gpuDevice->release();
        }
        /* Otherwise none of the three goes. The buffer stays because a submission may still be
           reading it. The plane stays with it, because deleting it releases the producer
           timeline, and the plane can hold that timeline's last reference -- one a filter
           created and published with setGPUPlaneProducer, then dropped -- so the semaphore
           would be destroyed while the very submission keeping the buffer alive is still going
           to signal it. And the device reference stays with both, so nothing left here outlives
           the device it belongs to. All three are the trade the exec pool's give-up path makes
           with its own timeline. */
    } else {
        mem->deallocate(data);
    }
}

bool VSPlaneData::unique() noexcept {
    return (refcount == 1);
}

void VSPlaneData::add_ref() noexcept {
    ++refcount;
}

void VSPlaneData::release() noexcept {
    if (!--refcount)
        delete this;
}

///////////////

void VSFrame::setAllocationInfo() noexcept {
    VSNode *currentNode = core->currentProcessingNode;

    if (contentType == mtVideo) {
        char fmtname[32];
        core->getVideoFormatName(format.vf, fmtname);
        if (currentNode)
            debugAllocationInfo = "Video frame #" + std::to_string(allocationSeq++) + " (" + std::string(fmtname) + " " + std::to_string(width) + "x" + std::to_string(height) + ") allocated by " + currentNode->getName();
        else
            debugAllocationInfo = "Video frame #" + std::to_string(allocationSeq++) + " (" + std::string(fmtname) + " " + std::to_string(width) + "x" + std::to_string(height) + ") allocated by <unknown>";
    } else {
        if (currentNode)
            debugAllocationInfo = "Audio frame #" + std::to_string(allocationSeq++) + " (" + std::to_string(width) + ") allocated by " + currentNode->getName();
        else
            debugAllocationInfo = "Audio frame #" + std::to_string(allocationSeq++) + " (" + std::to_string(width) + ") allocated by <unknown>";
    }
    std::lock_guard<std::mutex> lock(core->frameRefMutex);
    core->frameRefs.insert(this);
}

void VSFrame::checkVideoFrameFormat(const VSVideoFormat &f, int width, int height, VSCore *core) noexcept {
    /* The format goes first, since the size checks read its subsampling. getVideoFormatByID(0)
       succeeds with the all zero undefined format, which would make a frame without planes. */
    if (f.colorFamily == cfUndefined)
        core->logFatal("Error in frame creation: the format is undefined, which only describes clips whose format varies");
    if (!VSCore::isValidVideoFormat(f))
        core->logFatal("Error in frame creation: invalid video format (color family " + std::to_string(f.colorFamily) + ", sample type " + std::to_string(f.sampleType) +
            ", " + std::to_string(f.bitsPerSample) + " bits in " + std::to_string(f.bytesPerSample) + " bytes, subsampling " + std::to_string(f.subSamplingW) + "/" +
            std::to_string(f.subSamplingH) + ", " + std::to_string(f.numPlanes) + " planes)");
    if (width <= 0 || height <= 0)
        core->logFatal("Error in frame creation: dimensions are negative (" + std::to_string(width) + "x" + std::to_string(height) + ")");
    if (width % (1 << f.subSamplingW) || height % (1 << f.subSamplingH))
        core->logFatal("Error in frame creation: dimensions (" + std::to_string(width) + "x" + std::to_string(height) + ") are not a multiple of the format's subsampling");
}

static void checkAudioFrameFormat(const VSAudioFormat &f, int numSamples, VSCore *core) {
    if (!VSCore::isValidAudioFormat(f))
        core->logFatal("Error in frame creation: invalid audio format (sample type " + std::to_string(f.sampleType) + ", " + std::to_string(f.bitsPerSample) + " bits in " +
            std::to_string(f.bytesPerSample) + " bytes, channel layout " + std::to_string(f.channelLayout) + ", " + std::to_string(f.numChannels) + " channels)");
    /* Every channel gets a slot of VS_AUDIO_FRAME_SAMPLES samples, so a longer frame would
       write into the next channel's slot and past the end of the last one. */
    if (numSamples <= 0 || numSamples > VS_AUDIO_FRAME_SAMPLES)
        core->logFatal("Error in frame creation: bad number of samples (" + std::to_string(numSamples) + "), an audio frame holds 1 to " + std::to_string(VS_AUDIO_FRAME_SAMPLES));
}

VSFrame::VSFrame(const VSVideoFormat &f, int width, int height, const VSFrame *propSrc, VSCore *core) noexcept : refcount(1), contentType(mtVideo), width(width), height(height), properties(propSrc ? &propSrc->properties : nullptr, true), core(core) {
    frameRefDebug = core->enableFrameRefDebug;

    checkVideoFrameFormat(f, width, height, core);

    format.vf = f;
    numPlanes = format.vf.numPlanes;

    stride[0] = (static_cast<ptrdiff_t>(width) * f.bytesPerSample + (alignment - 1)) & ~(alignment - 1);

    if (numPlanes == 3) {
        ptrdiff_t plane23 = (static_cast<ptrdiff_t>(width >> format.vf.subSamplingW) * format.vf.bytesPerSample + (alignment - 1)) & ~(alignment - 1);
        stride[1] = plane23;
        stride[2] = plane23;
    } else {
        stride[1] = 0;
        stride[2] = 0;
    }

    data[0] = new VSPlaneData(stride[0] * height, *core->memory);
    if (numPlanes == 3) {
        size_t size23 = stride[1] * (height >> format.vf.subSamplingH);
        data[1] = new VSPlaneData(size23, *core->memory);
        data[2] = new VSPlaneData(size23, *core->memory);
    }

    if (frameRefDebug)
        setAllocationInfo();
}

VSFrame::VSFrame(const VSVideoFormat &f, int width, int height, const VSFrame *propSrc, VSCore *core, [[maybe_unused]] bool gpuFrame, bool uploadTarget) noexcept
    : refcount(1), contentType(mtVideo), width(width), height(height), properties(propSrc ? &propSrc->properties : nullptr, true), core(core) {
    assert(gpuFrame);
    gpuResident = true;
    frameRefDebug = core->enableFrameRefDebug;

    checkVideoFrameFormat(f, width, height, core);

    format.vf = f;
    numPlanes = format.vf.numPlanes;

    /* Identical stride math to the CPU constructor, which is what keeps uploads flat copies. */
    stride[0] = (static_cast<ptrdiff_t>(width) * format.vf.bytesPerSample + (alignment - 1)) & ~(alignment - 1);
    if (numPlanes == 3) {
        ptrdiff_t plane23 = (static_cast<ptrdiff_t>(width >> format.vf.subSamplingW) * format.vf.bytesPerSample + (alignment - 1)) & ~(alignment - 1);
        stride[1] = plane23;
        stride[2] = plane23;
    } else {
        stride[1] = 0;
        stride[2] = 0;
    }

    std::string vulkanError;
    VSVulkanDevice *dev = core->vulkanDevice(vulkanError);
    if (!dev)
        core->logFatal("GPU frame requested but no Vulkan device: " + vulkanError);
    const bool exportable = !(uploadTarget && dev->plainUploadTargets());

    for (int i = 0; i < numPlanes; i++) {
        uint32_t pw = static_cast<uint32_t>(i ? width >> format.vf.subSamplingW : width);
        uint32_t ph = static_cast<uint32_t>(i ? height >> format.vf.subSamplingH : height);
        auto *plane = new VSVulkanPlane();
        if (!createGPUPlane(*dev, pw, ph, format.vf.bytesPerSample, stride[i], exportable, *plane, vulkanError)) {
            delete plane;
            core->logFatal("Failed to allocate a GPU plane: " + vulkanError);
        }
        data[i] = new VSPlaneData(plane, dev, static_cast<size_t>(stride[i]) * ph);
    }

    if (frameRefDebug)
        setAllocationInfo();
}

VSFrame::VSFrame(const VSVideoFormat &f, int width, int height, const VSFrame * const *planeSrc, const int *plane, const VSFrame *propSrc, VSCore *core) noexcept : refcount(1), contentType(mtVideo), width(width), height(height), properties(propSrc ? &propSrc->properties : nullptr, true), core(core) {
    frameRefDebug = core->enableFrameRefDebug;

    checkVideoFrameFormat(f, width, height, core);

    format.vf = f;
    numPlanes = format.vf.numPlanes;

    stride[0] = (static_cast<ptrdiff_t>(width) * format.vf.bytesPerSample + (alignment - 1)) & ~(alignment - 1);

    if (numPlanes == 3) {
        ptrdiff_t plane23 = (static_cast<ptrdiff_t>(width >> format.vf.subSamplingW) * format.vf.bytesPerSample + (alignment - 1)) & ~(alignment - 1);
        stride[1] = plane23;
        stride[2] = plane23;
    } else {
        stride[1] = 0;
        stride[2] = 0;
    }

    bool residencySet = false;
    for (int i = 0; i < numPlanes; i++) {
        if (planeSrc[i]) {
            if (!residencySet) {
                gpuResident = planeSrc[i]->gpuResident;
                residencySet = true;
            } else if (planeSrc[i]->gpuResident != gpuResident) {
                core->logFatal("Error in frame creation: mixing GPU and CPU resident source planes in one frame");
            }
        }
    }

    for (int i = 0; i < numPlanes; i++) {
        if (planeSrc[i]) {
            if (planeSrc[i]->contentType != mtVideo)
                core->logFatal("Error in frame creation: the source of plane " + std::to_string(i) + " is not a video frame");
            if (plane[i] < 0 || plane[i] >= planeSrc[i]->format.vf.numPlanes)
                core->logFatal("Error in frame creation: plane " + std::to_string(plane[i]) + " does not exist in the source frame");
            if (planeSrc[i]->getHeight(plane[i]) != getHeight(i) || planeSrc[i]->getWidth(plane[i]) != getWidth(i))
                core->logFatal("Error in frame creation: dimensions of plane " + std::to_string(plane[i]) + " do not match. Source: " + std::to_string(planeSrc[i]->getWidth(plane[i])) + "x" + std::to_string(planeSrc[i]->getHeight(plane[i])) + "; destination: " + std::to_string(getWidth(i)) + "x" + std::to_string(getHeight(i)));
            if (planeSrc[i]->format.vf.bytesPerSample != format.vf.bytesPerSample || planeSrc[i]->format.vf.sampleType != format.vf.sampleType)
                core->logFatal("Error in frame creation: plane " + std::to_string(plane[i]) + " of the source frame stores " +
                    std::to_string(planeSrc[i]->format.vf.bytesPerSample) + " byte " + (planeSrc[i]->format.vf.sampleType == stFloat ? std::string("float") : std::string("integer")) +
                    " samples but the destination frame stores " + std::to_string(format.vf.bytesPerSample) + " byte " +
                    (format.vf.sampleType == stFloat ? std::string("float") : std::string("integer")) + " samples; a plane can only be shared between frames with the same sample storage");
            data[i] = planeSrc[i]->data[plane[i]];
            data[i]->add_ref();
        } else if (gpuResident) {
            uint32_t pw = static_cast<uint32_t>(i ? width >> format.vf.subSamplingW : width);
            uint32_t ph = static_cast<uint32_t>(i ? height >> format.vf.subSamplingH : height);
            std::string vulkanError;
            VSVulkanDevice *dev = core->vulkanDevice(vulkanError);
            if (!dev)
                core->logFatal("GPU frame requested but no Vulkan device: " + vulkanError);
            auto *gpuPlane = new VSVulkanPlane();
            if (!createGPUPlane(*dev, pw, ph, format.vf.bytesPerSample, stride[i], true, *gpuPlane, vulkanError)) {
                delete gpuPlane;
                core->logFatal("Failed to allocate a GPU plane: " + vulkanError);
            }
            data[i] = new VSPlaneData(gpuPlane, dev, static_cast<size_t>(stride[i]) * ph);
        } else {
            if (i == 0) {
                data[i] = new VSPlaneData(stride[i] * height, *core->memory);
            } else {
                data[i] = new VSPlaneData(stride[i] * (height >> format.vf.subSamplingH), *core->memory);
            }
        }
    }

    if (frameRefDebug)
        setAllocationInfo();
}

VSFrame::VSFrame(const VSAudioFormat &f, int numSamples, const VSFrame *propSrc, VSCore *core) noexcept
    : refcount(1), contentType(mtAudio), properties(propSrc ? &propSrc->properties : nullptr, true), core(core) {
    frameRefDebug = core->enableFrameRefDebug;

    checkAudioFrameFormat(f, numSamples, core);

    format.af = f;
    numPlanes = format.af.numChannels;

    width = numSamples;

    stride[0] = format.af.bytesPerSample * VS_AUDIO_FRAME_SAMPLES;

    data[0] = new VSPlaneData(stride[0] * format.af.numChannels, *core->memory);

    if (frameRefDebug)
        setAllocationInfo();
}

VSFrame::VSFrame(const VSAudioFormat &f, int numSamples, const VSFrame * const *channelSrc, const int *channel, const VSFrame *propSrc, VSCore *core) noexcept
    : refcount(1), contentType(mtAudio), properties(propSrc ? &propSrc->properties : nullptr, true), core(core) {
    frameRefDebug = core->enableFrameRefDebug;

    checkAudioFrameFormat(f, numSamples, core);

    format.af = f;
    numPlanes = format.af.numChannels;

    width = numSamples;

    stride[0] = format.af.bytesPerSample * VS_AUDIO_FRAME_SAMPLES;

    data[0] = new VSPlaneData(stride[0] * format.af.numChannels, *core->memory);

    for (int i = 0; i < numPlanes; i++) {
        if (channelSrc[i]) {
            if (channelSrc[i]->contentType != mtAudio)
                core->logFatal("Error in frame creation: the source of channel " + std::to_string(i) + " is not an audio frame");
            if (channel[i] < 0 || channel[i] >= channelSrc[i]->format.af.numChannels)
                core->logFatal("Error in frame creation: channel " + std::to_string(channel[i]) + " does not exist in the source frame");
            if (channelSrc[i]->getFrameLength() != getFrameLength())
                core->logFatal("Error in frame creation: length of frame does not match. Source: " + std::to_string(channelSrc[i]->getFrameLength()) + "; destination: " + std::to_string(getFrameLength()));
            if (channelSrc[i]->format.af.bytesPerSample != format.af.bytesPerSample || channelSrc[i]->format.af.sampleType != format.af.sampleType)
                core->logFatal("Error in frame creation: channel " + std::to_string(channel[i]) + " of the source frame stores " +
                    std::to_string(channelSrc[i]->format.af.bytesPerSample) + " byte " + (channelSrc[i]->format.af.sampleType == stFloat ? std::string("float") : std::string("integer")) +
                    " samples but the destination frame stores " + std::to_string(format.af.bytesPerSample) + " byte " +
                    (format.af.sampleType == stFloat ? std::string("float") : std::string("integer")) + " samples; a channel can only be copied between frames with the same sample storage");
            memcpy(getWritePtr(i), channelSrc[i]->getReadPtr(channel[i]), getFrameLength() * format.af.bytesPerSample);
        }
    }

    if (frameRefDebug)
        setAllocationInfo();
}

VSFrame::VSFrame(const VSFrame &f) noexcept : refcount(1), properties(nullptr, true), core(f.core) {
    frameRefDebug = f.frameRefDebug;
    contentType = f.contentType;
    gpuResident = f.gpuResident;
    data[0] = f.data[0];
    data[1] = f.data[1];
    data[2] = f.data[2];
    data[0]->add_ref();
    if (data[1]) {
        data[1]->add_ref();
        data[2]->add_ref();
    }
    format = f.format;
    numPlanes = f.numPlanes;
    width = f.width;
    height = f.height;
    stride[0] = f.stride[0];
    stride[1] = f.stride[1];
    stride[2] = f.stride[2];
    properties = f.properties;

    if (frameRefDebug)
        setAllocationInfo();
}

VSFrame::~VSFrame() {
    /* The copy lives on while requests still hold it. */
    if (VSFrame *copy = foreignCopy.load(std::memory_order_relaxed))
        copy->release();
    data[0]->release();
    if (data[1]) {
        data[1]->release();
        data[2]->release();
    }

    if (frameRefDebug) {
        std::lock_guard<std::mutex> lock(core->frameRefMutex);
        core->frameRefs.erase(this);
    }
}

ptrdiff_t VSFrame::getStride(int plane) const {
    assert(contentType == mtVideo);
    // numPlanes is the channel count for audio frames and can exceed the array size
    if (plane < 0 || plane >= numPlanes || plane >= 3)
        return 0;
    return stride[plane];
}

const uint8_t *VSFrame::getReadPtr(int plane) const {
    if (plane < 0 || plane >= numPlanes)
        return nullptr;

    if (gpuResident)
        return nullptr;

    if (contentType == mtVideo)
        return data[plane]->data + guardSpace;
    else
        return data[0]->data + guardSpace + plane * stride[0];
}

uint8_t *VSFrame::getWritePtr(int plane) {
    if (plane < 0 || plane >= numPlanes)
        return nullptr;

    if (gpuResident)
        return nullptr;

    // copy the plane data if this isn't the only reference
    if (contentType == mtVideo) {
        if (!data[plane]->unique()) {
            VSPlaneData *old = data[plane];
            data[plane] = new VSPlaneData(*data[plane]);
            old->release();
        }

        return data[plane]->data + guardSpace;
    } else {
        if (!data[0]->unique()) {
            VSPlaneData *old = data[0];
            data[0] = new VSPlaneData(*data[0]);
            old->release();
        }

        return data[0]->data + guardSpace + plane * stride[0];
    }
}

/* A foreign API may write only a plane nobody has written, of a frame whose sole reference the
   exporter holds: a new frame it has not returned yet. The first export hands such a plane over
   until a frame containing it is returned or cached (takeBackForeignPlanes), with no release,
   since contents nobody wrote need not survive the foreign side's first access. The holder tests
   come first, so only a sole holder ever reads the written flag. Only a plane still the core's
   moves, so an input's terminal state never turns into a fresh hand-over, whatever its written
   flag says. */
void VSFrame::handPlaneToForeign(int plane) const {
    if (!gpuResident || plane < 0 || plane >= numPlanes || plane >= 3)
        return;
    VSVulkanPlane *gpu = data[plane]->gpu;
    if (gpu && refcount == 1 && data[plane]->unique() && !gpu->written &&
            gpu->handOff.load(std::memory_order_acquire) == VSVulkanPlane::HandOff::Core) {
        /* Written from here on, whatever the foreign side does: a plane taken back with no pair
           published must not look fresh to whoever exports it next and be handed over twice. */
        gpu->written = true;
        gpu->handOff.store(VSVulkanPlane::HandOff::Foreign, std::memory_order_release);
    }
}

/* takeBackForeignPlanes' walk: every plane still handed over, in this frame and in the video frames
   its properties hold (audio frames never carry properties), nested ones included, each plane once
   and each frame once, since a frame can be stored in its own properties. */
void VSFrame::collectForeignPlanes(std::vector<VSVulkanPlane *> &planes, std::vector<const VSFrame *> &visited) const {
    if (std::find(visited.begin(), visited.end(), this) != visited.end())
        return;
    visited.push_back(this);
    if (gpuResident) {
        for (int p = 0; p < numPlanes && p < 3; p++) {
            VSVulkanPlane *gpu = data[p]->gpu;
            if (gpu && gpu->handedOver() && std::find(planes.begin(), planes.end(), gpu) == planes.end())
                planes.push_back(gpu);
        }
    }
    properties.forEachVideoFrame([&](const VSFrame *f) { f->collectForeignPlanes(planes, visited); });
}

/* The return side of a hand-off, when a filter returns a frame or passes it to cacheFrame, before
   anything else can see it: every plane in it still handed to a foreign API, and in the frames its
   properties hold, is acquired back, whoever else holds the frame or shares the plane, since the
   pair records make republishing under them safe. Exactly one take-back acquires a plane: each
   claims what is still Foreign under the device's hand-off lock, acquires it with nothing held and
   settles it, then waits for any plane another take-back is acquiring, since this frame may not
   go out before that plane's pair names the acquire. A failed acquire hands its planes back to
   Foreign, for whoever waits on them to try in turn.

   Only fresh planes a foreign API wrote come back. A plane of an input getExportableFrameFilter
   handed over never does: the frame holding it is refused instead, whether it is the input
   itself, a frame sharing its planes, or one holding it in its properties. Such a plane is read only, and a
   copy may be shared with other requests whose foreign reads the core cannot see, so taking it back
   would pull it from under them; refused before anything is claimed, which leaves every plane as it
   was. */
bool VSFrame::takeBackForeignPlanes(std::string &errorMessage) const {
    /* Nothing is handed over on a core whose device never came up, and the common frame -- no
       plane handed over, no frame in its properties -- is settled without allocating. A CPU frame
       goes through too, for the GPU frames its properties may hold. */
    VSVulkanDevice *dev = core->vulkanDeviceIfUp();
    if (!dev || (foreignOwnedPlane() < 0 && !properties.holdsVideoFrames()))
        return true;
    std::vector<VSVulkanPlane *> planes;
    std::vector<const VSFrame *> visited;
    collectForeignPlanes(planes, visited);
    if (planes.empty())
        return true;
    for (const VSVulkanPlane *gpu : planes) {
        if (gpu->handOff.load(std::memory_order_acquire) == VSVulkanPlane::HandOff::Input) {
            errorMessage = "it holds a plane of an input taken with getExportableFrameFilter, and such inputs never go "
                "back to the core, unlike new frames and frames taken with getFrameFilter";
            return false;
        }
    }
    /* Taking planes back takes one of the core's contexts, and waiting for one while holding
       another is the cycle I26 rules out: refused every time, as getExportableFrameFilter refuses
       it, rather than only when the hand-off ring happens to be full. */
    dev->failIfHoldingForeignContext(nullptr, "Taking back planes handed to a foreign API, on returning or caching a frame,");
    using HandOff = VSVulkanPlane::HandOff;
    for (;;) {
        std::vector<VSVulkanPlane *> claimed;
        bool othersAcquiring = false;
        {
            std::lock_guard<std::mutex> lock(dev->handOffMutex());
            VS_LOCK_HELD(vsLockHandOff);
            for (VSVulkanPlane *gpu : planes) {
                const HandOff state = gpu->handOff.load(std::memory_order_relaxed);
                if (state == HandOff::Foreign) {
                    gpu->handOff.store(HandOff::Acquiring, std::memory_order_relaxed);
                    claimed.push_back(gpu);
                } else if (state == HandOff::Acquiring) {
                    othersAcquiring = true;
                }
            }
        }
        if (!claimed.empty()) {
            VSVulkanTransfer *transfer = core->vulkanTransfer(errorMessage);
            const bool acquired = transfer && transfer->acquireFromForeign(claimed.data(), claimed.size(), errorMessage);
            {
                std::lock_guard<std::mutex> lock(dev->handOffMutex());
                VS_LOCK_HELD(vsLockHandOff);
                for (VSVulkanPlane *gpu : claimed)
                    gpu->handOff.store(acquired ? HandOff::Core : HandOff::Foreign, std::memory_order_release);
            }
            dev->handOffCv().notify_all();
            if (!acquired)
                return false;
        }
        if (!othersAcquiring)
            return true;
        /* Then look again: an acquire that failed left its planes Foreign for this one to claim. */
        std::unique_lock<std::mutex> lock(dev->handOffMutex());
        VS_LOCK_HELD(vsLockHandOff);
        dev->handOffCv().wait(lock, [&] {
            return std::none_of(planes.begin(), planes.end(), [](const VSVulkanPlane *gpu) {
                return gpu->handOff.load(std::memory_order_relaxed) == HandOff::Acquiring;
            });
        });
    }
}

int VSFrame::foreignOwnedPlane() const {
    if (!gpuResident)
        return -1;
    for (int p = 0; p < numPlanes && p < 3; p++) {
        if (data[p]->gpu && data[p]->gpu->handedOver())
            return p;
    }
    return -1;
}

/* Everything else would put a plane the core's queues, or other frames, may read into a foreign
   API's hands with no transfer. The holder tests come before the written flag, as in
   handPlaneToForeign. */
bool VSFrame::planeExportable(int plane) const {
    if (!gpuResident || plane < 0 || plane >= numPlanes || plane >= 3)
        return false;
    const VSVulkanPlane *gpu = data[plane]->gpu;
    if (!gpu)
        return false;
    const VSVulkanPlane::HandOff state = gpu->handOff.load(std::memory_order_acquire);
    return state == VSVulkanPlane::HandOff::Foreign || state == VSVulkanPlane::HandOff::Input ||
        (refcount == 1 && data[plane]->unique() && !gpu->written);
}

static void VS_CC releasePreparedSource(void *frame) {
    static_cast<VSFrame *>(frame)->release();
}

/* The planes are handed over with their contents, which is the release half of the transfer
   handPlaneToForeign skips. In place when nothing but the caller's frame context holds the frame,
   which then becomes the caller's, and its planes are exportable at all, which an upload's may
   not be (VSVulkanDevice::plainUploadTargets); otherwise into a copy, since releasing planes others
   read would leave their contents undefined for them. Properties come along unprepared: an _Alpha
   frame stays shared.

   Either way the planes are read only and never come back to the core's queues
   (takeBackForeignPlanes refuses them), so one copy serves every request of this frame, from any
   filter: it is linked here and lives as long as this frame, or the requests still holding it,
   and a temporal filter's taps cost one copy per source frame instead of one per request. Readers
   finish before letting go of it, or record their completion (addPlaneReader). */
VSFrame *VSFrame::prepareForForeign(std::string &errorMessage) const {
    VSVulkanTransfer *transfer = core->vulkanTransfer(errorMessage);
    if (!transfer)
        return nullptr;

    /* A copy an earlier request linked. The link's reference keeps it alive and goes only with
       this frame, which the caller's frame context holds, so a reference of the caller's own can
       be added with no lock. */
    if (VSFrame *existing = foreignCopy.load(std::memory_order_acquire)) {
        existing->add_ref();
        return existing;
    }

    bool inPlace = refcount == 1;
    for (int p = 0; p < numPlanes; p++) {
        const VSVulkanAllocator::Block *block = data[p]->gpu->buffer.poolBlock;
        inPlace = inPlace && data[p]->unique() && block && block->exportable;
    }

    if (inPlace) {
        VSVulkanPlane *planes[3] = {};
        for (int p = 0; p < numPlanes; p++)
            planes[p] = data[p]->gpu;
        if (!transfer->releaseToForeign(planes, numPlanes, errorMessage))
            return nullptr;
        for (int p = 0; p < numPlanes; p++)
            planes[p]->handOff.store(VSVulkanPlane::HandOff::Input, std::memory_order_release);
        VSFrame *self = const_cast<VSFrame *>(this);
        self->add_ref();
        return self;
    }

    VSFrame *copy = new VSFrame(format.vf, width, height, this, core, true);
    const VSVulkanPlane *sources[3] = {};
    VSVulkanPlane *copies[3] = {};
    VkDeviceSize sourceBytes = 0;
    for (int p = 0; p < numPlanes; p++) {
        sources[p] = data[p]->gpu;
        copies[p] = copy->data[p]->gpu;
        sourceBytes += data[p]->gpu->buffer.poolSize;
    }
    VSFrame *source = const_cast<VSFrame *>(this);
    source->add_ref();
    if (!transfer->copyToForeign(sources, copies, numPlanes, releasePreparedSource, source, sourceBytes, errorMessage)) {
        copy->release();
        return nullptr;
    }
    for (int p = 0; p < numPlanes; p++)
        copies[p]->handOff.store(VSVulkanPlane::HandOff::Input, std::memory_order_release);

    /* Linked for the requests to come, the link keeping the reference the copy was made with,
       unless one running alongside linked its own copy first: then that one serves this request
       too, and this one goes once its copy is done, since its last reference waits out its
       planes. */
    VSFrame *linked = nullptr;
    if (!foreignCopy.compare_exchange_strong(linked, copy, std::memory_order_acq_rel, std::memory_order_acquire)) {
        copy->release();
        copy = linked;
    }
    copy->add_ref();
    return copy;
}

#ifdef VS_FRAME_GUARD
bool VSFrame::verifyGuardPattern() const {
    /* GPU planes carry no guard bands and no host pointer to inspect; out of bounds kernel
       writes are the driver's and the validation layer's jurisdiction. */
    if (gpuResident)
        return true;
    for (int p = 0; p < ((contentType == mtVideo) ? numPlanes : 1); p++) {
        for (size_t i = 0; i < guardSpace / sizeof(VS_FRAME_GUARD_PATTERN); i++) {
            if (reinterpret_cast<uint32_t *>(data[p]->data)[i] != VS_FRAME_GUARD_PATTERN ||
                reinterpret_cast<uint32_t *>(data[p]->data + data[p]->size - guardSpace)[i] != VS_FRAME_GUARD_PATTERN)
                return false;
        }
    }

    return true;
}
#endif

struct split1 {
    enum empties_t { empties_ok, no_empties };
};

template <typename Container>
Container& split(
    Container& result,
    const typename Container::value_type& s,
    const typename Container::value_type& delimiters,
    split1::empties_t empties = split1::empties_ok) {
    result.clear();
    size_t current;
    size_t next = -1;
    do {
        if (empties == split1::no_empties) {
            next = s.find_first_not_of(delimiters, next + 1);
            if (next == Container::value_type::npos) break;
            next -= 1;
        }
        current = next + 1;
        next = s.find_first_of(delimiters, current);
        result.push_back(s.substr(current, next - current));
    } while (next != Container::value_type::npos);
    return result;
}

void VSPluginFunction::parseArgString(const std::string &argString, std::vector<FilterArgument> &argsOut) {
    std::vector<std::string> argList;
    split(argList, argString, std::string(";"), split1::no_empties);

    argsOut.reserve(argList.size());
    for (const std::string &arg : argList) {
        std::vector<std::string> argParts;
        split(argParts, arg, std::string(":"), split1::no_empties);

        if (argParts.size() == 1 && argParts[0] == "any") {
            argsOut.emplace_back("", ptUnset, false, false, false);
            continue;
        }

        if (argParts.size() < 2)
            throw std::runtime_error("Invalid argument specifier '" + arg + "'. It appears to be incomplete.");

        bool arr = false;
        bool opt = false;
        bool empty = false;
        VSArgResidency residency = VSArgResidency::CPU;

        VSPropertyType type = ptUnset;
        const std::string &argName = argParts[0];
        std::string &typeName = argParts[1];

        if (typeName.length() > 2 && typeName.substr(typeName.length() - 2) == "[]") {
            typeName.resize(typeName.length() - 2);
            arr = true;
        }

        if (typeName == "int") {
            type = ptInt;
        } else if (typeName == "float") {
            type = ptFloat;
        } else if (typeName == "data") {
            type = ptData;
        } else if (typeName == "vnode") {
            type = ptVideoNode;
        } else if (typeName == "anode") {
            type = ptAudioNode;
        } else if (typeName == "vframe") {
            type = ptVideoFrame;
        } else if (typeName == "aframe") {
            type = ptAudioFrame;
        } else if (typeName == "func") {
            type = ptFunction;
        } else {
            throw std::runtime_error("Argument '" + argName + "' has invalid type '" + typeName + "'.");
        }

        for (size_t i = 2; i < argParts.size(); i++) {
            if (argParts[i] == "opt") {
                if (opt)
                    throw std::runtime_error("Argument '" + argName + "' has duplicate argument specifier '" + argParts[i] + "'");
                opt = true;
            } else if (argParts[i] == "empty") {
                if (empty)
                    throw std::runtime_error("Argument '" + argName + "' has duplicate argument specifier '" + argParts[i] + "'");
                empty = true;
            } else if (argParts[i] == "gpu" || argParts[i] == "all") {
                if (type != ptVideoNode && type != ptVideoFrame)
                    throw std::runtime_error("Argument '" + argName + "': residency modifier '" + argParts[i] + "' is only valid on vnode and vframe arguments");
                if (residency != VSArgResidency::CPU)
                    throw std::runtime_error("Argument '" + argName + "' has more than one residency modifier");
                residency = (argParts[i] == "gpu") ? VSArgResidency::GPU : VSArgResidency::All;
            } else {
                throw std::runtime_error("Argument '" + argName + "' has unknown argument modifier '" + argParts[i] + "'");
            }
        }

        if (!isValidIdentifier(argName))
            throw std::runtime_error("Argument name '" + argName + "' contains illegal characters.");

        if (empty && !arr)
            throw std::runtime_error("Argument '" + argName + "' is not an array. Only array arguments can have the empty flag set.");

        argsOut.emplace_back(argName, type, arr, empty, opt, residency);
    }
}

VSPluginFunction::VSPluginFunction(const std::string &name, const std::string &argString, const std::string &returnType, VSPublicFunction func, void *functionData, VSPlugin *plugin)
    : func(func), functionData(functionData), plugin(plugin), name(name), argString(argString), returnType(returnType) {
    parseArgString(argString, inArgs);
    if (returnType != "any")
        parseArgString(returnType, retArgs);
}

std::string VSPluginFunction::checkValues(const std::vector<FilterArgument> &fargs, const VSMap &m, const char *kind) {
    std::set<std::string> remainingValues;
    for (size_t i = 0; i < m.size(); i++)
        remainingValues.insert(m.key(i));

    for (const FilterArgument &fa : fargs) {
        // ptUnset as a declared type means any value is accepted beyond the explicitly listed ones
        if (fa.type == ptUnset) {
            // this will always be the last entry, therefore it's safe to clear out the remaining ones since they'll
            // already have been checked
            remainingValues.clear();
            continue;
        }

        int propType = vs_internal_vsapi.mapGetType(&m, fa.name.c_str());

        if (propType != ptUnset) {
            remainingValues.erase(fa.name);

            if (fa.type != propType)
                return std::string(kind) + " " + fa.name + " is not of the correct type";

            VSArrayBase *arr = m.find(fa.name);

            if (!fa.arr && arr->size() > 1)
                return std::string(kind) + " " + fa.name + " is not of array type but more than one value was supplied";

            if (!fa.empty && arr->size() < 1)
                return std::string(kind) + " " + fa.name + " does not accept empty arrays";

        } else if (!fa.opt) {
            return std::string(kind) + " " + fa.name + " is required";
        }
    }

    if (!remainingValues.empty()) {
        auto iter = remainingValues.cbegin();
        std::string s = *iter;
        ++iter;
        for (; iter != remainingValues.cend(); ++iter)
            s += ", " + *iter;
        return "no " + std::string(kind) + "(s) named " + s;
    }

    return {};
}

VSMap *VSPluginFunction::invoke(const VSMap &args) {
    VS_LOCK_BOUNDARY("a plugin function's invoke");
    VSMap *v = new VSMap;

    try {
        std::string mismatch = checkValues(inArgs, args, "argument");
        if (!mismatch.empty())
            throw VSException(name + ": " + mismatch);

        const VSMap *callArgs = &args;
        std::unique_ptr<VSMap> fixedArgs;
        for (const auto &fa : inArgs) {
            if (fa.type == ptVideoNode && fa.residency != VSArgResidency::All) {
                bool wantGPU = (fa.residency == VSArgResidency::GPU);
                int numElems = vs_internal_vsapi.mapNumElements(callArgs, fa.name.c_str());
                for (int i = 0; i < numElems; i++) {
                    VSNode *node = vs_internal_vsapi.mapGetNode(callArgs, fa.name.c_str(), i, nullptr);
                    bool mismatched = node->isGPUOutput() != wantGPU;
                    if (mismatched) {
                        std::string boundaryError;
                        VSNode *wrapped = plugin->core->wrapGPUBoundary(node, wantGPU, boundaryError);
                        if (!wrapped) {
                            vs_internal_vsapi.freeNode(node);
                            throw VSException(name + ": " + boundaryError);
                        }
                        if (!fixedArgs) {
                            fixedArgs = std::make_unique<VSMap>(&args);
                            callArgs = fixedArgs.get();
                        }
                        /* Rebuild the whole key since elements cannot be replaced in place. */
                        std::vector<VSNode *> nodes;
                        for (int j = 0; j < numElems; j++)
                            nodes.push_back(j == i ? wrapped : vs_internal_vsapi.mapGetNode(fixedArgs.get(), fa.name.c_str(), j, nullptr));
                        for (int j = 0; j < numElems; j++)
                            vs_internal_vsapi.mapConsumeNode(fixedArgs.get(), fa.name.c_str(), nodes[j], j == 0 ? maReplace : maAppend);
                        plugin->core->logMessage(mtInformation, name + ": automatically inserted " +
                            (wantGPU ? "GPUUpload" : "GPUDownload") + " for argument '" + fa.name + "'");
                    }
                    vs_internal_vsapi.freeNode(node);
                }
            } else if (fa.type == ptVideoFrame && fa.residency != VSArgResidency::All) {
                /* Frames cannot be coerced by inserting a transfer node, so a residency
                   mismatch fails at invoke instead of at first pixel access. */
                bool wantGPU = (fa.residency == VSArgResidency::GPU);
                int numElems = vs_internal_vsapi.mapNumElements(callArgs, fa.name.c_str());
                for (int i = 0; i < numElems; i++) {
                    const VSFrame *frame = vs_internal_vsapi.mapGetFrame(callArgs, fa.name.c_str(), i, nullptr);
                    bool mismatched = frame->isGPUResident() != wantGPU;
                    vs_internal_vsapi.freeFrame(frame);
                    if (mismatched)
                        throw VSException(name + ": argument '" + fa.name + "' expects a " +
                            (wantGPU ? "GPU resident frame but a CPU frame was passed" : "CPU frame but a GPU resident frame was passed"));
                }
            }
        }

        bool enableGraphInspection = plugin->core->enableGraphInspection;
        if (enableGraphInspection) {
            plugin->core->functionFrame = std::make_shared<VSFunctionFrame>(name, plugin->getID(), plugin->getNamespace(), new VSMap(&args), plugin->core->functionFrame);
        }
        func(callArgs, v, functionData, plugin->core, &vs_internal_vsapi);
        if (enableGraphInspection) {
            assert(plugin->core->functionFrame);
            plugin->core->functionFrame = plugin->core->functionFrame->next;
        }

        if (!v->hasError()) {
            for (const auto &ra : retArgs) {
                // a non-node under a vnode key is the return type mismatch warned about below
                if (ra.type != ptVideoNode || ra.residency == VSArgResidency::All || vs_internal_vsapi.mapGetType(v, ra.name.c_str()) != ptVideoNode)
                    continue;
                int numElems = vs_internal_vsapi.mapNumElements(v, ra.name.c_str());
                for (int i = 0; i < numElems; i++) {
                    VSNode *node = vs_internal_vsapi.mapGetNode(v, ra.name.c_str(), i, nullptr);
                    if (node->isGPUOutput() != (ra.residency == VSArgResidency::GPU))
                        plugin->core->logFatal(name + ": node returned under '" + ra.name + (ra.residency == VSArgResidency::GPU ?
                            "' is declared vnode:gpu but was not created with ffGPUOutput" :
                            "' was created with ffGPUOutput but is declared plain vnode"));
                    vs_internal_vsapi.freeNode(node);
                }
            }
        }

        // the declared return type can't be enforced retroactively without breaking existing plugins so only warn for now
        if (returnType != "any" && !v->hasError()) {
            std::string mismatch = checkValues(retArgs, *v, "return value");
            if (!mismatch.empty())
                plugin->core->logMessage(mtWarning, name + ": " + mismatch);
        }

    } catch (VSException &e) {
        vs_internal_vsapi.mapSetError(v, e.what());
    }

    return v;
}

const std::string &VSPluginFunction::getName() const {
    return name;
}

const std::string &VSPluginFunction::getArguments() const {
    return argString;
}

const std::string &VSPluginFunction::getReturnType() const {
    return returnType;
}

VSNode::VSNode(const std::string &name, const VSVideoInfo *vi, VSFilterGetFrame getFrame, VSFilterFree freeFunc, VSFilterMode filterMode, const VSFilterDependency *dependencies, int numDeps, void *instanceData, bool gpuOutput, const VSFusableFilter *fusable, VSCore *core) :
    refcount(1), nodeType(mtVideo), instanceData(instanceData), name(name), filterGetFrame(getFrame), freeFunc(freeFunc), filterMode(filterMode), gpuOutput(gpuOutput), fusable(fusable), core(core), serialFrame(-1), processingTime(0) {

    if (!core->isValidVideoInfo(*vi))
        throw VSException("The VSVideoInfo structure passed by " + name + " is invalid.");

    this->vi = *vi;

    core->filterInstanceCreated();

    const bool isMap = fusable && fusable->kind != VSFusableFilter::Kind::Tiled;
    this->dependencies.reserve(numDeps);
    for (int i = 0; i < numDeps; i++) {
        if (isMap)
            mapDepth = std::max(mapDepth, dependencies[i].source->mapDepth + 1);
        this->dependencies.push_back(dependencies[i]);
        dependencies[i].source->add_ref();
        dependencies[i].source->addConsumer(this, dependencies[i].requestPattern);
    }

    updateCacheState();
    registerCache();

    if (core->enableGraphInspection) {
        functionFrame = core->functionFrame;
    }
}

VSNode::VSNode(const std::string &name, const VSAudioInfo *ai, VSFilterGetFrame getFrame, VSFilterFree freeFunc, VSFilterMode filterMode, const VSFilterDependency *dependencies, int numDeps, void *instanceData, VSCore *core) :
    refcount(1), nodeType(mtAudio), instanceData(instanceData), name(name), filterGetFrame(getFrame), freeFunc(freeFunc), filterMode(filterMode), core(core), serialFrame(-1), processingTime(0) {

    if (!core->isValidAudioInfo(*ai))
        throw VSException("The VSAudioInfo structure passed by " + name + " is invalid.");

    this->ai = *ai;
    constexpr int64_t maxSamples = std::numeric_limits<int>::max() * static_cast<int64_t>(VS_AUDIO_FRAME_SAMPLES);
    if (this->ai.numSamples > maxSamples)
        throw VSException("Filter " + name + " specified " + std::to_string(this->ai.numSamples) + " output samples but " + std::to_string(maxSamples) + " samples is the upper limit");
    this->ai.numFrames = static_cast<int>((this->ai.numSamples + VS_AUDIO_FRAME_SAMPLES - 1) / VS_AUDIO_FRAME_SAMPLES);

    core->filterInstanceCreated();

    this->dependencies.reserve(numDeps);
    for (int i = 0; i < numDeps; i++) {
        this->dependencies.push_back(dependencies[i]);
        dependencies[i].source->add_ref();
        dependencies[i].source->addConsumer(this, dependencies[i].requestPattern);
    }

    updateCacheState();
    registerCache();

    if (core->enableGraphInspection) {
        functionFrame = core->functionFrame;
    }
}

VSNode::~VSNode() {
    unregisterCache();

    cache.clear();

    /* A map still counted as having its frames taken takes that back from its inputs. */
    if (frameTakers > 0)
        passOnFrameTakers(-1);

    for (auto &iter : dependencies) {
        iter.source->removeConsumer(this, iter.requestPattern);
        iter.source->release();
    }

    core->destroyFilterInstance(this);
}

/* Applies cacheEnabled to the core's set of caches, read again under cacheLock rather than
   passed in from under cacheMutex: two consumer changes on one node otherwise land their
   registrations in either order, and an enabled cache can stay out of the set until the next
   change. */
void VSNode::registerCache() {
    std::lock_guard<std::mutex> lock(core->cacheLock);
    VS_LOCK_HELD(vsLockCacheSet);
    if (cacheEnabled)
        core->caches.insert(this);
    else
        core->caches.erase(this);
}

void VSNode::unregisterCache() {
    std::lock_guard<std::mutex> lock(core->cacheLock);
    VS_LOCK_HELD(vsLockCacheSet);
    core->caches.erase(this);
}

void VSNode::updateCacheState() {
    if (!cacheOverride) {
        cacheEnabled = cacheForTrees || (fusable && requestedOutside) || (consumers.size() != 1) || (consumers.size() == 1 && consumers[0].requestPattern != rpStrictSpatial && consumers[0].requestPattern != rpNoFrameReuse);
        cacheLastOnly = !cacheForTrees && !(fusable && requestedOutside) && (consumers.size() == 1) && (consumers[0].requestPattern == rpFrameReuseLastOnly);

        if (!cacheEnabled)
            cache.clear();
    }
}

/* Whether this node, as a consumer of source, requests source's frames whole whatever tree it is
   part of. Never true for a map: it only requests them while its own frames are taken, which
   passOnFrameTakers tells its inputs. */
bool VSNode::takesFramesOf(const VSNode *source) const {
    if (!fusable)
        return true;
    for (size_t i = 0; i < fusable->inputs.size() && i < fusable->takesFrames.size(); i++)
        if (fusable->inputs[i] == source && fusable->takesFrames[i])
            return true;
    return false;
}

/* Whether this node is a frame map that never shows two frames next to each other. */
bool VSNode::showsFramesApart() const {
    return fusable && fusable->framesApart;
}

bool VSNode::framesTaken() {
    std::lock_guard<std::mutex> lock(cacheMutex);
    VS_LOCK_HELD(vsLockNodeCache);
    return frameTakers > 0;
}

void VSNode::changeFrameTakers(int delta) {
    bool before, after;
    {
        std::lock_guard<std::mutex> lock(cacheMutex);
        VS_LOCK_HELD(vsLockNodeCache);
        before = frameTakers > 0;
        frameTakers += delta;
        after = frameTakers > 0;
    }
    if (before != after)
        passOnFrameTakers(after ? 1 : -1);
}

/* Tells the inputs of a map that its frames are taken, or no longer are: a map requests the
   frames of its inputs when its own are requested, so its inputs' frames are taken while its own
   are. Does nothing for any other node, and leaves out inputs that are a very long chain of maps
   (mapDepth). Called with no lock held: each node counts under its own lock, and two changes
   passing each other only leave a count off until both have arrived. */
void VSNode::passOnFrameTakers(int delta) {
    if (!mapDepth)
        return;
    for (const VSFilterDependency &dependency : dependencies)
        if (dependency.source->mapDepth < maxMapDepth)
            dependency.source->changeFrameTakers(delta);
}

void VSNode::addConsumer(VSNode *consumer, int strictSpatial) {
    bool before, after;
    {
        std::lock_guard<std::mutex> lock(cacheMutex);
        VS_LOCK_HELD(vsLockNodeCache);
        consumers.push_back({consumer, strictSpatial});
        cacheForTrees = false;
        before = frameTakers > 0;
        if (consumer->takesFramesOf(this))
            frameTakers++;
        apartConsumers += consumer->showsFramesApart();
        /* A change of consumers, as happens while a script builds the graph, ends what an earlier
           request from outside said, until the next such request. */
        frameTakers -= requestedOutside;
        requestedOutside = false;
        after = frameTakers > 0;

        updateCacheState();
    }
    registerCache();
    if (before != after)
        passOnFrameTakers(after ? 1 : -1);
}

void VSNode::removeConsumer(VSNode *consumer, int strictSpatial) {
    bool before, after;
    {
        std::lock_guard<std::mutex> lock(cacheMutex);
        VS_LOCK_HELD(vsLockNodeCache);
        before = frameTakers > 0;
        for (auto iter = consumers.begin(); iter != consumers.end(); ++iter) {
            if (iter->source == consumer && iter->requestPattern == strictSpatial) {
                consumers.erase(iter);
                if (consumer->takesFramesOf(this))
                    frameTakers--;
                apartConsumers -= consumer->showsFramesApart();
                break;
            }
        }
        frameTakers -= requestedOutside;
        requestedOutside = false;
        after = frameTakers > 0;
        cacheForTrees = false;

        updateCacheState();
    }
    registerCache();
    if (before != after)
        passOnFrameTakers(after ? 1 : -1);
}


/* Called with cacheMutex held when a tree that computes this node's consumers once asks to
   compute the node as well. The trees that had the cache kept on say so again for every frame
   they make, which starts the count over (requestedAgainByTrees). So when treeCacheLapse asks
   came in a row with none of them in between, they are gone, and the cache isn't kept on for them
   any longer. Returns whether that is so just now. */
bool VSNode::lapseCacheForTrees() {
    if (!cacheForTrees || cacheOverride || ++cacheForTreesRefusals < treeCacheLapse)
        return false;
    cacheForTrees = false;
    updateCacheState();
    return true;
}

bool VSNode::fusableInto(const VSNode *consumer, bool counts) {
    if (!fusable)
        return false;
    bool lapsed = false;
    bool result;
    {
        std::lock_guard<std::mutex> lock(cacheMutex);
        VS_LOCK_HELD(vsLockNodeCache);
        const bool only = !cacheLinear && consumers.size() == 1 && consumers[0].source == consumer &&
            (consumers[0].requestPattern == rpStrictSpatial || consumers[0].requestPattern == rpNoFrameReuse);
        lapsed = only && counts && lapseCacheForTrees();
        result = !cacheEnabled && only;
    }
    if (lapsed)
        registerCache();
    return result;
}

size_t VSNode::sharedConsumerEdges(bool costly, bool counts) {
    if (!fusable)
        return 0;
    std::lock_guard<std::mutex> lock(cacheMutex);
    VS_LOCK_HELD(vsLockNodeCache);
    if ((cacheOverride && cacheEnabled) || cacheLinear || requestedOutside || consumers.size() < 2)
        return 0;
    for (const VSFilterDependency &consumer : consumers)
        if (consumer.requestPattern != rpStrictSpatial && consumer.requestPattern != rpNoFrameReuse)
            return 0;
    /* No registerCache when it lapses: the cache of a node with several consumers stays on. */
    if (costly && counts)
        lapseCacheForTrees();
    return costly && cacheForTrees && !cacheOverride ? 0 : consumers.size();
}

bool VSNode::framesReadApart() {
    std::lock_guard<std::mutex> lock(cacheMutex);
    VS_LOCK_HELD(vsLockNodeCache);
    return !requestedOutside && consumers.size() == 1 && apartConsumers == 1;
}

bool VSNode::readOnlyBy(const VSNode *a, const VSNode *b, bool counts) {
    std::lock_guard<std::mutex> lock(cacheMutex);
    VS_LOCK_HELD(vsLockNodeCache);
    if ((cacheOverride && cacheEnabled) || cacheLinear || requestedOutside || consumers.size() != 2)
        return false;
    const VSNode *first = consumers[0].source;
    const VSNode *second = consumers[1].source;
    if (!(first == a && second == b) && !(first == b && second == a))
        return false;
    /* As in sharedConsumerEdges. */
    if (counts)
        lapseCacheForTrees();
    return !cacheForTrees || cacheOverride;
}

const char *VSNode::fusionRefusal() {
    if (!fusable)
        return "not_tiled";
    std::lock_guard<std::mutex> lock(cacheMutex);
    VS_LOCK_HELD(vsLockNodeCache);
    if (cacheLinear)
        return "linear";
    if (cacheOverride && cacheEnabled)
        return "cache_override";
    if (cacheForTrees || requestedOutside)
        return "other_readers";
    return "request_pattern";
}

void VSNode::requestedAgainByTrees() {
    {
        std::lock_guard<std::mutex> lock(cacheMutex);
        VS_LOCK_HELD(vsLockNodeCache);
        cacheForTreesRefusals = 0;
        if (cacheForTrees)
            return;
        cacheForTrees = true;
        updateCacheState();
    }
    registerCache();
}

void VSNode::getFrame(const PVSFrameContext &ct) {
    bool before, after, first;
    {
        std::lock_guard<std::mutex> lock(cacheMutex);
        VS_LOCK_HELD(vsLockNodeCache);
        first = !requestedOutside;
        before = frameTakers > 0;
        frameTakers += first;
        requestedOutside = true;
        outsideRequestFrames = 0;
        after = frameTakers > 0;
        if (first)
            updateCacheState();
    }
    if (first)
        registerCache();
    if (before != after)
        passOnFrameTakers(1);
    core->threadPool->startExternal(ct);
}

int64_t VSNode::getProcessingTime(bool reset) {
    if (!reset)
        return processingTime;
    {
        std::lock_guard<std::mutex> lock(unitMutex);
        VS_LOCK_HELD(vsLockNodeUnit);
        unitMembers.clear();
    }
    return processingTime.exchange(0);
}

void VSNode::addUnitMembers(const std::vector<VSNode *> &members) {
    std::lock_guard<std::mutex> lock(unitMutex);
    VS_LOCK_HELD(vsLockNodeUnit);
    for (VSNode *member : members)
        unitMembers.try_emplace(member, UnitMember{ 0, unitMembers.size() }).first->second.frames++;
}

std::vector<std::pair<VSNode *, int64_t>> VSNode::getUnitMembers() {
    std::vector<std::pair<VSNode *, int64_t>> result;
    {
        std::lock_guard<std::mutex> lock(unitMutex);
        VS_LOCK_HELD(vsLockNodeUnit);
        result.resize(unitMembers.size());
        for (const auto &member : unitMembers)
            result[member.second.seen] = { member.first, member.second.frames };
    }
    return result;
}

const VSVideoInfo &VSNode::getVideoInfo() const {
    return vi;
}

const VSAudioInfo &VSNode::getAudioInfo() const {
    return ai;
}

const char *VSNode::getCreationFunctionName(int level) const {
    if (core->enableGraphInspection) {
        VSFunctionFrame *frame = functionFrame.get();
        for (int i = 0; i < level; i++) {
            if (frame)
                frame = frame->next.get();
        }

        if (frame)
            return frame->name.c_str();
    }
    return nullptr;
}

const char *VSNode::getNodeCreationPluginID(int level) const {
    if (core->enableGraphInspection) {
        VSFunctionFrame *frame = functionFrame.get();
        for (int i = 0; i < level; i++) {
            if (frame)
                frame = frame->next.get();
        }

        if (frame)
            return frame->pluginID.c_str();
    }
    return nullptr;
}


const char *VSNode::getNodeCreationPluginNS(int level) const {
    if (core->enableGraphInspection) {
        VSFunctionFrame *frame = functionFrame.get();
        for (int i = 0; i < level; i++) {
            if (frame)
                frame = frame->next.get();
        }

        if (frame)
            return frame->ns.c_str();
    }
    return nullptr;
}



const VSMap *VSNode::getCreationFunctionArguments(int level) const {
    if (core->enableGraphInspection) {
        VSFunctionFrame *frame = functionFrame.get();
        for (int i = 0; i < level; i++) {
            if (frame)
                frame = frame->next.get();
        }

        if (frame)
            return frame->args;
    }
    return nullptr;
}

int VSNode::setLinear() {
    int maxFrames;
    {
        size_t threadCount = core->threadPool->threadCount();
        std::lock_guard<std::mutex> lock(cacheMutex);
        VS_LOCK_HELD(vsLockNodeCache);
        cacheLinear = true;
        cacheOverride = true;
        cacheEnabled = true;
        cacheLastOnly = false;
        cache.setFixedSize(true);
        cache.setMaxFrames(static_cast<int>(threadCount) * 2 + 20);
        maxFrames = cache.getMaxFrames();
    }
    registerCache();
    return maxFrames / 2;
}

void VSNode::setCacheMode(int mode) {
    {
        std::lock_guard<std::mutex> lock(cacheMutex);
        VS_LOCK_HELD(vsLockNodeCache);

        if (cacheLinear || mode < -1 || mode > 1) {
            // simply disregard cache mode changes for linear filters
            return;
        }

        if (mode == -1) {
            cacheOverride = false;
            updateCacheState();
        } else if (mode == 0) {
            cacheOverride = true;
            cacheEnabled = false;
            cacheLastOnly = false;
        } else if (mode == 1) {
            cacheOverride = true;
            cacheEnabled = true;
            cacheLastOnly = false;
        }

        // always reset to defaults on mode change
        cache.setFixedSize(false);
        cache.resetSizeTuning();
        if (!cacheEnabled)
            cache.clear();
    }
    registerCache();
}

void VSNode::setCacheOptions(int fixedSize, int maxSize, int maxHistorySize) {
    std::lock_guard<std::mutex> lock(cacheMutex);
    VS_LOCK_HELD(vsLockNodeCache);
    if (fixedSize >= 0)
        cache.setFixedSize(!!fixedSize);
    if (maxSize >= 0)
        cache.setUserMaxFrames(maxSize);
    if (maxHistorySize >= 0)
        cache.setMaxHistory(maxHistorySize);
}

PVSFrame VSNode::getCachedFrameInternal(int n) {
    std::lock_guard<std::mutex> lock(cacheMutex);
    VS_LOCK_HELD(vsLockNodeCache);
    if (cacheEnabled)
        return cache.object(n);
    else
        return nullptr;
}

PVSFrame VSNode::getFrameInternal(int n, int activationReason, VSFrameContext *frameCtx) {
    std::chrono::steady_clock::time_point startTime;
    bool enableFilterTiming = core->enableFilterTiming;
    if (enableFilterTiming)
        startTime = std::chrono::steady_clock::now();

    vs::MemoryUse::CallTracking savedTracking = vs::MemoryUse::begin_call_tracking();

    core->currentProcessingNode = this;
    VS_LOCK_BOUNDARY("a filter's getFrame");
    const VSFrame *r = filterGetFrame(n, activationReason, instanceData, frameCtx->frameContext, frameCtx, core, &vs_internal_vsapi);
    core->currentProcessingNode = nullptr;

    vs::MemoryUse::CallPeaks callPeaks = vs::MemoryUse::end_call_tracking(savedTracking);
    updateTransientAllocEstimate(callPeaks.host, callPeaks.gpu);

    if (enableFilterTiming) {
        std::chrono::nanoseconds duration = std::chrono::steady_clock::now() - startTime;
        processingTime.fetch_add(duration.count(), std::memory_order_relaxed);
    }
#ifdef VS_TARGET_CPU_X86
    if (!vs_isSSEStateOk())
        core->logFatal("Bad SSE state detected after return from "+ name);
#endif

    if (r) {
        assert(r->getFrameType());

        if (r->getFrameType() != nodeType)
            core->logFatal("Filter " + name + (nodeType == mtVideo ? " returned an audio frame but is a video filter" : " returned a video frame but is an audio filter"));

        if (r->getFrameType() == mtVideo) {
            const VSVideoFormat *fi = r->getVideoFormat();

            if (vi.format.colorFamily != cfUndefined && !isSameVideoFormat(&vi.format, fi))
                core->logFatal("Filter " + name + " returned a frame that's not of the declared format");
            else if ((vi.width || vi.height) && (r->getWidth(0) != vi.width || r->getHeight(0) != vi.height))
                core->logFatal("Filter " + name + " declared the size " + std::to_string(vi.width) + "x" + std::to_string(vi.height) + ", but it returned a frame with the size " + std::to_string(r->getWidth(0)) + "x" + std::to_string(r->getHeight(0)));
            else if (r->isGPUResident() != gpuOutput)
                core->logFatal("Filter " + name + (gpuOutput ?
                    " is declared to return GPU resident frames but returned a CPU frame" :
                    " returned a GPU resident frame without being created with ffGPUOutput"));
        } else {
            const VSAudioFormat *fi = r->getAudioFormat();

            int expectedSamples = (n < ai.numFrames - 1) ? VS_AUDIO_FRAME_SAMPLES : (((ai.numSamples % VS_AUDIO_FRAME_SAMPLES) ? (ai.numSamples % VS_AUDIO_FRAME_SAMPLES) : VS_AUDIO_FRAME_SAMPLES));

            if (ai.format.bitsPerSample != fi->bitsPerSample || ai.format.sampleType != fi->sampleType || ai.format.channelLayout != fi->channelLayout) {
                core->logFatal("Filter " + name + " returned a frame that's not of the declared format");
            } else if (expectedSamples != r->getFrameLength()) {
                core->logFatal("Filter " + name + " returned audio frame with " + std::to_string(r->getFrameLength()) + " samples but " + std::to_string(expectedSamples) + " expected from declared length");
            }
        }

#ifdef VS_FRAME_GUARD
        if (!r->verifyGuardPattern())
            core->logFatal("Guard memory corrupted in frame " + std::to_string(n) + " returned from " + name);
#endif

        /* Planes handed to a foreign API come back before anything else can see the frame,
           including those of GPU frames in a CPU frame's properties, and a frame holding an
           input's, which never comes back, fails here; see VSFrame::takeBackForeignPlanes. */
        std::string handBackError;
        if (!r->takeBackForeignPlanes(handBackError)) {
            const_cast<VSFrame *>(r)->release();
            frameCtx->setError("Filter " + name + " returned a frame whose planes could not be taken back from a foreign API: " + handBackError);
            return nullptr;
        }

        PVSFrame ref(const_cast<VSFrame *>(r));

        bool lapsed = false;
        bool passOff = false;
        if (cacheEnabled || requestedOutside.load(std::memory_order_relaxed)) {
            std::lock_guard<std::mutex> lock(cacheMutex);
            VS_LOCK_HELD(vsLockNodeCache);
            /* Requests from outside that stopped coming lapse once outsideRequestLapse frames
               have been made without another one, each request starting the count over
               (getFrame). */
            if (requestedOutside && ++outsideRequestFrames >= outsideRequestLapse) {
                requestedOutside = false;
                passOff = --frameTakers == 0;
                updateCacheState();
                lapsed = true;
            }
            int lastFrame = (nodeType == mtVideo ? vi.numFrames : ai.numFrames) - 1;
            if (cacheEnabled && (!cacheLastOnly || n == lastFrame))
                cache.insert(n, ref);
        }
        if (lapsed)
            registerCache();
        if (passOff)
            passOnFrameTakers(-1);

        return ref;
    }

    return nullptr;
}

void VSNode::cacheFrame(const VSFrame *frame, int n) {
    /* A frame cached ahead reaches consumers as surely as a returned one, so its handed-over planes
       come back here the same way; see getFrameInternal. Before the cache lock, since the acquire
       may wait for a context or another take-back. A frame that cannot be taken back stays out of
       the cache, to be produced again if requested. */
    std::string handBackError;
    if (!frame->takeBackForeignPlanes(handBackError)) {
        core->logMessage(mtWarning, "Filter " + name + " cached a frame whose planes could not be taken back from a foreign API, so it was left out of the cache: " + handBackError);
        return;
    }
    std::lock_guard<std::mutex> lock(cacheMutex);
    VS_LOCK_HELD(vsLockNodeCache);
    assert(cacheLinear);
    cache.insert(n, {const_cast<VSFrame *>(frame), true});
}

void VSNode::clearCache(bool resetSize) {
    std::lock_guard<std::mutex> lock(cacheMutex);
    VS_LOCK_HELD(vsLockNodeCache);
    cache.clear();
    if (resetSize && !cacheLinear && !cache.getFixedSize())
        cache.setMaxFrames(cache.reSeedSize());
}

void VSNode::notifyCache(bool memoryComfortable, uint64_t completedExtFrames) {
    std::lock_guard<std::mutex> lock(cacheMutex);
    VS_LOCK_HELD(vsLockNodeCache);
    cache.adjustSize(memoryComfortable, completedExtFrames);
}

VSNode::CachePressureInfo VSNode::getCachePressureInfo() {
    std::lock_guard<std::mutex> lock(cacheMutex);
    VS_LOCK_HELD(vsLockNodeCache);
    return { cache.bytesHeld(), cache.recentValue(), cache.getFixedSize() };
}

size_t VSNode::evictCacheBytes(size_t maxBytes) {
    std::lock_guard<std::mutex> lock(cacheMutex);
    VS_LOCK_HELD(vsLockNodeCache);
    return cache.dropLRUFrames(maxBytes);
}

void VSNode::updateTransientAllocEstimate(int64_t hostSample, int64_t gpuSample) {
    // biased towards remembering peaks since rare big allocations are exactly what admission
    // control in the thread pool needs to predict, decays slowly when calls allocate less
    int64_t est = transientAllocEstimate.load(std::memory_order_relaxed);
    if (est >= 0)
        hostSample = std::max(hostSample, est - (est >> 7));
    transientAllocEstimate.store(hostSample, std::memory_order_relaxed);

    est = gpuTransientAllocEstimate.load(std::memory_order_relaxed);
    if (est >= 0)
        gpuSample = std::max(gpuSample, est - (est >> 7));
    gpuTransientAllocEstimate.store(gpuSample, std::memory_order_relaxed);
}

int64_t VSNode::expectedGPUTransientAllocation() const {
    int64_t est = gpuTransientAllocEstimate.load(std::memory_order_relaxed);
    if (est >= 0)
        return est;
    if (!gpuOutput)
        return 0;
    /* Same first call guess as the host side: the output frame plus as much again in scratch. */
    int64_t frameBytes = 0;
    if (nodeType == mtVideo && vi.width > 0 && vi.height > 0) {
        for (int p = 0; p < vi.format.numPlanes; p++) {
            int64_t w = vi.width >> (p ? vi.format.subSamplingW : 0);
            int64_t h = vi.height >> (p ? vi.format.subSamplingH : 0);
            frameBytes += w * h * vi.format.bytesPerSample;
        }
    }
    return 2 * frameBytes;
}

int64_t VSNode::expectedTransientAllocation() const {
    int64_t est = transientAllocEstimate.load(std::memory_order_relaxed);
    if (est >= 0)
        return est;
    // no call measured yet, assume the output frame plus as much again in temporary allocations,
    // variable format clips simply get no estimate until the first call completes
    int64_t frameBytes = 0;
    if (nodeType == mtVideo) {
        if (vi.width > 0 && vi.height > 0) {
            for (int p = 0; p < vi.format.numPlanes; p++) {
                int64_t w = vi.width >> (p ? vi.format.subSamplingW : 0);
                int64_t h = vi.height >> (p ? vi.format.subSamplingH : 0);
                frameBytes += w * h * vi.format.bytesPerSample;
            }
        }
    } else {
        frameBytes = static_cast<int64_t>(ai.format.bytesPerSample) * ai.format.numChannels * VS_AUDIO_FRAME_SAMPLES;
    }
    return 2 * frameBytes;
}

void VSCore::notifyCaches(bool hostNeedsMemory, bool gpuNeedsMemory) {
    uint64_t completedExtFrames = threadPool->getCompletedExternalFrames();

    /* Exec pool retentions whose submissions have completed are pure dead weight — the
       sources and scratch of work that already finished, normally dropped at the context's
       next acquire. A pool gone idle never acquires again and parks its whole in-flight
       footprint, which for a deep chain of heavy filters is gigabytes, so every sweep
       releases what has completed; steady state pools lose nothing they would not have
       released moments later anyway. Before the cache lock, not under it: the sweep runs
       release callbacks, which may only free (I15) but may free whatever they were handed, a
       node included, and a node's destructor takes this very lock. */
    VSVulkanDevice *dev = vulkanDev.load();
    if (dev) {
        dev->sweepExecPools();
        /* The transfer rings' staging is frame sized and only grows with demand, so a graph
           that stopped transferring a second ago -- moved on to CPU work, or to chains that
           stay resident -- gets its buffers returned under pressure on either pool: on a
           discrete card they are host RAM counted against the cache limit, on unified memory
           VRAM that is the host's too. Steady transfers keep their rings warm. */
        if (hostNeedsMemory || gpuNeedsMemory)
            vulkanTrans->releaseIdle(std::chrono::seconds(1));
    }

    std::lock_guard<std::mutex> lock(cacheLock);
    VS_LOCK_HELD(vsLockCacheSet);

    if (hostNeedsMemory || gpuNeedsMemory) {
        // free the excess in a single pass by taking frames from the caches where each held byte
        // has demonstrably provided the least value instead of uniformly decaying every cache;
        // host and GPU memory are separate pools with separate excesses, and a cache only holds
        // frames of its node's residency, so eviction targets the pool that is actually over
        auto poolExcess = [](bool over, size_t allocated, size_t limit) -> size_t {
            if (!over)
                return 0;
            size_t targetUsage = limit - limit / 10;
            return (allocated > targetUsage) ? allocated - targetUsage : 0;
        };
        size_t hostExcess = poolExcess(hostNeedsMemory, memory->allocated_bytes(), memory->limit());
        size_t gpuExcess = poolExcess(gpuNeedsMemory, memory->gpu_allocated_bytes(), memory->gpu_limit());

        const bool combinedPressure = memory->over_combined_limit();
        /* The combined ceiling is a claim on the SUM, which neither per-pool target sees:
           with limits raised so their 90% targets add up past the ceiling, both pools can
           sit under their own marks while the sum stays over -- and then both excesses
           above are zero, nothing is evicted, and the pressure never clears while the
           thread pool stays throttled on it. Any evicted byte reduces the sum, so this
           third budget is drained by evictions from either pool, with the victims picked
           purely by value order. */
        size_t combinedExcess = 0;
        if (combinedPressure) {
            const size_t ceiling = memory->combined_limit();
            const size_t combinedTarget = ceiling - ceiling / 10;
            const size_t combinedAllocated = memory->allocated_bytes() + memory->gpu_allocated_bytes();
            combinedExcess = combinedAllocated > combinedTarget ? combinedAllocated - combinedTarget : 0;
        }

        struct CacheEntry {
            VSNode *node;
            int value;
            bool gpu;
        };

        std::vector<CacheEntry> entries;
        entries.reserve(caches.size());
        for (auto &node : caches) {
            VSNode::CachePressureInfo info = node->getCachePressureInfo();
            if (!info.fixedSize && info.bytes > 0)
                entries.push_back({ node, info.value, node->isGPUOutput() });
        }

        // take frames from the caches that provided the least value recently, caches without a
        // single hit or near miss hold pure dead weight and naturally sort first
        std::sort(entries.begin(), entries.end(), [](const CacheEntry &a, const CacheEntry &b) {
            return a.value < b.value;
        });

        for (const CacheEntry &entry : entries) {
            size_t &excess = entry.gpu ? gpuExcess : hostExcess;
            const size_t want = std::max(excess, combinedExcess);
            if (want == 0)
                continue;
            const size_t evicted = entry.node->evictCacheBytes(want);
            excess -= std::min(evicted, excess);
            combinedExcess -= std::min(evicted, combinedExcess);
            if (hostExcess == 0 && gpuExcess == 0 && combinedExcess == 0)
                break;
        }

        // evicted GPU frames only return regions to the buckets; trimming hands fully idle
        // blocks back to the driver so the freed VRAM is real for the rest of the system,
        // which on unified memory is the host pool too. Worth attempting under combined
        // pressure even when the GPU pool is inside its own limit: it is the only action
        // that returns VRAM at all, and it costs a walk of the block list when it fails.
        if ((gpuNeedsMemory || combinedPressure) && dev)
            dev->trimAllocator();
    } else {
        // caches only get to grow while memory usage stays comfortably under the limit of the
        // pool their frames actually live in
        size_t memLimit = memory->limit();
        bool memoryComfortable = memory->allocated_bytes() < memLimit - memLimit * 3 / 20;
        size_t gpuLimit = memory->gpu_limit();
        bool gpuComfortable = gpuLimit == 0 || memory->gpu_allocated_bytes() < gpuLimit - gpuLimit * 3 / 20;
        /* Blocks whose regions all sit banked in the free lists cost the rest of the system
           real VRAM — the driver has them committed however idle they are, and on a card
           whose limit is most of its memory that is the compositor's working set. A burst
           leaves this state behind; steady use never accumulates much banked at once, so the
           quarter-limit threshold keeps the trim from fighting the recycling it exists for. */
        if (dev && gpuLimit) {
            VSVulkanAllocatorStats stats = dev->allocatorStats();
            if (stats.blockBytes - stats.usedBytes > gpuLimit / 4)
                dev->trimAllocator();
        }
        /* Neither pool gets to grow on a share of RAM the other is already using. */
        if (memory->unified() && memory->combined_limit()) {
            size_t ceiling = memory->combined_limit();
            bool combinedComfortable =
                (memory->allocated_bytes() + memory->gpu_allocated_bytes()) < ceiling - ceiling * 3 / 20;
            memoryComfortable = memoryComfortable && combinedComfortable;
            gpuComfortable = gpuComfortable && combinedComfortable;
        }
        for (auto &cache : caches)
            cache->notifyCache(cache->isGPUOutput() ? gpuComfortable : memoryComfortable, completedExtFrames);
    }
}

bool VSCore::queryVideoFormat(VSVideoFormat &f, VSColorFamily colorFamily, VSSampleType sampleType, int bitsPerSample, int subSamplingW, int subSamplingH) noexcept {
    f = {};
    if (colorFamily == cfUndefined)
        return true;

    if (!isValidVideoFormat(colorFamily, sampleType, bitsPerSample, subSamplingW, subSamplingH))
        return false;

    f.colorFamily = colorFamily;
    f.sampleType = sampleType;
    f.bitsPerSample = bitsPerSample;
    f.bytesPerSample = 1;

    while (f.bytesPerSample * 8 < bitsPerSample)
        f.bytesPerSample <<= 1;

    f.subSamplingW = subSamplingW;
    f.subSamplingH = subSamplingH;
    f.numPlanes = (colorFamily == cfGray) ? 1 : 3;

    return true;
}

bool VSCore::getVideoFormatByID(VSVideoFormat &f, uint32_t id) noexcept {
    return queryVideoFormat(f, static_cast<VSColorFamily>((id >> 28) & 0xF), static_cast<VSSampleType>((id >> 24) & 0xF), (id >> 16) & 0xFF, (id >> 8) & 0xFF, (id >> 0) & 0xFF);
}

uint32_t VSCore::queryVideoFormatID(VSColorFamily colorFamily, VSSampleType sampleType, int bitsPerSample, int subSamplingW, int subSamplingH) const noexcept {
    if (!isValidVideoFormat(colorFamily, sampleType, bitsPerSample, subSamplingW, subSamplingH) || colorFamily == cfUndefined)
        return 0;
    return ((colorFamily & 0xF) << 28) | ((sampleType & 0xF) << 24) | ((bitsPerSample & 0xFF) << 16) | ((subSamplingW & 0xFF) << 8) | ((subSamplingH & 0xFF) << 0);
}

bool VSCore::queryAudioFormat(VSAudioFormat &f, VSSampleType sampleType, int bitsPerSample, uint64_t channelLayout) noexcept {
    if (!isValidAudioFormat(sampleType, bitsPerSample, channelLayout))
        return false;

    f = {};

    f.sampleType = sampleType;
    f.bitsPerSample = bitsPerSample;
    f.bytesPerSample = 1;

    while (f.bytesPerSample * 8 < bitsPerSample)
        f.bytesPerSample <<= 1;

    std::bitset<sizeof(channelLayout) * 8> bits{ channelLayout };
    f.numChannels = static_cast<int>(bits.count());
    f.channelLayout = channelLayout;

    return true;
}

/* One queue; whoever logs while nobody is delivering drains it, dropping logMutex around each
   handler call, and everybody else just queues. Logging therefore never waits for a handler on
   another thread (a Python handler taking the GIL used to deadlock). Handlers run one at a time
   in logging order. With no handler installed the queue is the store the first one drains. Only
   removing a running handler and freeCore wait; a fatal is on stderr and delivered only if this
   thread can. */

static size_t logRecordCost(size_t length) noexcept {
    /* Text plus an allowance for the record, so short-message floods are bounded too. */
    return length + 64;
}

VSLogHandle *VSCore::findLogHandle(uint64_t id) const noexcept {
    for (VSLogHandle *handle : messageHandlers)
        if (handle->id == id)
            return handle;
    return nullptr;
}

void VSCore::dispatchLogLocked(VSMessageType type, const char *message, VSTrackedLock &lock) {
    /* By id: a handle freed while the lock is dropped is not found, and its address may be reused. */
    std::vector<uint64_t> targets;
    for (const VSLogHandle *handle : messageHandlers)
        targets.push_back(handle->id);
    for (uint64_t id : targets) {
        VSLogHandle *handle = findLogHandle(id);
        if (!handle)
            continue;
        logInFlight = handle;
        lock.unlock();
        VS_LOCK_BOUNDARY("a log handler");
        /* Not touched after the call: self-removal frees it. */
        handle->handler(type, message, handle->userData);
        lock.lock();
        logInFlight = nullptr;
        logIdle.notify_all();
    }
}

void VSCore::deliverLogLocked(VSTrackedLock &lock) {
    /* What is left when no handler remains waits for the next one. */
    while (!messageHandlers.empty()) {
        if (logQueue.empty()) {
            if (!logDropped)
                return;
            std::string notice = std::to_string(logDropped) + " log message(s) were discarded before they could be delivered";
            logDropped = 0;
            dispatchLogLocked(mtWarning, notice.c_str(), lock);
        } else {
            std::pair<VSMessageType, std::string> record = std::move(logQueue.front());
            logQueue.pop_front();
            logQueuedBytes -= logRecordCost(record.second.size());
            dispatchLogLocked(record.first, record.second.c_str(), lock);
        }
    }
}

void VSCore::deliverLogIfIdleLocked(VSTrackedLock &lock) {
    if (logDeliverer != std::thread::id() || messageHandlers.empty())
        return;
    logDeliverer = std::this_thread::get_id();
    deliverLogLocked(lock);
    logDeliverer = std::thread::id();
    logIdle.notify_all();
}

VSLogHandle *VSCore::addLogHandler(VSLogHandler handler, VSLogHandlerFree freeFunc, void *userData) {
    VSTrackedLock lock(logMutex, vsLockLog);
    VSLogHandle *handle = new VSLogHandle{ handler, freeFunc, userData, ++logHandleIds };
    messageHandlers.push_back(handle);
    /* Drains the store to it, unless a delivery in progress gets there first. */
    deliverLogIfIdleLocked(lock);
    return handle;
}

bool VSCore::removeLogHandler(VSLogHandle *rec) {
    VSTrackedLock lock(logMutex, vsLockLog);
    auto it = std::find(messageHandlers.begin(), messageHandlers.end(), rec);
    if (it == messageHandlers.end())
        return false;
    messageHandlers.erase(it);
    /* At most one call can still be running, on another thread; waiting for it makes "removed"
       mean "will not run again". From inside that call: freed at once. */
    if (logInFlight == rec && logDeliverer != std::this_thread::get_id())
        logIdle.wait(lock.native(), [this, rec] { return logInFlight != rec; });
    lock.unlock();
    delete rec;
    return true;
}

void VSCore::removeAllLogHandlers() {
    std::vector<VSLogHandle *> doomed;
    {
        VSTrackedLock lock(logMutex, vsLockLog);
        doomed.swap(messageHandlers);
        /* A delivery running elsewhere ends at its next message, and must before the core may be
           deleted. From inside a handler it is this thread's own. */
        if (logDeliverer != std::this_thread::get_id())
            logIdle.wait(lock.native(), [this] { return logDeliverer == std::thread::id(); });
    }
    for (VSLogHandle *handle : doomed)
        delete handle;
}

void VSCore::logMessage(VSMessageType type, const char *msg) {
    assert(msg);
    /* First, so a fatal shows even if delivery hangs. */
    if (type == mtFatal)
        fprintf(stderr, "VapourSynth encountered a fatal error: %s\n", msg);
    {
        VSTrackedLock lock(logMutex, vsLockLog);
        const size_t cap = messageHandlers.empty() ? maxStoredLogBytes : maxQueuedLogBytes;
        if (logQueuedBytes >= cap) {
            /* Dropped rather than waited for: the logger may hold what the deliverer needs. Checked
               before adding, so a large message still fits while the bound isn't reached. */
            logDropped++;
        } else {
            logQueue.emplace_back(type, msg);
            logQueuedBytes += logRecordCost(logQueue.back().second.size());
        }
        deliverLogIfIdleLocked(lock);
    }

    if (type == mtFatal) {
        assert(false);
        std::terminate();
    }
}

void VSCore::logMessage(VSMessageType type, const std::string &msg) {
    logMessage(type, msg.c_str());
}

[[noreturn]] void VSCore::logFatal(const char *msg) {
    logMessage(mtFatal, msg);
    std::terminate();
}

[[noreturn]] void VSCore::logFatal(const std::string &msg) {
    logMessage(mtFatal, msg);
    std::terminate();
}

bool VSCore::createVulkanDeviceLocked(int deviceIndex, std::string &deviceLine, std::vector<std::string> &warnings) {
    vulkanDeviceTried = true;
    /* No log callback, so validation and driver messages go to stderr: they are raised inside
       driver calls, often under the GPU locks, where a log handler must not run. See section 2
       of vsvulkanexec_protocol.md. */
    auto dev = std::make_unique<VSVulkanDevice>();
    /* Where there is no transfer family, transfers take the compute family's second queue. The
       first switch keeps them on the compute queue, as before, so the two can be measured against
       each other; the second pretends there is no transfer family, so that layout can be
       exercised on a device that has one. Read here because the queues are fixed at creation. */
    if (std::getenv("VS_VULKAN_SINGLE_COMPUTE_QUEUE"))
        dev->setComputeQueueLimit(1);
    if (std::getenv("VS_VULKAN_NO_TRANSFER_QUEUE"))
        dev->setIgnoreTransferFamily(true);
    /* Upload targets exportable even where that makes the upload stage, so direct uploads can
       be measured against staged ones on the devices where the two differ. */
    if (std::getenv("VS_VULKAN_EXPORTABLE_UPLOADS"))
        dev->setExportableUploads(true);
    /* Validation is a development switch, so an environment variable rather than API surface.
       What create warns about itself goes back to the caller, which logs it once this lock is
       released, like the device line. */
    bool deviceUp = dev->create(deviceIndex, std::getenv("VS_VULKAN_VALIDATION") != nullptr, vulkanDeviceError);
    warnings = dev->takeSetupWarnings();
    if (!deviceUp)
        return false;

    /* VRAM flows into the same MemoryUse as host memory, wired before the first allocation
       can happen, and what the driver places in system RAM -- a discrete card's transfer
       staging -- flows into the host pool, where it counts against the cache limit like a
       frame. The callback context cannot dangle: MemoryUse gates its post core self delete
       on both pools, so it lives at least until the last byte is returned through here. */
    dev->setAllocationCallback([](int64_t delta, void *userData) {
        static_cast<vs::MemoryUse *>(userData)->account_gpu(delta);
    }, [](int64_t delta, void *userData) {
        static_cast<vs::MemoryUse *>(userData)->account_host(delta);
    }, [](int64_t delta, void *) {
        /* Takes no userData on purpose: the per-call tracking is thread local, so this one
           cannot outlive anything or reach a freed object. */
        vs::MemoryUse::track_gpu_call(delta);
    }, memory);
    /* The allocator's last resort before failing a frame: evict every cached GPU frame.
       Blunt on purpose — this only runs once the driver has already refused an allocation,
       where half measures just fail again a few frames later. Cleared in the destructor
       because the device can outlive the core. */
    dev->setPressureCallback([](void *userData) {
        static_cast<VSCore *>(userData)->gpuMemoryPanic();
    }, this);
    size_t budget = static_cast<size_t>(dev->memoryBudget());
    /* Two thirds of the live budget, no more: the remainder has to absorb everything the limit
       does not cover -- desktop fluctuation after this one-time sample, admission overshoot,
       and above all the transient working sets of large filters, whose per-call estimates begin
       as guesses of twice the output frame and only learn from completed calls, so a heavy
       filter's first wave lands before the pressure machinery has numbers. A fifth of headroom
       left enforcement no room on a card whose desktop already held a gigabyte; scripts wanting
       more raise it with one setMaxVRAMUse call. */
    size_t defaultLimit = std::max(budget - budget / 3, minGPULimit);

    /* The last thing that can fail, brought up before any state outside this function is
       touched: the unified flag and the GPU limit below are observable through MemoryUse
       whether or not the device ever publishes, so committing them ahead of a failed
       transfer bringup would leave a GPU-less core throttling its host pool against a
       combined ceiling forever. Transfer init needs only the device -- slot buffers are
       created lazily and the exec pool consults no limits. */
    auto trans = std::make_unique<VSVulkanTransfer>();
    if (!trans->init(*dev, 4, vulkanDeviceError))
        return false;

    /* Unified memory: the budget's heap is the same RAM the host limit is drawn against, so
       the two defaults would together promise more of the machine than it has -- half again as
       much on a device reporting all of RAM as device local. The GPU share yields, GPU
       residency being opt-in while the host limit may have been set deliberately.

       An eighth of RAM, because what the GPU pool takes it gives back slowly: blocks are big so
       a single large frame always fits, and a block only returns to the driver once every
       region in it is free, so one surviving cached frame holds 128 MB. Claiming too little
       costs a setMaxVRAMUse call; claiming too much cannot be undone when the host needs it
       back. */
    const size_t combinedCeiling = memory->physical_memory() - memory->physical_memory() / 4;
    if (dev->unifiedMemory() && memory->physical_memory()) {
        const size_t hostLimit = memory->limit();
        const size_t headroom = combinedCeiling > hostLimit ? combinedCeiling - hostLimit : 0;
        defaultLimit = std::min(defaultLimit, memory->physical_memory() / 8);
        defaultLimit = std::min(defaultLimit, headroom);
        /* A host limit large enough to swallow the ceiling would otherwise leave nothing at
           all, and a zero GPU limit stalls every GPU task in the thread pool's admission
           control rather than merely making the cache small. */
        defaultLimit = std::max(defaultLimit, minGPULimit);
        memory->set_unified(combinedCeiling);
    }

    /* The override exists for testing the pressure paths, and is floored like everything else:
       anything under one block, zero included -- which is what a value below 1 truncates to --
       exercises nothing but the permanently-over-limit state. */
    if (const char *envLimit = std::getenv("VS_VULKAN_MAX_VRAM_MB"))
        memory->set_gpu_limit(std::max(static_cast<size_t>(std::strtoull(envLimit, nullptr, 10)) << 20, minGPULimit));
    else if (!memory->gpu_limit())
        memory->set_gpu_limit(defaultLimit);
    /* A quarter of the limit for queued-but-unexecuted submissions: enough depth to hide
       recording behind execution many times over, while the rest of the budget stays with
       frames that have reuse value. setMaxVRAMUse keeps it in step. */
    dev->setExecRetainedBudget(memory->gpu_limit() / 4);

    /* Makes the transfer machinery take its staging paths even where a direct one is
       available, which is otherwise decided by the memory the driver handed back and so
       cannot be varied on a given machine. The point is to be able to measure the two
       against each other: the direct upload has the CPU write the plane across the BAR,
       while staging hands the copy to the DMA engine, and which of those wins is a property
       of the platform rather than something to assume. */
    const bool forceStaging = std::getenv("VS_VULKAN_FORCE_STAGING") != nullptr;
    if (forceStaging)
        trans->setForceStaging(true);
    /* And the other way for the staging itself: the upload ring lives in resizable BAR memory
       where the card has it, this keeps it in host memory so the two can be compared. */
    const bool hostStaging = std::getenv("VS_VULKAN_HOST_STAGING") != nullptr;
    if (hostStaging)
        trans->setHostStaging(true);
    /* The transfer first: the pressure paths reach it through a plain pointer after loading
       vulkanDev, so it has to be in place before the atomic store publishes the device. */
    vulkanTrans = std::move(trans);
    vulkanDev = dev.release(); /* the core's reference; the device was born with it counted */
    /* Silently halving a limit is the kind of thing that costs someone an afternoon later, so
       the unified case says what it did and what the two pools now add up to. */
    std::string limitInfo = "VRAM limit " + std::to_string(memory->gpu_limit() >> 20) +
        " MB of " + std::to_string(budget >> 20) + " MB budget";
    if (memory->unified())
        limitInfo += ", unified memory so it shares system RAM with the " +
            std::to_string(memory->limit() >> 20) + " MB host limit (combined ceiling " +
            std::to_string(memory->combined_limit() >> 20) + " MB)";
    /* Said out loud because it decides a transfer path and cannot be seen from Python. Uploads
       write planes directly wherever the planes can be host visible, which takes upload targets
       that are not exportable wherever export narrows host visibility; the staging left is BAR
       memory on a discrete card, host memory otherwise. */
    const VSVulkanDevice *created = vulkanDev.load();
    if (created->hasResizableBar()) {
        std::string uploads;
        if (forceStaging)
            uploads = "uploads staged by request";
        else if (created->plainUploadTargets())
            uploads = "uploads direct into frames foreign APIs get copies of";
        else if (!created->exportNarrowsHostVisible())
            uploads = "uploads direct";
        else if (memory->unified())
            uploads = "uploads staged";
        else
            uploads = hostStaging ? "upload staging kept in host memory" : "uploads staged through it";
        limitInfo += memory->unified() ? ", " + uploads : ", resizable BAR (" + uploads + ")";
    }
    /* Likewise where transfers go when there is no transfer family, worded from what the device
       ended up with rather than from which switches were set, since either can change nothing. */
    if (!created->hasTransferFamily()) {
        limitInfo += created->transferFamilyIgnored() ? ", transfer family ignored by request" : ", no transfer family";
        if (created->hasSecondComputeQueue())
            limitInfo += " so transfers use a second compute queue";
        else if (created->computeFamilyQueueCount() >= 2)
            limitInfo += " and transfers kept on the compute queue by request";
        else
            limitInfo += " so transfers share the compute queue";
    }
    if (!created->hasHandoffQueue())
        limitInfo += ", foreign API hand-offs share the compute queue";
    /* Handed back rather than logged here. The callers hold vulkanDeviceLock across this whole
       function, and a log message reaches a handler synchronously on this thread -- a handler
       that touches the core, vulkan_device_info from Python say, re-enters vulkanDevice() and
       takes the same non-recursive mutex again (L16 in linux_tests.md). They log it once the
       guard is gone. */
    /* The driver as well as the device, because on a Mac with both Metal drivers installed the
       device names are identical and the selection's choice between them would otherwise be
       invisible; see the driver tie break in VSVulkanDevice::create. */
    const VSVulkanDevice *named = vulkanDev.load();
    std::string driverPart;
    if (named->driverName()[0]) {
        driverPart = std::string(" (") + named->driverName();
        if (named->driverInfo()[0])
            driverPart += std::string(" ") + named->driverInfo();
        driverPart += ")";
    }
    if (!named->givenUpExtensions().empty()) {
        std::string givenUp;
        for (const char *name : named->givenUpExtensions())
            givenUp += (givenUp.empty() ? "" : ", ") + std::string(name);
        limitInfo += ", without " + givenUp + " since the driver can't create a device with every extension it offers";
    }
    deviceLine = "Vulkan device: " + std::string(named->properties().deviceName) + driverPart + ", " + limitInfo;
    return true;
}

VSVulkanTransfer *VSCore::vulkanTransfer(std::string &errorMessage) {
    vulkanDevice(errorMessage);
    return vulkanTrans.get();
}

VSNode *VSCore::wrapGPUBoundary(VSNode *node, bool toGPU, std::string &errorMessage) {
    VSPlugin *stdPlugin = getPluginByID(VSH_STD_PLUGIN_ID);
    assert(stdPlugin);

    VSMap in;
    vs_internal_vsapi.mapSetNode(&in, "clip", node, maAppend);
    VSMap *out = stdPlugin->invoke(toGPU ? "GPUUpload" : "GPUDownload", in);
    const char *invokeError = vs_internal_vsapi.mapGetError(out);
    if (invokeError) {
        errorMessage = invokeError;
        vs_internal_vsapi.freeMap(out);
        return nullptr;
    }
    VSNode *wrapped = vs_internal_vsapi.mapGetNode(out, "clip", 0, nullptr);
    vs_internal_vsapi.freeMap(out);
    return wrapped;
}

VSVulkanDevice *VSCore::vulkanDevice(std::string &errorMessage) {
    std::string deviceLine, failure;
    std::vector<std::string> warnings;
    VSVulkanDevice *dev = nullptr;
    {
        std::lock_guard<std::mutex> lock(vulkanDeviceLock);
        VS_LOCK_HELD(vsLockVulkanDevice);
        if (!vulkanDeviceTried && !createVulkanDeviceLocked(-1, deviceLine, warnings))
            failure = "Vulkan device creation failed: " + vulkanDeviceError;
        dev = vulkanDev;
        if (!dev)
            errorMessage = vulkanDeviceError;
    }
    /* All logged outside the lock, and nothing is logged under it. logMutex runs code the core
       did not write, and a handler that re-entered here while the lock was held deadlocked on
       the mutex above (L16). Validation and driver messages raised during creation go to stderr
       instead; see section 2 of vsvulkanexec_protocol.md. */
    for (const auto &warning : warnings)
        logMessage(mtWarning, warning);
    if (!failure.empty())
        logMessage(mtWarning, failure);
    if (!deviceLine.empty())
        logMessage(mtInformation, deviceLine);
    return dev;
}

bool VSCore::setVulkanDevice(int deviceIndex, std::string &errorMessage) {
    std::string deviceLine;
    std::vector<std::string> warnings;
    bool created = false;
    {
        std::lock_guard<std::mutex> lock(vulkanDeviceLock);
        VS_LOCK_HELD(vsLockVulkanDevice);
        if (vulkanDeviceTried) {
            errorMessage = vulkanDev ? "setVulkanDevice must be called before the Vulkan device is first used"
                : "Vulkan device creation already failed: " + vulkanDeviceError;
            return false;
        }
        created = createVulkanDeviceLocked(deviceIndex, deviceLine, warnings);
        if (!created)
            errorMessage = vulkanDeviceError;
    }
    /* Outside the lock, for the reason vulkanDevice gives. */
    for (const auto &warning : warnings)
        logMessage(mtWarning, warning);
    if (!deviceLine.empty())
        logMessage(mtInformation, deviceLine);
    return created;
}

bool VSCore::isValidVideoFormat(int colorFamily, int sampleType, int bitsPerSample, int subSamplingW, int subSamplingH) noexcept {
    if (colorFamily != cfUndefined && colorFamily != cfGray && colorFamily != cfYUV && colorFamily != cfRGB)
        return false;

    if (colorFamily == cfUndefined && subSamplingH == 0 && subSamplingW == 0 && bitsPerSample == 0 && sampleType == stInteger)
        return true;

    if (sampleType != stInteger && sampleType != stFloat)
        return false;

    if (sampleType == stFloat && (bitsPerSample != 16 && bitsPerSample != 32))
        return false;

    if (subSamplingH < 0 || subSamplingW < 0 || subSamplingH > 4 || subSamplingW > 4)
        return false;

    if ((colorFamily == cfRGB || colorFamily == cfGray) && (subSamplingH != 0 || subSamplingW != 0))
        return false;

    if (bitsPerSample < 8 || bitsPerSample > 32)
        return false;

    return true;
}

bool VSCore::isValidVideoFormat(const VSVideoFormat &format) noexcept {
    if (!isValidVideoFormat(format.colorFamily, format.sampleType, format.bitsPerSample, format.subSamplingW, format.subSamplingH))
        return false;

    if (format.colorFamily == cfUndefined)
        return (format.bytesPerSample == 0 && format.numPlanes == 0);

    if (format.numPlanes != ((format.colorFamily == cfYUV || format.colorFamily == cfRGB) ? 3 : 1))
        return false;

    if (format.bitsPerSample == 8 && format.bytesPerSample != 1)
        return false;
    else if (format.bitsPerSample > 8 && format.bitsPerSample <= 16 && format.bytesPerSample != 2)
        return false;
    else if (format.bitsPerSample > 16 && format.bytesPerSample != 4)
        return false;

    return true;
}

bool VSCore::isValidAudioFormat(int sampleType, int bitsPerSample, uint64_t channelLayout) noexcept {
    if (sampleType != stInteger && sampleType != stFloat)
        return false;

    if (bitsPerSample < 16 || bitsPerSample > 32)
        return false;

    if (sampleType == stFloat && bitsPerSample != 32)
        return false;

    if (channelLayout == 0)
        return false;

    return true;
}

bool VSCore::isValidAudioFormat(const VSAudioFormat &format) noexcept {
    if (!isValidAudioFormat(format.sampleType, format.bitsPerSample, format.channelLayout))
        return false;

    std::bitset<sizeof(format.channelLayout) * 8> bits{ format.channelLayout };
    if (format.numChannels != static_cast<int>(bits.count()))
        return false;

    if (format.bitsPerSample == 16 && format.bytesPerSample != 2)
        return false;
    else if (format.bitsPerSample > 16 && format.bytesPerSample != 4)
        return false;

    return true;
}

bool VSCore::isValidVideoInfo(const VSVideoInfo &vi) noexcept {
    if (!isValidVideoFormat(vi.format))
        return false;

    if (vi.fpsDen < 0 || vi.fpsNum < 0 || vi.height < 0 || vi.width < 0 || vi.numFrames < 1)
        return false;

    if ((vi.fpsNum == 0) != (vi.fpsDen == 0))
        return false;

    int64_t num = vi.fpsNum;
    int64_t den = vi.fpsDen;
    reduceRational(&num, &den);
    if (num != vi.fpsNum || den != vi.fpsDen)
        return false;

    if ((!!vi.height) ^ (!!vi.width))
        return false;

    // Frames can't have dimensions that aren't a multiple of the subsampling, so a clip can't either
    if (vi.width % (1 << vi.format.subSamplingW) || vi.height % (1 << vi.format.subSamplingH))
        return false;

    return true;
}

bool VSCore::isValidAudioInfo(const VSAudioInfo &ai) noexcept {
    if (!isValidAudioFormat(ai.format))
        return false;

    if (ai.numSamples < 1 || ai.sampleRate < 1)
        return false;

    // numFrames isn't checked since it's implicit and set correctly whenever a VSAudioInfo is consumed

    return true;
}


/////////////////////////////////////////////////

void VSCore::getCoreInfo(VSCoreInfo &info) const {
    info.versionString = VAPOURSYNTH_VERSION_STRING;
    info.core = VAPOURSYNTH_CORE_VERSION;
    info.api = VAPOURSYNTH_API_VERSION;
    info.numThreads = static_cast<int>(threadPool->threadCount());
    info.maxFramebufferSize = memory->limit();
    info.usedFramebufferSize = memory->allocated_bytes();
}

void VSCore::getCoreInfo2(VSCoreInfo2 &info) const {
    info.versionString = VAPOURSYNTH_VERSION_STRING;
    info.coreVersion = VAPOURSYNTH_CORE_VERSION;
    info.apiVersion = VAPOURSYNTH_API_VERSION;
    info.creationFlags = creationFlags;
    info.numThreads = static_cast<int>(threadPool->threadCount());
    info.maxFramebufferSize = memory->limit();
    info.usedFramebufferSize = memory->allocated_bytes();
}

bool VSCore::getAudioFormatName(const VSAudioFormat &format, char *buffer) noexcept {
    if (!isValidAudioFormat(format.sampleType, format.bitsPerSample, format.channelLayout))
        return false;
    if (format.sampleType == stFloat)
        snprintf(buffer, 32, "Audio%dF (%d CH)", format.bitsPerSample, format.numChannels);
    else
        snprintf(buffer, 32, "Audio%d (%d CH)", format.bitsPerSample, format.numChannels);
    return true;
}

bool VSCore::getVideoFormatName(const VSVideoFormat &format, char *buffer) noexcept {
    if (!isValidVideoFormat(format.colorFamily, format.sampleType, format.bitsPerSample, format.subSamplingW, format.subSamplingH))
        return false;

    char suffix[16];
    if (format.sampleType == stFloat)
        strcpy(suffix, (format.bitsPerSample == 32) ? "S" : "H");
    else
        snprintf(suffix, sizeof(suffix), "%d", (format.colorFamily == cfRGB ? 3:1) * format.bitsPerSample);

    const char *yuvName = nullptr;

    switch (format.colorFamily) {
        case cfGray:
            snprintf(buffer, 32, "Gray%s", suffix);
            break;
        case cfRGB:
            snprintf(buffer, 32, "RGB%s", suffix);
            break;
        case cfYUV:
            if (format.subSamplingW == 1 && format.subSamplingH == 1)
                yuvName = "420";
            else if (format.subSamplingW == 1 && format.subSamplingH == 0)
                yuvName = "422";
            else if (format.subSamplingW == 0 && format.subSamplingH == 0)
                yuvName = "444";
            else if (format.subSamplingW == 2 && format.subSamplingH == 2)
                yuvName = "410";
            else if (format.subSamplingW == 2 && format.subSamplingH == 0)
                yuvName = "411";
            else if (format.subSamplingW == 0 && format.subSamplingH == 1)
                yuvName = "440";
            if (yuvName)
                snprintf(buffer, 32, "YUV%sP%s", yuvName, suffix);
            else
                snprintf(buffer, 32, "YUVssw%dssh%dP%s", format.subSamplingW, format.subSamplingH, suffix);
            break;
        case cfUndefined:
            snprintf(buffer, 32, "Undefined");
            break;
    }
    return true;
}

/* u8path converts on Windows, and throws std::system_error there on invalid UTF-8. */
static std::filesystem::path pathFromUTF8(const std::string &path) {
    try {
        return std::filesystem::u8path(path);
    } catch (std::system_error &) {
        throw VSException("Invalid UTF-8 in path: " + path);
    }
}

static void VS_CC loadPlugin(const VSMap *in, VSMap *out, void *userData, VSCore *core, const VSAPI *vsapi) {
    try {
        int err;
        const char *forcens = vsapi->mapGetData(in, "forcens", 0, &err);
        if (!forcens)
            forcens = "";
        const char *forceid = vsapi->mapGetData(in, "forceid", 0, &err);
        if (!forceid)
            forceid = "";
        bool altSearchPath = !!vsapi->mapGetInt(in, "altsearchpath", 0, &err);
        core->loadPlugin(pathFromUTF8(vsapi->mapGetData(in, "path", 0, nullptr)), true, forcens, forceid, altSearchPath);
    } catch (std::exception &e) {
        vsapi->mapSetError(out, e.what());
    }
}

static void VS_CC loadAllPlugins(const VSMap *in, VSMap *out, void *userData, VSCore *core, const VSAPI *vsapi) {
    try {
        core->loadAllPluginsInPath(pathFromUTF8(vsapi->mapGetData(in, "path", 0, nullptr)));
    } catch (std::exception &e) {
        vsapi->mapSetError(out, e.what());
    }
}

void VS_CC loadPluginInitialize(VSPlugin *plugin, const VSPLUGINAPI *vspapi) {
    vspapi->registerFunction("LoadPlugin", "path:data;altsearchpath:int:opt;forcens:data:opt;forceid:data:opt;", "", &loadPlugin, nullptr, plugin);
    vspapi->registerFunction("LoadAllPlugins", "path:data;", "", &loadAllPlugins, nullptr, plugin);
}

bool VSCore::loadPluginManifest(const std::filesystem::path &path) {
    std::filesystem::path manifestPath = path;
    manifestPath /= "manifest.vs";

    std::ifstream f(manifestPath, std::ios::binary);
    if (!f)
        return false;

    std::string contents((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());

    if (contents.empty()) {
        logMessage(mtCritical, ("Couldn't read contents of manifest file: " + manifestPath.u8string()).c_str());
        return true;
    }

    std::vector<std::string> lines;
    for (size_t start = 0; start < contents.size();) {
        size_t end = std::min(contents.find_first_of("\r\n", start), contents.size());
        if (end > start)
            lines.push_back(contents.substr(start, end - start));
        start = end + 1;
    }

    if (lines.empty() || lines[0] != "[VapourSynth Manifest V1]") {
        logMessage(mtCritical, ("Invalid header in manifest: " + manifestPath.u8string()).c_str());
        return true;
    }

    for (size_t i = 1; i < lines.size(); ++i) {
        std::filesystem::path pluginPath;
        try {
            pluginPath = path / pathFromUTF8(lines[i]);
            pluginPath += libraryExtension;
            loadPlugin(pluginPath, true);
        } catch (VSNoEntryPointException &) {
            logMessage(mtCritical, ("Manifest declared plugin has no entry point: " + pluginPath.u8string()).c_str());
        } catch (std::exception &e) {
            logMessage(mtCritical, e.what());
        }
    }

    return true;
}

bool VSCore::loadAllPluginsInPath(const std::filesystem::path &path, bool pluginRoot) {
    if (path.empty())
        return false;

    if (pluginRoot || !loadPluginManifest(path)) {
        try {
            for (const auto &iter : std::filesystem::directory_iterator(path)) {
                std::error_code ec;
                if (iter.is_regular_file(ec) && !ec && iter.path().extension() == libraryExtension) {
                    try {
                        loadPlugin(iter.path());
                    } catch (VSNoEntryPointException &) {
                        // do nothing since we may encounter supporting dlls without an entry point
                    } catch (std::exception &e) {
                        // std::exception: a file name with no UTF-8 form throws std::system_error on Windows
                        logMessage(mtWarning, e.what());
                    }
                } else if (iter.is_directory(ec) && !ec) {
                    loadAllPluginsInPath(iter.path());
                }
            }
        } catch (std::filesystem::filesystem_error &) {
            return false;
        }
    }

    return true;
}

void VSCore::filterInstanceCreated() noexcept {
    ++numFilterInstances;
}

void VSCore::filterInstanceDestroyed() noexcept {
    if (!--numFilterInstances) {
        assert(coreFreed);
        delete this;
    }
}

struct VSCoreShittyFreeList {
    VSFilterFree freeFunc;
    void *instanceData;
    VSCore *core;
    VSCoreShittyFreeList *next;
};

void VSCore::destroyFilterInstance(VSNode *node) {
    static thread_local int freeDepth = 0;
    static thread_local VSCoreShittyFreeList *nodeFreeList = nullptr;
    freeDepth++;

    if (enableFilterTiming)
        freedNodeProcessingTime += node->processingTime;

    if (node->freeFunc) {
        nodeFreeList = new VSCoreShittyFreeList({ node->freeFunc, node->instanceData, this, nodeFreeList });
    } else {
        filterInstanceDestroyed();
    }

    if (freeDepth == 1) {
        while (nodeFreeList) {
            VSCoreShittyFreeList *current = nodeFreeList;
            nodeFreeList = current->next;
            VSCore *owner = current->core;
            VS_LOCK_BOUNDARY("a filter's free callback");
            current->freeFunc(current->instanceData, owner, &vs_internal_vsapi);
            delete current;
            owner->filterInstanceDestroyed();
        }
    }

    freeDepth--;
}

void VSCore::clearCaches(bool resetSize) {
    std::lock_guard<std::mutex> lock(cacheLock);
    VS_LOCK_HELD(vsLockCacheSet);
    for (const auto &iter : caches)
        iter->clearCache(resetSize);
}

void VSCore::releaseGPUMemory() {
    VSVulkanDevice *dev = vulkanDev.load();
    if (!dev)
        return;
    dev->sweepExecPools();
    vulkanTrans->releaseIdle(std::chrono::steady_clock::duration::zero());
    dev->trimAllocator();
}

void VSCore::refreshVulkanExecBudget() {
    if (VSVulkanDevice *dev = vulkanDev.load())
        dev->setExecRetainedBudget(memory->gpu_limit() / 4);
}

void VSCore::gpuMemoryPanic() {
    /* The allocator's escalation path: the driver refused an allocation, so every cached GPU
       frame goes, fixed size caches included — a failed frame is strictly worse than any
       cache miss. Host caches are left alone; their bytes cannot become VRAM. The exec pool
       sweep has already run by the time this is called. */
    {
        std::lock_guard<std::mutex> lock(cacheLock);
        VS_LOCK_HELD(vsLockCacheSet);
        for (const auto &iter : caches) {
            if (iter->isGPUOutput())
                iter->clearCache(true);
        }
    }
    if (VSVulkanDevice *dev = vulkanDev.load()) {
        /* Idle staging goes too, whatever its age: on unified memory it is the very memory
           the driver just ran out of. Never a slot in use or one the GPU is still copying. */
        vulkanTrans->releaseIdle(std::chrono::steady_clock::duration::zero());
        dev->trimAllocator();
    }
}

bool VSCore::getNodeTiming() noexcept {
    return enableFilterTiming;
}

void VSCore::setNodeTiming(bool enable) noexcept {
    enableFilterTiming = enable;
}

int64_t VSCore::getFreedNodeProcessingTime(bool reset) noexcept {
    if (reset)
        return freedNodeProcessingTime.exchange(0);
    return freedNodeProcessingTime.load();
}

std::filesystem::path VSCore::getLibraryPath() {
#ifdef VS_TARGET_OS_WINDOWS
    HMODULE module;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCWSTR)&vs_internal_vsapi, &module);
    std::vector<wchar_t> pathBuf(65536);
    GetModuleFileNameW(module, pathBuf.data(), (DWORD)pathBuf.size());
    return pathBuf.data();
#else
    Dl_info info = {};
    if (dladdr(&vs_internal_vsapi, &info))
        return info.dli_fname;
#endif
    return {};
}

// Internal plugin initialization functions
void textInitialize(VSPlugin *plugin, const VSPLUGINAPI *vspapi);
void resizeInitialize(VSPlugin *plugin, const VSPLUGINAPI *vspapi);
void internalFiltersInitialize(VSPlugin *plugin, const VSPLUGINAPI *vspapi);

VSCore::VSCore(int flags) :
    numFilterInstances(1),
    creationFlags(flags & (ccfEnableGraphInspection | ccfDisableAutoLoading | ccfDisableLibraryUnloading | ccfEnableFrameRefDebug)),
    freedNodeProcessingTime(0),
    cpuLevel(INT_MAX),
    memory(new vs::MemoryUse()),
    enableGraphInspection(creationFlags & ccfEnableGraphInspection),
    enableFrameRefDebug(creationFlags & ccfEnableFrameRefDebug) {

#ifdef VS_TARGET_CPU_X86
    if (!vs_isSSEStateOk())
        logFatal("Bad SSE state detected when creating new core");
#endif

    disableLibraryUnloading = !!(creationFlags & ccfDisableLibraryUnloading);
    bool disableAutoLoading = !!(creationFlags & ccfDisableAutoLoading);
    threadPool = new VSThreadPool(this);

    auto libraryPath = getLibraryPath();

    auto libraryExtension = libraryPath.extension();
    if (libraryExtension != ".dll" && libraryExtension != ".so" && libraryExtension != ".dylib") {
        libraryPath.replace_extension("");
        libraryExtension = libraryPath.extension();
    }
    libraryPath = libraryPath.parent_path();
    assert(!libraryPath.empty());

    // The internal plugin units, the loading is a bit special so they can get special flags
    auto internalPluginPath = libraryPath / "libvapoursynthfilters";
    internalPluginPath += libraryExtension;
    VSPlugin *p = nullptr;
    // Bypass normal pllugin loading to use special settings for the internal filters
    try {
        p = new VSPlugin(internalPluginPath, "", "", false, true, "_", this);
    } catch (VSException &e) {
        logFatal("Failed to load " + internalPluginPath.u8string() + " with error: " + e.what());
    }

    loadPluginInitialize(p, &vs_internal_vspapi);
    internalFiltersInitialize(p, &vs_internal_vspapi);
    p->lock();
    plugins.insert(std::make_pair(p->getID(), p));

    p = new VSPlugin(this);
    resizeInitialize(p, &vs_internal_vspapi);
    plugins.insert(std::make_pair(p->getID(), p));

    p = new VSPlugin(this);
    textInitialize(p, &vs_internal_vspapi);
    plugins.insert(std::make_pair(p->getID(), p));



    // New site-packages relative plugin loading
    if (!disableAutoLoading) {
#ifdef VS_TARGET_OS_WINDOWS
        loadAllPluginsInPath(libraryPath / L"plugins", true);

        const wchar_t *extraPluginPath = _wgetenv(L"VAPOURSYNTH_EXTRA_PLUGIN_PATH");
        if (extraPluginPath && wcslen(extraPluginPath) > 0)
            loadAllPluginsInPath(extraPluginPath, true);
#else
        loadAllPluginsInPath(libraryPath / "plugins", true);

        const char *extraPluginPath = std::getenv("VAPOURSYNTH_EXTRA_PLUGIN_PATH");
        if (extraPluginPath && strlen(extraPluginPath) > 0)
            loadAllPluginsInPath(extraPluginPath, true);
#endif
    }
}

void VSCore::freeCore() {
    auto safe_to_string = [](auto x) -> std::string { try { return std::to_string(x); } catch (...) { return ""; } };

    if (coreFreed)
        logFatal("Double free of core");
    coreFreed = true;
    threadPool->waitForDone();
    if (VSVulkanDevice *dev = vulkanDev.load()) {
        /* What queued work pinned goes back only when somebody sweeps, and the last submission
           of a graph has nobody behind it to do the sweeping: a download's source frame sits on
           the transfer pool's context from the moment its copy completes until that pool is
           acquired from, submitted on, swept or destroyed. Nothing between here and the count
           below did any of those, so every graph ending in GPUDownload reported its last source
           frame as leaked and held that VRAM until the core was destructed. Sweeping runs
           release callbacks, which is why it is here rather than under any lock; the thread
           pool is already done, so nothing can add to what this finds. */
        dev->sweepExecPools();
    }
    if (vulkanTrans)
        vulkanTrans->releaseIdle(std::chrono::steady_clock::duration::zero());
    if (numFilterInstances > 1)
        logMessage(mtWarning, "Core freed but " + safe_to_string(numFilterInstances.load() - 1) + " filter instance(s) still exist");
    if (memory->allocated_bytes())
        logMessage(mtWarning, "Core freed but " + safe_to_string(memory->allocated_bytes()) + " bytes still allocated in framebuffers");
    if (VSVulkanDevice *dev = vulkanDev.load()) {
        uint64_t gpuLive = dev->allocatorStats().usedBytes;
        if (gpuLive)
            logMessage(mtWarning, "Core freed but " + safe_to_string(gpuLive) + " bytes still allocated in GPU framebuffers");
    }
    // Remove all message handlers on free to prevent a zombie core from crashing the whole application by calling a no longer usable
    // message handler
    removeAllLogHandlers();
    // Release the extra filter instance that always keeps the core alive
    filterInstanceDestroyed();
}

VSCore::~VSCore() {
    delete threadPool;
    for(const auto &iter : plugins)
        delete iter.second;
    plugins.clear();
    if (VSVulkanDevice *dev = vulkanDev.load()) {
        /* Retracted before the transfer rings go, since the pressure path reaches them. The
           device may outlive this core through surviving frames, and a late pooled
           allocation must not call back into a deleted core. The account callbacks stay:
           MemoryUse gates its own deletion on both pools reaching zero. */
        dev->setPressureCallback(nullptr, nullptr);
    }
    vulkanTrans.reset();
    if (VSVulkanDevice *dev = vulkanDev.load()) {
        dev->onCoreFreed();
        vulkanDev = nullptr;
    }
    /* The frames left are the ones that outlive the core, which must not look for it when they go. */
    {
        std::lock_guard<std::mutex> lock(frameRefMutex);
        for (VSFrame *frame : frameRefs)
            frame->frameRefDebug = false;
    }
    memory->on_core_freed();
}

VSPlugin *VSCore::getPluginByID(const std::string &identifier) {
    std::lock_guard<std::recursive_mutex> lock(pluginLock);
    auto p = plugins.find(identifier);
    if (p != plugins.end())
        return p->second;
    return nullptr;
}

VSPlugin *VSCore::getPluginByNamespace(const std::string &ns) {
    std::lock_guard<std::recursive_mutex> lock(pluginLock);
    for (const auto &iter : plugins) {
        if (iter.second->getNamespace() == ns)
            return iter.second;
    }
    return nullptr;
}

VSPlugin *VSCore::getNextPlugin(VSPlugin *plugin) {
    std::lock_guard<std::recursive_mutex> lock(pluginLock);
    if (plugin == nullptr) {
        return (plugins.begin() != plugins.end()) ? plugins.begin()->second : nullptr;
    } else {
        auto it = plugins.find(plugin->getID());
        if (it != plugins.end())
            ++it;
        return (it != plugins.end()) ? it->second : nullptr;
    }
}

void VSCore::loadPlugin(const std::filesystem::path &filename, bool loadCPUOptimized, const std::string &forcedNamespace, const std::string &forcedId, bool altSearchPath) {
    std::unique_ptr<VSPlugin> p(new VSPlugin(filename, forcedNamespace, forcedId, altSearchPath, loadCPUOptimized, ".", this));

    std::lock_guard<std::recursive_mutex> lock(pluginLock);

    VSPlugin *already_loaded_plugin = getPluginByID(p->getID());
    if (already_loaded_plugin) {
        std::string error = "Plugin " + filename.u8string() + " already loaded (" + p->getID() + ")";
        if (already_loaded_plugin->getFilename().size())
            error += " from " + already_loaded_plugin->getFilename();
        throw VSException(error);
    }

    already_loaded_plugin = getPluginByNamespace(p->getNamespace());
    if (already_loaded_plugin) {
        std::string error = "Plugin load of " + filename.u8string() + " failed, namespace " + p->getNamespace() + " already populated";
        if (already_loaded_plugin->getFilename().size())
            error += " by " + already_loaded_plugin->getFilename();
        throw VSException(error);
    }

    plugins.insert(std::make_pair(p->getID(), p.get()));
    p.release();
}

void VSCore::createVideoFilter(VSMap *out, const std::string &name, const VSVideoInfo *vi, VSFilterGetFrame getFrame, VSFilterFree free, VSFilterMode filterMode, const VSFilterDependency *dependencies, int numDeps, void *instanceData, bool gpuOutput) {
    try {
        VSNode *node = new VSNode(name, vi, getFrame, free, filterMode, dependencies, numDeps, instanceData, gpuOutput, nullptr, this);
        vs_internal_vsapi.mapConsumeNode(out, "clip", node, maAppend);
    } catch (VSException &e) {
        vs_internal_vsapi.mapSetError(out, e.what());
    }
}

VSNode *VSCore::createVideoFilter(const std::string &name, const VSVideoInfo *vi, VSFilterGetFrame getFrame, VSFilterFree free, VSFilterMode filterMode, const VSFilterDependency *dependencies, int numDeps, void *instanceData, bool gpuOutput) {
    try {
        return new VSNode(name, vi, getFrame, free, filterMode, dependencies, numDeps, instanceData, gpuOutput, nullptr, this);
    } catch (VSException &) {
        return nullptr;
    }
}

void VSCore::createAudioFilter(VSMap *out, const std::string &name, const VSAudioInfo *ai, VSFilterGetFrame getFrame, VSFilterFree free, VSFilterMode filterMode, const VSFilterDependency *dependencies, int numDeps, void *instanceData) {
    try {
        VSNode *node = new VSNode(name, ai, getFrame, free, filterMode, dependencies, numDeps, instanceData, this);
        vs_internal_vsapi.mapConsumeNode(out, "clip", node, maAppend);
    } catch (VSException &e) {
        vs_internal_vsapi.mapSetError(out, e.what());
    }
}

VSNode *VSCore::createAudioFilter(const std::string &name, const VSAudioInfo *ai, VSFilterGetFrame getFrame, VSFilterFree free, VSFilterMode filterMode, const VSFilterDependency *dependencies, int numDeps, void *instanceData) {
    try {
        return new VSNode(name, ai, getFrame, free, filterMode, dependencies, numDeps, instanceData, this);
    } catch (VSException &) {
        return nullptr;
    }
}

VSPlugin::VSPlugin(VSCore *core)
    : libHandle(0), core(core) {
}

int VSCore::getCpuLevel() const {
    return cpuLevel;
}

int VSCore::setCpuLevel(int cpu) {
    return cpuLevel.exchange(cpu);
}

VSPlugin::VSPlugin(const std::filesystem::path &relFilename, const std::string &forcedNamespace, const std::string &forcedId, bool altSearchPath, bool loadCPUOptimized, std::string separator, VSCore *core)
    : fnamespace(forcedNamespace), id(forcedId), core(core) {
    std::filesystem::path fullPath = std::filesystem::absolute(relFilename);

#ifdef VS_TARGET_CPU_X86
    if (loadCPUOptimized) {
        int abiLevel = doGetX86ABILevel();

        auto tryABILevel = [&fullPath, &separator](int level) -> bool {
            std::filesystem::path newExtension; 
            if (level == 4)
                newExtension = std::filesystem::u8path(separator + "zn4");
            else if (level == 3)
                newExtension = std::filesystem::u8path(separator + "avx512");
            else if (level == 2)
                newExtension = std::filesystem::u8path(separator + "avx2");
            newExtension += fullPath.extension();

            std::filesystem::path abiLevelPath = std::filesystem::path(fullPath).replace_extension();
            abiLevelPath += newExtension;
            if (std::filesystem::exists(abiLevelPath)) {
                fullPath = abiLevelPath;
                return true;
            }
            return false;
            };

        for (int level = abiLevel; level > 1; --level)
            if (tryABILevel(level))
                break;
    }
#endif

    filename = fullPath.generic_u8string();

#ifdef VS_TARGET_OS_WINDOWS
    libHandle = LoadLibraryEx(fullPath.c_str(), nullptr, altSearchPath ? 0 : (LOAD_LIBRARY_SEARCH_DEFAULT_DIRS | LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR));

    if (libHandle == nullptr) {
        DWORD lastError = GetLastError();

        if (lastError == 126)
            throw VSException("Failed to load " + relFilename.u8string() + ". GetLastError() returned " + std::to_string(lastError) + ". The file you tried to load or one of its dependencies is probably missing.");
        throw VSException("Failed to load " + relFilename.u8string() + ". GetLastError() returned " + std::to_string(lastError) + ".");
    }

    VSInitPlugin pluginInit = reinterpret_cast<VSInitPlugin>(GetProcAddress(libHandle, "VapourSynthPluginInit2"));

    if (!pluginInit)
        pluginInit = reinterpret_cast<VSInitPlugin>(GetProcAddress(libHandle, "_VapourSynthPluginInit2@8"));

    if (!pluginInit) {
        /* API 3 is gone, but its entry point is still probed so that a plugin using it gets an
           error saying so rather than being silently skipped as not a plugin at all. */
        bool isAPI3 = GetProcAddress(libHandle, "VapourSynthPluginInit") || GetProcAddress(libHandle, "_VapourSynthPluginInit@12");
        if (!core->disableLibraryUnloading)
            FreeLibrary(libHandle);
        if (isAPI3)
            throw VSException("Plugin " + relFilename.u8string() + " uses API 3, which is no longer supported.");
        throw VSNoEntryPointException("No entry point found in " + relFilename.u8string());
    }
#else
    libHandle = dlopen(fullPath.c_str(), RTLD_LAZY);

    if (!libHandle) {
        const char *dlError = dlerror();
        if (dlError)
            throw VSException("Failed to load " + relFilename.u8string() + ". Error given: " + dlError);
        else
            throw VSException("Failed to load " + relFilename.u8string());
    }

    VSInitPlugin pluginInit = reinterpret_cast<VSInitPlugin>(dlsym(libHandle, "VapourSynthPluginInit2"));

    if (!pluginInit) {
        /* See the comment on the Windows side: probed only to name the reason. */
        bool isAPI3 = dlsym(libHandle, "VapourSynthPluginInit") != nullptr;
        if (!core->disableLibraryUnloading)
            dlclose(libHandle);
        if (isAPI3)
            throw VSException("Plugin " + relFilename.u8string() + " uses API 3, which is no longer supported.");
        throw VSNoEntryPointException("No entry point found in " + relFilename.u8string());
    }
#endif
    pluginInit(this, &vs_internal_vspapi);

#ifdef VS_TARGET_CPU_X86
    if (!vs_isSSEStateOk())
        core->logFatal("Bad SSE state detected after loading " + filename);
#endif

    if (readOnlySet)
        readOnly = true;

    bool supported = (apiMajor == VAPOURSYNTH_API_MAJOR && apiMinor <= VAPOURSYNTH_API_LATEST_MINOR);

    if (!supported) {
#ifdef VS_TARGET_OS_WINDOWS
        if (!core->disableLibraryUnloading)
            FreeLibrary(libHandle);
#else
        if (!core->disableLibraryUnloading)
            dlclose(libHandle);
#endif
        throw VSException("Core only supports API R" + std::to_string(VAPOURSYNTH_API_MAJOR) + "." + std::to_string(VAPOURSYNTH_API_LATEST_MINOR) + " but the loaded plugin requires API R" + std::to_string(apiMajor) + "." + std::to_string(apiMinor) + "; Filename: " + relFilename.u8string() + "; Name: " + fullname);
    }
}

VSPlugin::~VSPlugin() {
#ifdef VS_TARGET_OS_WINDOWS
    if (libHandle && !core->disableLibraryUnloading)
        FreeLibrary(libHandle);
#else
    if (libHandle && !core->disableLibraryUnloading)
        dlclose(libHandle);
#endif
}

bool VSPlugin::configPlugin(const std::string &identifier, const std::string &pluginNamespace, const std::string &fullname, int pluginVersion, int apiVersion, int flags) {
    if (hasConfig)
        core->logFatal("Attempted to configure plugin " + identifier + " twice");

    if (flags & ~pcModifiable)
        core->logFatal("Invalid flags passed to configPlugin() by " + identifier);

    if (id.empty())
        id = identifier;

    if (fnamespace.empty())
        fnamespace = pluginNamespace;

    this->pluginVersion = pluginVersion;
    this->fullname = fullname;

    apiMajor = apiVersion;
    if (apiMajor >= 0x10000) {
        apiMinor = (apiMajor & 0xFFFF);
        apiMajor >>= 16;
    }

    readOnlySet = !(flags & pcModifiable);
    hasConfig = true;
    return true;
}

bool VSPlugin::registerFunction(const std::string &name, const std::string &args, const std::string &returnType, VSPublicFunction argsFunc, void *functionData) {
    if (readOnly) {
        core->logMessage(mtCritical, "API MISUSE! Tried to register function " + name + " but plugin " + id + " is read only");
        return false;
    }

    if (!isValidIdentifier(name)) {
        core->logMessage(mtCritical, "API MISUSE! Plugin " + id + " tried to register '" + name + "' which is an illegal identifier");
        return false;
    }

    /* Built under the lock and logged after it. Log handlers run code the core did not write, and
       the Python one takes the GIL, which a binding looking up this plugin's functions may hold
       while it waits for this lock: a modifiable plugin registers at any time, so the two can
       meet. */
    std::string misuse;
    {
        std::lock_guard<std::mutex> lock(functionLock);
        if (funcs.count(name)) {
            misuse = "API MISUSE! Tried to register function '" + name + "' more than once for plugin " + id;
        } else {
            try {
                funcs.emplace(std::make_pair(name, VSPluginFunction(name, args, returnType, argsFunc, functionData, this)));
            } catch (std::runtime_error &e) {
                misuse = "API MISUSE! Function '" + name + "' failed to register with error: " + e.what();
            }
        }
    }
    if (!misuse.empty()) {
        core->logMessage(mtCritical, misuse);
        return false;
    }
    return true;
}

VSMap *VSPlugin::invoke(const std::string &funcName, const VSMap &args) {
    VSPluginFunction *func = nullptr;
    {
        std::lock_guard<std::mutex> lock(functionLock);
        auto it = funcs.find(funcName);
        if (it != funcs.end())
            func = &it->second;
    }
    if (func)
        return func->invoke(args);
    VSMap *v = new VSMap();
    vs_internal_vsapi.mapSetError(v, ("Function '" + funcName + "' not found in " + id).c_str());
    return v;
}

VSPluginFunction *VSPlugin::getNextFunction(VSPluginFunction *func) {
    std::lock_guard<std::mutex> lock(functionLock);
    if (func == nullptr) {
        return (funcs.begin() != funcs.end()) ? &funcs.begin()->second : nullptr;
    } else {
        auto it = funcs.find(func->getName());
        if (it != funcs.end())
            ++it;
        return (it != funcs.end()) ? &it->second : nullptr;
    }
}

VSPluginFunction *VSPlugin::getFunctionByName(const std::string name) {
    std::lock_guard<std::mutex> lock(functionLock);
    auto it = funcs.find(name);
    if (it != funcs.end())
        return &it->second;
    return nullptr;
}

VSNode::VSCache::CacheAction VSNode::VSCache::recommendSize() {
    int total = hits + nearMiss + farMiss;

    if (total == 0)
        return CacheAction::Decay;

    if (total < 30)
        return CacheAction::NoChange; // not enough requests to know what to do so keep it this way

    bool shrink = (nearMiss == 0 && hits == 0); // shrink if there were no hits or even close to hitting
    bool grow = ((nearMiss * 20) >= total); // grow if 5% or more are near misses

    if (grow) { // growing the cache would be beneficial
        clearStats();
        return CacheAction::Grow;
    } else if (shrink) { // probably a linear scan, no reason to waste space here
        clearStats();
        return CacheAction::Shrink;
    } else {
        clearStats();
        return CacheAction::NoChange; // probably fine the way it is
    }
}

inline VSNode::VSCache::VSCache(int maxSize, int maxHistorySize, bool fixedSize)
    : maxSize(maxSize), maxHistorySize(maxHistorySize), fixedSize(fixedSize) {
    clear();
}

inline PVSFrame VSNode::VSCache::object(const int key) {
    return this->relink(key);
}

inline bool VSNode::VSCache::remove(const int key) {
    auto i = hash.find(key);

    if (i == hash.end()) {
        return false;
    } else {
        unlink(i->second);
        return true;
    }
}


bool VSNode::VSCache::insert(const int akey, const PVSFrame &aobject) {
    assert(aobject);
    assert(akey >= 0);
    remove(akey);
    auto i = hash.insert(std::make_pair(akey, Node(akey, aobject)));
    currentSize++;
    currentBytes += aobject->totalByteSize();
    Node *n = &i.first->second;

    if (first)
        first->prevNode = n;

    n->nextNode = first;
    first = n;

    if (!last)
        last = first;

    evictFrames(maxSize, SIZE_MAX);

    return true;
}


size_t VSNode::VSCache::evictFrames(int maxCount, size_t byteBudget) {
    size_t freed = 0;

    // turn cached frames into history nodes until both the count and byte conditions hold
    while (currentSize > maxCount && freed < byteBudget) {
        if (!weakpoint)
            weakpoint = last;
        else
            weakpoint = weakpoint->prevNode;

        if (weakpoint) {
            freed += subtractFrameBytes(*weakpoint);
            weakpoint->frame.reset();
        }

        currentSize--;
        historySize++;
    }

    // remove history until the tail is small enough
    while (last && historySize > maxHistorySize)
        unlink(*last);

    return freed;
}

size_t VSNode::VSCache::dropLRUFrames(size_t maxBytes) {
    size_t freed = evictFrames(0, maxBytes);

    // lower the ceiling to match so the freed memory doesn't immediately get reclaimed but never
    // below the reseed size so the cache can relearn its working set once the pressure is gone
    if (maxSize > reSeedSize())
        maxSize = std::max(reSeedSize(), currentSize);
    return freed;
}

void VSNode::VSCache::adjustSize(bool memoryComfortable, uint64_t completedExtFrames) {
    if (fixedSize)
        return;

    if (hits + nearMiss + farMiss > 0)
        lastActivityExtFrames = completedExtFrames;
    else if (completedExtFrames - lastActivityExtFrames < deadBranchDelay)
        return;

    // recommendSize clears the counters, so the measured reuse distance has to be taken first
    int wantedSize = deepestNearMiss;

    switch (recommendSize()) {
    case VSCache::CacheAction::Decay:
        setMaxFrames(std::max(getMaxFrames() - 2, userSize));
        break;
    case VSCache::CacheAction::Grow:
        if (memoryComfortable)
            setMaxFrames(std::max(getMaxFrames() + 2, wantedSize));
        break;
    case VSCache::CacheAction::Shrink:
        // No hits and nothing even close to one. That is either a linear scan, where the cache is
        // useless and should shrink, or a cycle longer than the window, where it should grow a lot.
        // The two are indistinguishable until the window is extended, so probe further out first
        // and only conclude the cache is useless once a full length history still finds nothing.
        if (getMaxHistory() < cacheHistoryMax)
            setMaxHistory(std::min(getMaxHistory() * 2, cacheHistoryMax));
        else
            setMaxFrames(std::max(getMaxFrames() - 1, userSize));
        break;
    default:
        break;
    }
}

std::string VSCore::getFrameRefInfo() {
    std::lock_guard<std::mutex> lock(frameRefMutex);
    std::string info;
    info.reserve(65000);
    info += "FrameData START (num frames: " + std::to_string(frameRefs.size()) + ")\n";
    for (const auto &frame : frameRefs)
        info += frame->debugAllocationInfo + "\n";
    info += "FrameData END (num frames: " + std::to_string(frameRefs.size()) + ")\n";
    return info;
}

#ifdef VS_TARGET_CPU_X86
static ptrdiff_t alignmentHelper() {
    return getCPUFeatures()->avx512_f ? 64 : 32;
}

ptrdiff_t VSFrame::alignment = alignmentHelper();
#else
ptrdiff_t VSFrame::alignment = 32;
#endif

thread_local VSNode *VSCore::currentProcessingNode = nullptr;
thread_local PVSFunctionFrame VSCore::functionFrame;
std::atomic<uint64_t> VSFrame::allocationSeq = 0;