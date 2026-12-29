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

#ifndef VSCORE_H
#define VSCORE_H

#include "VapourSynth4.h"
#include "intrusive_ptr.h"
#include "memoryuse.h"
#include <cstdlib>
#include <stdexcept>
#include <string>
#include <cstring>
#include <cassert>
#include <vector>
#include <deque>
#include <list>
#include <set>
#include <map>
#include <unordered_map>
#include <memory>
#include <atomic>
#include <mutex>
#include <thread>
#include <condition_variable>
#include <algorithm>
#include <tuple>
#include <filesystem>
#include <chrono>

#ifdef VS_TARGET_OS_WINDOWS
#    define WIN32_LEAN_AND_MEAN
#    include <windows.h>
#else
#    include <dlfcn.h>
#endif

#ifdef VS_FRAME_GUARD
static const uint32_t VS_FRAME_GUARD_PATTERN = 0xDEADBEEF;
#endif

#define VS_FATAL_ERROR(msg) do { fprintf(stderr, "%s\n", (msg)); std::terminate(); } while (false)


struct VSFrame;
struct VSCore;
class VSCache;
struct VSNode;
class VSThreadPool;
struct VSFrameContext;
struct VSFunction;
class VSVulkanDevice;
class VSVulkanTransfer;
struct VSVulkanPlane;
class VSMapData;
struct VSFusableFilter;
class VSTrackedLock;

typedef vs_intrusive_ptr<VSFrame> PVSFrame;
typedef vs_intrusive_ptr<VSNode> PVSNode;
typedef vs_intrusive_ptr<VSFunction> PVSFunction;
typedef vs_intrusive_ptr<VSFrameContext> PVSFrameContext;

extern const VSPLUGINAPI vs_internal_vspapi;
extern const VSAPI vs_internal_vsapi;

class VSException : public std::runtime_error {
    using std::runtime_error::runtime_error;
};

class VSNoEntryPointException : public VSException {
    using VSException::VSException;
};

typedef std::pair<VSNode *, int> NodeOutputKey;

template<>
struct std::hash<NodeOutputKey> {
    inline size_t operator()(const NodeOutputKey &val) const {
        size_t h = reinterpret_cast<size_t>(std::get<0>(val)) >> 4;
        h ^= static_cast<size_t>(std::get<1>(val)) * 0x9e3779b97f4a7c15ULL;
        return h;
    }
};

struct VSFunction {
private:
    std::atomic<long> refcount;
    VSPublicFunction func;
    void *userData;
    VSFreeFunctionData freeFunction;
    VSCore *core; // never dereferenced, only passed on to the callback and may therefore be NULL
    ~VSFunction();
public:
    void add_ref() noexcept {
        ++refcount;
    }

    void release() noexcept {
        assert(refcount > 0);
        if (--refcount == 0)
            delete this;
    }

    VSFunction(VSPublicFunction func, void *userData, VSFreeFunctionData free, VSCore *core);
    void call(const VSMap *in, VSMap *out);
};

class VSArrayBase {
protected:
    std::atomic<long> refcount;
    VSPropertyType ftype;
    size_t fsize = 0;
    explicit VSArrayBase(VSPropertyType type) : refcount(1), ftype(type) {}
    virtual ~VSArrayBase() {}
public:
    VSPropertyType type() const {
        return ftype;
    }

    size_t size() const {
        return fsize;
    }

    bool unique() const noexcept {
        return (refcount == 1);
    }

    void add_ref() noexcept {
        ++refcount;
    }

    void release() noexcept {
        assert(refcount > 0);
        if (--refcount == 0)
            delete this;
    }

    virtual VSArrayBase *copy() const noexcept = 0;
};

typedef vs_intrusive_ptr<VSArrayBase> PVSArrayBase;

template<typename T, VSPropertyType propType>
class VSArray final : public VSArrayBase {
private:
    T singleData = {};
    std::vector<T> data;
public:
    explicit VSArray() noexcept : VSArrayBase(propType) {}

    explicit VSArray(const VSArray &other) noexcept : VSArrayBase(other.ftype) {
        fsize = other.fsize;
        if (fsize == 1)
            singleData = other.singleData;
        else if (fsize > 1)
            data = other.data;
    }

    explicit VSArray(const T *val, size_t count) noexcept : VSArrayBase(propType) { // only enable for POD types
        fsize = count;
        if (count == 1) {
            singleData = *val;
        } else {
            data.resize(count);
            memcpy(data.data(), val, sizeof(T) * count);
        }
    }

    virtual VSArrayBase *copy() const noexcept {
        return new VSArray(*this);
    }

    const T *getDataPointer() const noexcept { // only enable for POD types
        if (fsize == 1)
            return &singleData;
        else
            return data.data();
    }

    void push_back(const T &val) noexcept {
        if (fsize == 0) {
            singleData = val;
        } else if (fsize == 1) {
            data.reserve(8);
            data.push_back(std::move(singleData));
            data.push_back(val);
        } else {
            if (data.capacity() == data.size())
                data.reserve(data.capacity() * 2);
            data.push_back(val);
        }
        fsize++;
    }

    const T &at(size_t pos) const noexcept {
        assert(pos < fsize);
        if (fsize == 1)
            return singleData;
        else
            return data.at(pos);
    }
};

class VSMapData {
public:
    VSDataTypeHint typeHint;
    std::string data;
};


typedef VSArray<int64_t, ptInt> VSIntArray;
typedef VSArray<double, ptFloat> VSFloatArray;
typedef VSArray<VSMapData, ptData> VSDataArray;
typedef VSArray<PVSNode, ptVideoNode> VSVideoNodeArray;
typedef VSArray<PVSNode, ptAudioNode> VSAudioNodeArray;
typedef VSArray<PVSFrame, ptVideoFrame> VSVideoFrameArray;
typedef VSArray<PVSFrame, ptAudioFrame> VSAudioFrameArray;
typedef VSArray<PVSFunction, ptFunction> VSFunctionArray;

class VSMapStorage {
private:
    std::atomic<long> refcount;
public:
    std::map<std::string, PVSArrayBase> data;
    bool error;

    explicit VSMapStorage() : refcount(1), error(false) {}

    explicit VSMapStorage(const VSMapStorage &s) : refcount(1), data(s.data), error(s.error) {
    }

    void clear() noexcept {
        data.clear();
        error = false;
    }

    bool unique() noexcept {
        return (refcount == 1);
    };

    void add_ref() noexcept {
        ++refcount;
    }

    void release() noexcept {
        assert(refcount > 0);
        if (--refcount == 0)
            delete this;
    }
};

typedef vs_intrusive_ptr<VSMapStorage> PVSMapStorage;

struct VSMap {
private:
    PVSMapStorage data;
    bool frameProperties = false;
public:
    VSMap(const VSMap *map = nullptr, bool frameProperties = false) : data(map ? map->data : new VSMapStorage()), frameProperties(frameProperties) {
    }

    VSMap &operator=(const VSMap &map) {
        data = map.data;
        return *this;
    }

    bool isFrameProperties() const {
        return frameProperties;
    }

    static constexpr bool refusedInFrameProperties(VSPropertyType type) {
        return type == ptVideoNode || type == ptAudioNode || type == ptFunction;
    }

    bool detach() {
        if (!data->unique()) {
            data = new VSMapStorage(*data);
            return true;
        }
        return false;
    }

    VSArrayBase *find(const std::string &key) const {
        auto it = data->data.find(key);
        return (it == data->data.end()) ? nullptr : it->second.get();
    }

    VSArrayBase *detach(const std::string &key) {
        detach();
        auto it = data->data.find(key);
        if (it != data->data.end()) {
            if (!it->second->unique())
                it->second = it->second->copy();
            return it->second.get();
        }
        return nullptr;
    }

    bool erase(const std::string &key) {
        auto it = data->data.find(key);
        if (it != data->data.end()) {
            if (detach())
                it = data->data.find(key);
            data->data.erase(it);
            return true;
        }
        return false;
    }

    void insert(const std::string &key, VSArrayBase *val) {
        detach();
        auto it = data->data.find(key);
        if (it != data->data.end()) {
            it->second = val;
        } else {
            data->data.insert(std::make_pair(key, val));
        }
    }

    void copy(const VSMap *src) {
        if (src == this)
            return;

        /* copyMap has no way to report failure, and dropping the values silently would hide
           the bug, so this is the one place the rule is fatal. */
        if (frameProperties) {
            for (auto &iter : src->data->data) {
                if (refusedInFrameProperties(iter.second->type()))
                    VS_FATAL_ERROR(("copyMap: nodes and functions cannot be stored in frame properties (key '" + iter.first + "')").c_str());
            }
        }

        detach();
        for (auto &iter : src->data->data)
            data->data[iter.first] = iter.second;
    }

    size_t size() const {
        return data->data.size();
    }

    void clear() {
        if (data->unique())
            data->clear();
        else
            data = new VSMapStorage();
    }

    const char *key(size_t n) const {
        if (n >= size())
            return nullptr;
        auto iter = data->data.cbegin();
        std::advance(iter, n);
        return iter->first.c_str();
    }

    /* Whether the map holds any video frame, without looking at the frames. */
    bool holdsVideoFrames() const {
        for (const auto &iter : data->data) {
            if (iter.second->type() == ptVideoFrame)
                return true;
        }
        return false;
    }

    /* Calls f on every video frame the map holds. */
    template<typename F>
    void forEachVideoFrame(F &&f) const {
        for (const auto &iter : data->data) {
            if (iter.second->type() != ptVideoFrame)
                continue;
            const VSVideoFrameArray *frames = static_cast<const VSVideoFrameArray *>(iter.second.get());
            for (size_t i = 0; i < frames->size(); i++)
                f(frames->at(i).get());
        }
    }

    void setError(const std::string &errMsg) {
        clear();
        VSDataArray *arr = new VSDataArray();
        arr->push_back({ dtUtf8, errMsg });
        data->data.insert(std::make_pair("_Error", arr));
        data->error = true;
    }

    bool hasError() const {
        return data->error;
    }

    const char *getErrorMessage() const {
        if (data->error) {
            return reinterpret_cast<VSDataArray *>(data->data.at("_Error").get())->at(0).data.c_str();
        } else {
            return nullptr;
        }
    }

};

/* Residency a signature declares for a video node or frame argument: the unmarked form
   is CPU, the ":gpu" modifier requires GPU residency and ":all" accepts either. For node
   arguments only the strict forms participate in automatic boundary insertion; ":all"
   shifts residency handling to the filter, which adapts and declares its concrete output
   residency per instance through ffGPUOutput. */
enum class VSArgResidency { CPU, GPU, All };

class FilterArgument {
public:
    std::string name;
    VSPropertyType type;

    bool arr;
    bool empty;
    bool opt;
    VSArgResidency residency; /* only meaningful for video node and frame arguments */
    FilterArgument(const std::string &name, VSPropertyType type, bool arr, bool empty, bool opt, VSArgResidency residency = VSArgResidency::CPU)
        : name(name), type(type), arr(arr), empty(empty), opt(opt), residency(residency) {}
};

class VSPlaneData {
private:
    std::atomic<long> refcount;
    vs::MemoryUse *mem; /* null for GPU planes */
    ~VSPlaneData();
public:
    uint8_t *data; /* null for GPU planes, which makes accidental host access crash loudly */
    const size_t size;
    /* The GPU payload, owned. Held as a pointer so this header stays free of Vulkan types;
       destruction waits out the plane's producer before the buffer goes back to the pool. */
    VSVulkanPlane *gpu = nullptr;
    VSVulkanDevice *gpuDevice = nullptr;
    VSPlaneData(size_t dataSize, vs::MemoryUse &mem) noexcept;
    VSPlaneData(VSVulkanPlane *plane, VSVulkanDevice *device, size_t dataSize) noexcept;
    VSPlaneData(const VSPlaneData &d) noexcept;
    bool unique() noexcept;
    void add_ref() noexcept;
    void release() noexcept;
};

struct VSFrame {
    friend struct VSCore;
private:
    std::atomic<long> refcount;
    VSMediaType contentType;
    union {
        VSVideoFormat vf;
        VSAudioFormat af;
    } format;
    VSPlaneData *data[3] = {}; /* only the first data pointer is ever used for audio and is subdivided using the internal offset in height */
    int width; /* stores number of samples for audio */
    int height;
    ptrdiff_t stride[3] = {}; /* stride[0] stores internal offset between audio channels */
    int numPlanes;
    VSMap properties;
    VSCore *core;
    bool frameRefDebug = false;
    bool gpuResident = false;

    /* The copy getExportableFrameFilter made of this frame for foreign APIs, counted, which every
       later request of this frame shares for as long as this frame lives; see prepareForForeign.
       Set once, by the first request to link a copy, and never cleared, so it is read with no
       lock: the link's reference goes only with this frame. */
    mutable std::atomic<VSFrame *> foreignCopy{nullptr};

    std::string debugAllocationInfo;
    static std::atomic<uint64_t> allocationSeq;

    /* With ccfEnableFrameRefDebug, describes the frame and adds it to the core's frameRefs, as the
       last thing every constructor does. */
    void setAllocationInfo() noexcept;
    /* takeBackForeignPlanes' walk over one frame and the frames its properties hold; see there. */
    void collectForeignPlanes(std::vector<VSVulkanPlane *> &planes, std::vector<const VSFrame *> &visited) const;
public:
    static ptrdiff_t alignment;

    static void checkVideoFrameFormat(const VSVideoFormat &f, int width, int height, VSCore *core) noexcept;

#ifdef VS_FRAME_GUARD
    static const int guardSpace = 64;
#else
    static const int guardSpace = 0;
#endif

    VSFrame(const VSVideoFormat &f, int width, int height, const VSFrame *propSrc, VSCore *core) noexcept;
    /* The GPU resident variant: identical layout and strides, planes in VRAM. An upload target
       is a frame GPUUpload is about to write from the host, whose planes are plain rather than
       exportable where the device says so (VSVulkanDevice::plainUploadTargets). */
    VSFrame(const VSVideoFormat &f, int width, int height, const VSFrame *propSrc, VSCore *core, bool gpuFrame, bool uploadTarget = false) noexcept;
    VSFrame(const VSVideoFormat &f, int width, int height, const VSFrame * const *planeSrc, const int *plane, const VSFrame *propSrc, VSCore *core) noexcept;
    VSFrame(const VSAudioFormat &f, int numSamples, const VSFrame *propSrc, VSCore *core) noexcept;
    VSFrame(const VSAudioFormat &f, int numSamples, const VSFrame * const *channelSrc, const int *channel, const VSFrame *propSrc, VSCore *core) noexcept;
    VSFrame(const VSFrame &f) noexcept;
    ~VSFrame();

    void add_ref() noexcept {
        ++refcount;
    }

    void release() noexcept {
        assert(refcount > 0);
        if (--refcount == 0)
            delete this;
    }

    VSMediaType getFrameType() const {
        return contentType;
    }

    bool isGPUResident() const {
        return gpuResident;
    }

    /* Internal access for GPU filters; null on CPU frames or bad plane numbers.
       numPlanes is the channel count for audio frames and can exceed the array size,
       and only data[0] is allocated there, so both bounds and the entry are checked. */
    VSVulkanPlane *getGPUPlane(int plane) {
        return (plane >= 0 && plane < numPlanes && plane < 3 && data[plane]) ? data[plane]->gpu : nullptr;
    }

    const VSVulkanPlane *getGPUPlane(int plane) const {
        return (plane >= 0 && plane < numPlanes && plane < 3 && data[plane]) ? data[plane]->gpu : nullptr;
    }

    /* Whether this frame is the only owner of a plane's storage. Copying a frame shares its
       planes, and on the host that is invisible because getWritePtr duplicates a shared plane
       before handing it out. GPU planes have no such step -- getWritePtr refuses them and the
       copy constructor is fatal for them -- so whoever is about to declare a GPU write is the
       one that has to ask. */
    bool planeIsUnique(int plane) const {
        return plane >= 0 && plane < numPlanes && plane < 3 && data[plane] && data[plane]->unique();
    }

    /* The device the planes live on, for the export path; null on CPU frames. */
    VSVulkanDevice *getGPUDevice() const {
        return numPlanes ? data[0]->gpuDevice : nullptr;
    }

    /* Handing a plane to a foreign API to write, and taking it back when a frame containing it is
       returned or cached: the queue family ownership transfer Vulkan requires of external memory.
       Const because exportGPUPlane takes a const frame and a returned one is const: the hand-over
       needs a frame nobody else holds, and a take-back changes what other holders see only
       through the plane's pair records and hand-off state, both safe to read concurrently. */
    void handPlaneToForeign(int plane) const;
    bool takeBackForeignPlanes(std::string &errorMessage) const;
    /* A plane of this frame still handed to a foreign API, or -1: what the exec declarations
       refuse to touch. */
    int foreignOwnedPlane() const;
    /* Whether exportGPUPlane may give the plane out: one handed to a foreign API already, or one
       handPlaneToForeign would hand over. */
    bool planeExportable(int plane) const;
    /* getExportableFrameFilter's work, on a frame only the caller's frame context holds or not;
       returns a new reference to a frame whose planes are handed over for reading, never to come
       back: this frame itself, or a copy of it shared by every request of this frame. */
    VSFrame *prepareForForeign(std::string &errorMessage) const;

    VSMap &getProperties() {
        return properties;
    }
    const VSMap &getConstProperties() const {
        return properties;
    }
    const VSVideoFormat *getVideoFormat() const {
        assert(contentType == mtVideo);
        return &format.vf;
    }

    int getWidth(int plane) const {
        assert(contentType == mtVideo);
        return width >> (plane ? format.vf.subSamplingW : 0);
    }
    int getHeight(int plane) const {
        assert(contentType == mtVideo);
        return height >> (plane ? format.vf.subSamplingH : 0);
    }
    const VSAudioFormat *getAudioFormat() const {
        assert(contentType == mtAudio);
        return &format.af;
    }
    int getFrameLength() const {
        assert(contentType == mtAudio);
        return width;
    }
    size_t totalByteSize() const {
        size_t total = 0;
        for (int i = 0; i < 3; i++)
            if (data[i])
                total += data[i]->size;
        return total;
    }
    ptrdiff_t getStride(int plane) const;
    const uint8_t *getReadPtr(int plane) const;
    uint8_t *getWritePtr(int plane);

#ifdef VS_FRAME_GUARD
    bool verifyGuardPattern() const;
#endif
};

#define NUM_FRAMECONTEXT_FAST_REQS 10

template<typename T, size_t staticSize>
class SemiStaticVector {
private:
    struct StorageElement {
        alignas(T) std::byte data[sizeof(T)];
    };

    size_t numElems = 0;
    StorageElement staticData[staticSize];
    std::vector<T> dynamicData;
    void freeStatic() noexcept {
        for (size_t pos = 0; pos < std::min(numElems, staticSize); ++pos)
            reinterpret_cast<T *>(&staticData[pos])->~T();
    }
public:
    template<typename ...Args> void emplace_back(Args &&... args) noexcept {
        if (numElems < staticSize) {
            new(&staticData[numElems]) T(std::forward<Args>(args)...);
        } else {
            dynamicData.emplace_back(std::forward<Args>(args)...);
        }
        numElems++;
    }

    void push_back(const T &val) noexcept {
        if (numElems < staticSize) {
            new(&staticData[numElems]) T(val);
        } else {
            dynamicData.push_back(val);
        }
        numElems++;
    }

    void push_back(T &&val) noexcept {
        if (numElems < staticSize) {
            new(&staticData[numElems]) T(std::move(val));
        } else {
            dynamicData.push_back(std::move(val));
        }
        numElems++;
    }

    const T &operator[](size_t pos) const noexcept {
        assert(pos < numElems);
        if (pos < staticSize)
            return *reinterpret_cast<const T *>(&staticData[pos]);
        else
            return dynamicData[pos - staticSize];
    }

    T &operator[](size_t pos) noexcept {
        assert(pos < numElems);
        if (pos < staticSize)
            return *reinterpret_cast<T *>(&staticData[pos]);
        else
            return dynamicData[pos - staticSize];
    }

    size_t size() const noexcept {
        return numElems;
    }

    void clear() noexcept {
        freeStatic();
        dynamicData.clear();
        numElems = 0;
    }

    SemiStaticVector() = default;
    SemiStaticVector(const SemiStaticVector &) = delete;
    SemiStaticVector(SemiStaticVector &&) = delete;
    SemiStaticVector &operator=(const SemiStaticVector &) = delete;
    SemiStaticVector &operator=(SemiStaticVector &&) = delete;

    ~SemiStaticVector() {
        freeStatic();
    }
};

struct VSFrameContext {
    friend class VSThreadPool;
private:
    std::atomic<long> refcount;
    size_t reqOrder;
    size_t numFrameRequests = 0;

    bool error = false;
    bool first = true;
    bool external;
    bool lockOnOutput;
    bool reserveThread;

    /// internal return only
    SemiStaticVector<PVSFrameContext, NUM_FRAMECONTEXT_FAST_REQS> notifyCtxList;

    /// external return only
    VSFrameDoneCallback frameDone;
    void *userData;
    std::string errorMessage;
public:
    SemiStaticVector<NodeOutputKey, NUM_FRAMECONTEXT_FAST_REQS> reqList;
    SemiStaticVector<std::pair<NodeOutputKey, PVSFrame>, NUM_FRAMECONTEXT_FAST_REQS> availableFrames;

    NodeOutputKey key;
    void *frameContext[4];

    void add_ref() noexcept {
        ++refcount;
    }

    void release() noexcept {
        assert(refcount > 0);
        if (--refcount == 0)
            delete this;
    }

    bool hasError() const {
        return error;
    }

    const std::string &getErrorMessage() {
        return errorMessage;
    }

    bool setError(const std::string &errorMsg);
    VSFrameContext(NodeOutputKey key, const PVSFrameContext &notify);
    VSFrameContext(int n, VSNode *node, VSFrameDoneCallback frameDone, void *userData, bool lockOnOutput, bool reserveThread);
};

struct VSFunctionFrame;
typedef std::shared_ptr<VSFunctionFrame> PVSFunctionFrame;

struct VSFunctionFrame {
    std::string name;
    std::string pluginID;
    std::string ns;
    const VSMap *args;
    VSFunctionFrame(const std::string &name, const std::string &pluginID, const std::string &ns, const VSMap *args, PVSFunctionFrame next) : name(name), pluginID(pluginID), ns(ns), args(args), next(next) {};
    ~VSFunctionFrame() { delete args; }
    PVSFunctionFrame next;
};



struct VSNode {
    friend class VSThreadPool;
    friend struct VSCore;
private:
    class VSCache {
    private:
        struct Node {
            inline Node() : key(-1) {}
            inline Node(int key, const PVSFrame &frame) : key(key), frame(frame) {}
            int key;
            PVSFrame frame;
            Node *prevNode = nullptr;
            Node *nextNode = nullptr;
        };

        Node *first;
        Node *weakpoint;
        Node *last;

        std::unordered_map<int, Node> hash;

        int maxSize;
        int currentSize;
        int maxHistorySize;
        int historySize;

        bool fixedSize;

        int hits;
        int nearMiss;
        int farMiss;
        int deepestNearMiss = 0;

        size_t currentBytes;

        // size explicitly requested through setCacheOptions, acts as a floor for all automatic
        // adjustment and eviction so caching can be forced to stick on nodes whose request
        // patterns wouldn't sustain it on their own, like output nodes, 0 means not set
        int userSize = 0;

        // count of externally delivered frames at the last sweep that saw any cache traffic, used
        // to tell dead branches apart from merely slow scripts before emptying a request-less cache
        uint64_t lastActivityExtFrames = 0;

        static constexpr int defaultCacheSize = 20;
        static constexpr int cacheHistoryLookahead = 100;
        static constexpr int cacheHistoryMax = 4096;
        static constexpr uint64_t deadBranchDelay = 2 * cacheHistoryLookahead;

        inline size_t subtractFrameBytes(const Node &n) {
            if (!n.frame)
                return 0;
            size_t frameBytes = n.frame->totalByteSize();
            currentBytes -= frameBytes;
            return frameBytes;
        }

        inline void unlink(Node &n) {
            if (&n == weakpoint)
                weakpoint = weakpoint->nextNode;

            if (n.prevNode)
                n.prevNode->nextNode = n.nextNode;

            if (n.nextNode)
                n.nextNode->prevNode = n.prevNode;

            if (last == &n)
                last = n.prevNode;

            if (first == &n)
                first = n.nextNode;

            if (n.frame) {
                subtractFrameBytes(n);
                currentSize--;
            } else {
                historySize--;
            }

            hash.erase(n.key);
        }

        inline PVSFrame relink(const int key) {
            auto i = hash.find(key);

            if (i == hash.end()) {
                farMiss++;
                return nullptr;
            }

            Node &n = i->second;

            if (!n.frame) {
                nearMiss++;
                int position = 1;
                for (const Node *walk = first; walk && walk != &n; walk = walk->nextNode)
                    position++;
                if (position > deepestNearMiss)
                    deepestNearMiss = position;
                return nullptr;
            }

            hits++;
            Node *origWeakPoint = weakpoint;

            if (&n == origWeakPoint)
                weakpoint = weakpoint->nextNode;

            if (first != &n) {
                if (n.prevNode)
                    n.prevNode->nextNode = n.nextNode;

                if (n.nextNode)
                    n.nextNode->prevNode = n.prevNode;

                if (last == &n)
                    last = n.prevNode;

                n.prevNode = nullptr;
                n.nextNode = first;
                first->prevNode = &n;
                first = &n;
            }

            if (!weakpoint) {
                if (currentSize > maxSize) {
                    weakpoint = last;
                    subtractFrameBytes(*weakpoint);
                    weakpoint->frame.reset();
                }
            } else if (&n == origWeakPoint || historySize > maxHistorySize) {
                weakpoint = weakpoint->prevNode;
                subtractFrameBytes(*weakpoint);
                weakpoint->frame.reset();
            }

            assert(historySize <= maxHistorySize);

            return n.frame;
        }

        size_t evictFrames(int maxCount, size_t byteBudget);
    public:
        enum class CacheAction {
            Grow,
            NoChange,
            Shrink,
            Decay
        };

        VSCache(int maxSize = defaultCacheSize, int maxHistorySize = cacheHistoryLookahead, bool fixedSize = false);

        ~VSCache() {
            clear();
        }

        inline int getMaxFrames() const {
            return maxSize;
        }

        inline void setMaxFrames(int m) {
            maxSize = m;
            evictFrames(maxSize, SIZE_MAX);
        }

        inline int getMaxHistory() const {
            return maxHistorySize;
        }

        inline void setMaxHistory(int m) {
            maxHistorySize = m;
            evictFrames(maxSize, SIZE_MAX);
        }

        inline void setFixedSize(bool fixed) {
            fixedSize = fixed;
        }

        inline bool getFixedSize() const {
            return fixedSize;
        }

        inline void clear() {
            hash.clear();
            first = nullptr;
            last = nullptr;
            weakpoint = nullptr;
            currentSize = 0;
            historySize = 0;
            currentBytes = 0;
            clearStats();
        }

        inline void clearStats() {
            hits = 0;
            nearMiss = 0;
            farMiss = 0;
            deepestNearMiss = 0;
        }

        bool insert(const int key, const PVSFrame &object);
        PVSFrame object(const int key);

        bool remove(const int key);

        CacheAction recommendSize();

        void adjustSize(bool memoryComfortable, uint64_t completedExtFrames);

        size_t bytesHeld() const { return currentBytes; }
        int recentValue() const { return hits + nearMiss; }

        // the size flushed and pressure evicted caches get restored to, never below the default
        // starting size so the near miss horizon stays wide enough to relearn the working set
        int reSeedSize() const { return std::max(20, userSize); }

        inline void setUserMaxFrames(int m) {
            userSize = m;
            setMaxFrames(m);
        }

        inline void resetSizeTuning() {
            userSize = 0;
            setMaxFrames(defaultCacheSize);
            setMaxHistory(cacheHistoryLookahead);
        }

        size_t dropLRUFrames(size_t maxBytes);
    };

    std::atomic<long> refcount;
    VSMediaType nodeType;

    void *instanceData;
    std::string name;
    VSFilterGetFrame filterGetFrame;
    VSFilterFree freeFunc = nullptr;
    VSFilterMode filterMode;
    bool gpuOutput = false;
    /* The description of a node made by createTiledVideoFilter, createFrameMapVideoFilter or
       createPlaneMapVideoFilter, which is also its instanceData; null for every other node. Set
       by the constructor and never changed, nor is the description, which every thread planning a
       tree reads with no lock (I39). */
    const VSFusableFilter *const fusable = nullptr;

    VSCore *core;
    PVSFunctionFrame functionFrame;
    VSVideoInfo vi = {};
    VSAudioInfo ai = {};

    // for keeping track of when a filter is busy in the exclusive section and with which frame
    // used for fmFrameState and fmParallel (mutex only)
    std::mutex serialMutex;
    int serialFrame;
    VSFrameContext *serialOwner = nullptr;

    std::vector<VSFilterDependency> dependencies;
    /* Guarded by cacheMutex. The consumers aren't counted: each holds its inputs, never the other
       way around, and one may be on its way out on another thread. So their pointers are only
       ever compared, never followed (I38). */
    std::vector<VSFilterDependency> consumers;

    std::atomic<int64_t> processingTime;

    /* The filters whose rows were computed together with this tiled node's while filter timing
       was on. frames is the number of this node's frames each took part in, seen its place in the
       order they first did. */
    struct UnitMember {
        int64_t frames;
        size_t seen;
    };
    std::mutex unitMutex;
    std::unordered_map<VSNode *, UnitMember> unitMembers;

    // peak net bytes allocated during a single filter call, biased towards remembering peaks,
    // -1 means no call has been measured yet
    std::atomic<int64_t> transientAllocEstimate = -1;
    std::atomic<int64_t> gpuTransientAllocEstimate = -1;

    std::mutex cacheMutex;
    bool cacheLinear = false;
    bool cacheOverride = false;
    std::atomic<bool> cacheEnabled = false;
    bool cacheLastOnly = false;
    /* Keeps the cache on while several trees each request this node's frames
       (requestedAgainByTrees). Cleared when the consumers change, and when a tree computing the
       consumers once has asked to run together with the node treeCacheLapse times in a row without
       any of those trees saying so again (lapseCacheForTrees), which cacheForTreesRefusals counts. */
    bool cacheForTrees = false;
    int cacheForTreesRefusals = 0;
    static constexpr int treeCacheLapse = 64;
    /* How many consumer edges take the node's frames whole (see framesTaken), plus one while
       requestedOutside is set. */
    int frameTakers = 0;
    /* How many consumer edges are those of a frame map that never shows two frames next to each
       other (VSFusableFilter::framesApart). */
    int apartConsumers = 0;
    /* Set when a frame is requested from outside the graph (getFrame), as an output's frames are.
       Whoever requested it takes the node's frames whole as well, so while this is set a tiled
       node or map keeps its cache for them and joins no tree.

       Cleared when the consumers change, and when outsideRequestLapse of the node's frames have
       been made, for whatever reads it, since the last request from outside. The latter is what
       ends it after a preview, or after a script looked at a frame once. An output that is
       requested along with the trees reading it only lags them by the frames in flight, which the
       lapse leaves room for.

       Written under cacheMutex; atomic so that making a frame can see that it is clear without
       taking the lock. */
    std::atomic<bool> requestedOutside = false;
    int outsideRequestFrames = 0;
    static constexpr int outsideRequestLapse = 256;
    VSCache cache;

    /* How many maps are read one through another from this node down, itself included, and 0 for a
       node that is no map. Telling the inputs of a map that its frames are taken goes down one
       call per map (passOnFrameTakers), so it leaves out inputs of maxMapDepth or more. The depth
       is the node's own and never changes, so that taking the count back stops where giving it
       stopped, wherever in the chain either starts. What is below only doesn't learn that its
       frames are taken, which can make a tree compute a cheap filter's rows once more. */
    int mapDepth = 0;
    static constexpr int maxMapDepth = 1000;

    bool takesFramesOf(const VSNode *source) const;
    bool showsFramesApart() const;
    bool lapseCacheForTrees();
    void changeFrameTakers(int delta);
    void passOnFrameTakers(int delta);

    void registerCache();
    void unregisterCache();
    PVSFrame getCachedFrameInternal(int n);
    PVSFrame getFrameInternal(int n, int activationReason, VSFrameContext *frameCtx);
    void updateTransientAllocEstimate(int64_t hostSample, int64_t gpuSample);
public:
    /* gpuOutput is a constructor argument rather than a setter because the constructor
       publishes the node: it ends in registerCache, and a fresh node has no consumers so
       cacheEnabled is always true there. Setting the flag afterwards left every GPU node
       visible to the cache sweeps for a moment with the wrong residency, and the write raced
       the sweep's read of it. fusable, the description of a node made by createTiledVideoFilter,
       createFrameMapVideoFilter or createPlaneMapVideoFilter, is passed the same way for the same
       reason. */
    VSNode(const std::string &name, const VSVideoInfo *vi, VSFilterGetFrame getFrame, VSFilterFree free, VSFilterMode filterMode, const VSFilterDependency *dependencies, int numDeps, void *instanceData, bool gpuOutput, const VSFusableFilter *fusable, VSCore *core);
    VSNode(const std::string &name, const VSAudioInfo *ai, VSFilterGetFrame getFrame, VSFilterFree free, VSFilterMode filterMode, const VSFilterDependency *dependencies, int numDeps, void *instanceData, VSCore *core);
    ~VSNode();

    void updateCacheState();
    void addConsumer(VSNode *consumer, int strictSpatial);
    void removeConsumer(VSNode *consumer, int strictSpatial);

    void add_ref() noexcept {
        ++refcount;
    }

    void release() noexcept {
        assert(refcount > 0);
        if (--refcount == 0)
            delete this;
    }

    VSMediaType getNodeType() const {
        return nodeType;
    }

    /* n clamped to the node's frames at both ends, which is the frame a request for n gets, so a
       filter can ask for its neighbours at the clip's edges without checking. */
    int clampFrameNumber(int n) const {
        const int numFrames = (nodeType == mtVideo) ? vi.numFrames : ai.numFrames;
        if (numFrames && n >= numFrames)
            n = numFrames - 1;
        return n < 0 ? 0 : n;
    }

    VSFilterMode getFilterMode() const {
        return filterMode;
    }

    bool isGPUOutput() const {
        return gpuOutput;
    }

    const VSFusableFilter *getFusable() const {
        return fusable;
    }

    /* Whether consumer may make this node's frames part of its own instead of requesting them.
       This node is a tiled node, frame map or plane map, and consumer a tiled node or a map in a
       tiled node's tree. True when nothing caches this node's frames and consumer is its only
       consumer, one that never requests a frame twice. Consumers and cache modes change as the
       graph grows, so this is asked anew for every frame.

       counts says that the asking tree computes consumer once, not again beside other trees. A
       cache that only requestedAgainByTrees keeps on lapses after treeCacheLapse such asks in a
       row. */
    bool fusableInto(const VSNode *consumer, bool counts);

    /* How many consumer edges the node has, an edge being one consumer's dependency on it, when a
       tree may share the node between its consumers, and 0 when not. A tree may when the node is
       a tiled node, frame map or plane map that several consumer edges read, each requesting with
       rpStrictSpatial or rpNoFrameReuse, whose cache no SetVideoCache override keeps on and whose
       frames nothing requests from outside the graph (requestedOutside). A tree holding every one
       of those edges at the same frame computes each of the node's rows once for all of them (see
       vstiled.cpp). Asked anew for every frame, like fusableInto.

       costly says that the tree would compute rows of the node and that the node isn't cheap. Then
       the count is also 0 while other trees request its frames (requestedAgainByTrees), as this
       tree would compute them a second time. counts is as for fusableInto. */
    size_t sharedConsumerEdges(bool costly, bool counts);

    /* Whether two frames next to each other are never both requested from this node: its one
       consumer is a frame map that never shows two such frames, and nothing requests its frames
       from outside the graph. */
    bool framesReadApart();

    /* Whether a and b are the node's only consumers, with one edge each, and nothing else keeps a
       tree holding both from computing its frames: no SetVideoCache override keeping its cache
       on, no request from outside the graph, no other trees requesting its frames
       (requestedAgainByTrees), and the node isn't linear. The tree asking computes a and b once,
       and counts is as for fusableInto. */
    bool readOnlyBy(const VSNode *a, const VSNode *b, bool counts);

    /* Why neither fusableInto nor sharedConsumerEdges accepts the node, as getTiledPlan reports
       it. The first of these that applies:
         "not_tiled"        the node is no tiled node, frame map or plane map
         "linear"           the node is linear (setLinear)
         "cache_override"   a SetVideoCache override keeps its cache on
         "other_readers"    requestedAgainByTrees keeps its cache on, or its frames are requested
                            from outside the graph
         "request_pattern"  none of the above, which leaves a consumer requesting its frames in
                            another pattern than rpStrictSpatial or rpNoFrameReuse */
    const char *fusionRefusal();

    /* Called by a tiled node's tree that computes a consumer of this node again, as every other
       tree reading that consumer does (see addInput in vstiled.cpp). Each of those trees requests
       this node's frames, so they are requested once per tree whatever the consumers' request
       patterns say. The cache therefore stays on, for every frame, until the consumers change or
       it lapses (lapseCacheForTrees). A SetVideoCache override still decides. */
    void requestedAgainByTrees();

    /* Whether something requests the node's frames whole whatever tiled trees do:
       - a consumer that is no tiled filter or map,
       - a tiled filter that says so for this input (VSFusableFilter::takesFrames),
       - a map whose own frames are taken in one of these ways, or
       - a request from outside the graph, as for an output's frames (requestedOutside).
       The frame is then made anyway, so computing the node again in a tree repeats what that
       frame holds. */
    bool framesTaken();

    /* The time spent in the node's filter. A tiled node's covers the filters whose rows were
       computed together with its own as well (getUnitMembers), and resetting it resets that list
       too. */
    int64_t getProcessingTime(bool reset);

    /* Records the filters whose rows were computed together with a frame of this tiled node, each
       once per frame, while filter timing is on. They share its bands, rings and caches, so their
       time is part of its own. */
    void addUnitMembers(const std::vector<VSNode *> &members);

    /* What addUnitMembers recorded: the filters in the order they first took part, each with the
       number of this node's frames it took part in. Every one is among this node's inputs or
       theirs, however far down, so it lives as long as this node. */
    std::vector<std::pair<VSNode *, int64_t>> getUnitMembers();

    const VSFilterDependency *getDependency(int index) const {
        if (index < 0 || index >= static_cast<int>(dependencies.size()))
            return nullptr;
        return &dependencies.at(index);
    }

    size_t getNumDependencies() const {
        return dependencies.size();
    }

    void getFrame(const PVSFrameContext &ct);

    const VSVideoInfo &getVideoInfo() const;
    const VSAudioInfo &getAudioInfo() const;


    const std::string &getName() const {
        return name;
    }

    const char *getCreationFunctionName(int level) const;
    const char *getNodeCreationPluginID(int level) const;
    const char *getNodeCreationPluginNS(int level) const;
    const VSMap *getCreationFunctionArguments(int level) const;

    int setLinear();
    void setCacheMode(int mode);
    void setCacheOptions(int fixedSize, int maxSize, int maxHistorySize);
    void cacheFrame(const VSFrame *frame, int n);
    void clearCache(bool resetSize);

    void notifyCache(bool memoryComfortable, uint64_t completedExtFrames);

    struct CachePressureInfo {
        size_t bytes;
        int value;
        bool fixedSize;
    };

    CachePressureInfo getCachePressureInfo();
    size_t evictCacheBytes(size_t maxBytes);

    // used by the thread pool to predict whether starting another filter call fits in memory
    int64_t expectedTransientAllocation() const;
    int64_t expectedGPUTransientAllocation() const;
};

class VSThreadPool {
private:
    VSCore *core;
    std::mutex taskLock;
    std::mutex callbackLock;
    std::map<std::thread::id, std::thread *> allThreads;
    std::list<PVSFrameContext> tasks;
    std::unordered_map<NodeOutputKey, PVSFrameContext> allContexts;
    std::condition_variable newWork;
    std::condition_variable allIdle;
    size_t activeThreads;
    size_t idleThreads;
    size_t reqCounter;
    size_t maxThreads;

    // when usage first went over the limit, used to pace the last resort pipeline flush
    int64_t overLimitSince;

    std::atomic<int64_t> lastCacheSweep;
    std::atomic<uint64_t> completedExternalFrames;
    std::atomic<int64_t> inflightAllocation;
    std::atomic<int64_t> gpuInflightAllocation{ 0 };
    std::atomic<size_t> processingThreads;
    std::atomic<bool> cacheSweepActive;
    bool stopThreads;
    bool flushCaches;
    std::list<PVSFrameContext> altTasks;
    size_t getNumAvailableThreads();
    void queueTask(const PVSFrameContext &ctx);
    void wakeThread();
    void startInternalRequest(const PVSFrameContext &notify, NodeOutputKey key);
    void spawnThread();
    static void runTasksWrapper(VSThreadPool *owner, bool &stop);
    void runTasks(bool &stop);
    static bool taskCmp(const PVSFrameContext &a, const PVSFrameContext &b);
public:
    VSThreadPool(VSCore *core);
    ~VSThreadPool();
    /* Delivers f, or the context's error, to whoever outside the graph requested it, then lets go
       of f. Drops the lock for both and holds it again on return. */
    void returnFrame(VSFrameContext *rCtx, PVSFrame f, VSTrackedLock &lock);
    size_t threadCount();
    size_t setThreadCount(size_t threads);
    void startExternal(const PVSFrameContext &context);
    void waitForDone();
    uint64_t getCompletedExternalFrames() const {
        return completedExternalFrames.load(std::memory_order_relaxed);
    }
};

struct VSPluginFunction {
private:
    VSPublicFunction func;
    void *functionData;
    VSPlugin *plugin;
    std::string name;
    std::string argString;
    std::string returnType;
    std::vector<FilterArgument> inArgs;
    std::vector<FilterArgument> retArgs;
    static void parseArgString(const std::string &argString, std::vector<FilterArgument> &argsOut);
    static std::string checkValues(const std::vector<FilterArgument> &fargs, const VSMap &m, const char *kind);
public:
    VSPluginFunction(const std::string &name, const std::string &argString, const std::string &returnType, VSPublicFunction func, void *functionData, VSPlugin *plugin);
    VSMap *invoke(const VSMap &args);
    const std::string &getName() const;
    const std::string &getArguments() const;
    const std::string &getReturnType() const;
};


struct VSPlugin {
    friend struct VSPluginFunction;
private:
    int apiMajor = 0;
    int apiMinor = 0;
    int pluginVersion = 0;
    bool hasConfig = false;
    bool readOnly = false;
    bool readOnlySet = false;
    std::string filename;
    std::string fullname;
    std::string fnamespace;
    std::string id;
#ifdef VS_TARGET_OS_WINDOWS
    HMODULE libHandle;
#else
    void *libHandle;
#endif
    std::map<std::string, VSPluginFunction> funcs;
    std::mutex functionLock;
    VSCore *core;
public:
    explicit VSPlugin(VSCore *core);
    VSPlugin(const std::filesystem::path &relFilename, const std::string &forcedNamespace, const std::string &forcedId, bool altSearchPath, bool loadCPUOptimized, std::string separator, VSCore *core);
    ~VSPlugin();
    void lock() { readOnly = true; }
    bool configPlugin(const std::string &identifier, const std::string &pluginsNamespace, const std::string &fullname, int pluginVersion, int apiVersion, int flags);
    bool registerFunction(const std::string &name, const std::string &args, const std::string &returnType, VSPublicFunction argsFunc, void *functionData);
    VSMap *invoke(const std::string &funcName, const VSMap &args);
    VSPluginFunction *getNextFunction(VSPluginFunction *func);
    VSPluginFunction *getFunctionByName(const std::string name);
    const std::string &getName() const { return fullname; }
    const std::string &getID() const { return id; }
    const std::string &getNamespace() const { return fnamespace; }
    const std::string &getFilename() const { return filename; }
    int getPluginVersion() const { return pluginVersion; }
};

struct VSLogHandle {
    VSLogHandler handler;
    VSLogHandlerFree freeFunc;
    void *userData;
    /* Never reused, unlike the address. */
    uint64_t id;
    ~VSLogHandle() {
        if (freeFunc)
            freeFunc(userData);
    }
};

struct VSCore {
    friend struct VSNode;
private:
    // counts filter instances plus one reference released by freeCore;
    // the core is freed once it reaches 0
    std::atomic<long> numFilterInstances;
    int creationFlags;
    bool coreFreed = false;
    std::atomic<bool> enableFilterTiming{false};
    std::atomic<int64_t> freedNodeProcessingTime;

    std::map<std::string, VSPlugin *> plugins;
    std::recursive_mutex pluginLock;
    std::set<VSNode *> caches;
    std::mutex cacheLock;

    /* Guards creation only; the device itself is internally synchronized. The device is
       refcounted like MemoryUse: this is the core's reference, dropped in the destructor after
       the transfer machinery is torn down, and GPU resident planes hold their own so frames
       may outlive the core the same way CPU frames do. No GPU *work* survives the core — only
       memory waiting to be returned. */
    std::mutex vulkanDeviceLock;
    /* Atomic because the lock guards creation only: the pressure and accounting paths --
       notifyCaches on a pool thread, gpuMemoryPanic, refreshVulkanExecBudget from
       setMaxVRAMUse -- read the handle without taking it, so a plain pointer would let a
       reader see the device published by a first-use creation on another thread without
       seeing the stores that built it. */
    std::atomic<VSVulkanDevice *> vulkanDev{ nullptr };
    std::unique_ptr<VSVulkanTransfer> vulkanTrans;
    std::string vulkanDeviceError;
    bool vulkanDeviceTried = false;

    bool createVulkanDeviceLocked(int deviceIndex, std::string &deviceLine, std::vector<std::string> &warnings);

    // Shader cache
    std::mutex shaderCacheLock;
    std::map<std::string, std::shared_ptr<const std::vector<uint32_t>>> shaderCache;

    std::atomic<int> cpuLevel;

    static std::filesystem::path getLibraryPath();

    virtual ~VSCore();


    /* Queue bounds: while delivering, and while no handler exists (possibly forever). */
    static constexpr size_t maxStoredLogBytes = 64 * 1024;
    static constexpr size_t maxQueuedLogBytes = 16 * 1024 * 1024;

    /* Guards the rest; never held while a handler or free function runs. See logMessage. */
    std::mutex logMutex;
    std::condition_variable logIdle;
    std::vector<VSLogHandle *> messageHandlers;
    std::deque<std::pair<VSMessageType, std::string>> logQueue;
    size_t logQueuedBytes = 0;
    uint64_t logDropped = 0;
    uint64_t logHandleIds = 0;
    std::thread::id logDeliverer;
    VSLogHandle *logInFlight = nullptr;

    VSLogHandle *findLogHandle(uint64_t id) const noexcept;
    void dispatchLogLocked(VSMessageType type, const char *message, VSTrackedLock &lock);
    void deliverLogLocked(VSTrackedLock &lock);
    void deliverLogIfIdleLocked(VSTrackedLock &lock);
    void removeAllLogHandlers();

    static const std::filesystem::path libraryExtension;
public:
    VSThreadPool *threadPool;
    vs::MemoryUse *memory;

    bool disableLibraryUnloading;

    // Used only for graph inspection
    bool enableGraphInspection;
    static thread_local PVSFunctionFrame functionFrame;
    //

    // Used only for frame ref debugging
    bool enableFrameRefDebug;
    std::mutex frameRefMutex;
    std::set<VSFrame *> frameRefs;
    static thread_local VSNode *currentProcessingNode;
    std::string getFrameRefInfo();
    //

    void notifyCaches(bool hostNeedsMemory, bool gpuNeedsMemory);
    static bool queryVideoFormat(VSVideoFormat &f, VSColorFamily colorFamily, VSSampleType sampleType, int bitsPerSample, int subSamplingW, int subSamplingH) noexcept;
    bool getVideoFormatByID(VSVideoFormat &f, uint32_t id) noexcept;
    uint32_t queryVideoFormatID(VSColorFamily colorFamily, VSSampleType sampleType, int bitsPerSample, int subSamplingW, int subSamplingH) const noexcept;
    static bool queryAudioFormat(VSAudioFormat &f, VSSampleType sampleType, int bitsPerSample, uint64_t channelLayout) noexcept;
    static bool isValidVideoFormat(int colorFamily, int sampleType, int bitsPerSample, int subSamplingW, int subSamplingH) noexcept;
    static bool isValidVideoFormat(const VSVideoFormat &format) noexcept;
    static bool isValidAudioFormat(int sampleType, int bitsPerSample, uint64_t channelLayout) noexcept;
    static bool isValidAudioFormat(const VSAudioFormat &format) noexcept;
    static bool isValidVideoInfo(const VSVideoInfo &vi) noexcept;
    static bool isValidAudioInfo(const VSAudioInfo &ai) noexcept;

    VSLogHandle *addLogHandler(VSLogHandler handler, VSLogHandlerFree free, void *userData);
    bool removeLogHandler(VSLogHandle *rec);
    void logMessage(VSMessageType type, const char *msg);
    void logMessage(VSMessageType type, const std::string &msg);
    [[noreturn]] void logFatal(const char *msg);
    [[noreturn]] void logFatal(const std::string &msg);

    /* No limit under one allocator block can ever be satisfied: the first GPU frame commits a
       128 MB block, the pool is over its limit from that moment on, and the session spends the
       rest of its life single threaded with every GPU cache evicted on each pressure sweep and
       the rest flushed on the timer. The budget is a one-time sample, so a card another process
       is holding at script load lands there exactly as an override of zero does -- which is why
       every path floors rather than only the unified one, setMaxVRAMUse included. */
    static constexpr size_t minGPULimit = static_cast<size_t>(256) << 20;

    VSVulkanDevice *vulkanDevice(std::string &errorMessage);
    /* The device if it is up, without bringing it up: nothing GPU resident exists before it is. */
    VSVulkanDevice *vulkanDeviceIfUp() const { return vulkanDev.load(std::memory_order_acquire); }
    bool setVulkanDevice(int deviceIndex, std::string &errorMessage);
    VSVulkanTransfer *vulkanTransfer(std::string &errorMessage);
    VSNode *wrapGPUBoundary(VSNode *node, bool toGPU, std::string &errorMessage);
    std::shared_ptr<const std::vector<uint32_t>> compileShaderCached(int language, const char *source, std::string &errorMessage);

    /////////////////////////////////////


    bool loadPluginManifest(const std::filesystem::path &path);
    void loadPlugin(const std::filesystem::path &filename, bool loadCPUOptimized = false, const std::string &forcedNamespace = std::string(), const std::string &forcedId = std::string(), bool altSearchPath = false);
    bool loadAllPluginsInPath(const std::filesystem::path &path, bool pluginRoot = false);

    void createVideoFilter(VSMap *out, const std::string &name, const VSVideoInfo *vi, VSFilterGetFrame getFrame, VSFilterFree free, VSFilterMode filterMode, const VSFilterDependency *dependencies, int numDeps, void *instanceData, bool gpuOutput);
    VSNode *createVideoFilter(const std::string &name, const VSVideoInfo *vi, VSFilterGetFrame getFrame, VSFilterFree free, VSFilterMode filterMode, const VSFilterDependency *dependencies, int numDeps, void *instanceData, bool gpuOutput);
    void createAudioFilter(VSMap *out, const std::string &name, const VSAudioInfo *ai, VSFilterGetFrame getFrame, VSFilterFree free, VSFilterMode filterMode, const VSFilterDependency *dependencies, int numDeps, void *instanceData);
    VSNode *createAudioFilter(const std::string &name, const VSAudioInfo *ai, VSFilterGetFrame getFrame, VSFilterFree free, VSFilterMode filterMode, const VSFilterDependency *dependencies, int numDeps, void *instanceData);

    /* Virtual so that libvapoursynthfilters.dll can call them through the vtable; the core
       exports nothing to it, so a non-virtual member would not link there. */
    virtual int getCpuLevel() const;
    virtual int setCpuLevel(int cpu);

    VSPlugin *getPluginByID(const std::string &identifier);
    VSPlugin *getPluginByNamespace(const std::string &ns);
    VSPlugin *getNextPlugin(VSPlugin *plugin);

    void getCoreInfo(VSCoreInfo &info) const;
    void getCoreInfo2(VSCoreInfo2 &info) const;

    static bool getAudioFormatName(const VSAudioFormat &format, char *buffer) noexcept;
    static bool getVideoFormatName(const VSVideoFormat &format, char *buffer) noexcept;

    void filterInstanceCreated() noexcept;
    void filterInstanceDestroyed() noexcept;
    void destroyFilterInstance(VSNode *node);
    void clearCaches(bool resetSize);
    void releaseGPUMemory();
    void gpuMemoryPanic();
    void refreshVulkanExecBudget();
    bool getNodeTiming() noexcept;
    void setNodeTiming(bool enable) noexcept;
    int64_t getFreedNodeProcessingTime(bool reset) noexcept;

    explicit VSCore(int flags);
    void freeCore();
};

#endif // VSCORE_H
