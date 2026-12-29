/* Random graphs of the filters that run together, made the way a plugin makes them: straight through
   createTiledVideoFilter, createFrameMapVideoFilter and createPlaneMapVideoFilter (API 4.4), with
   windows, plane and frame mappings and per frame state that no filter in the tree uses.

     tiled_fuzz [seconds] [seed] [threads]   defaults 30, time based, 4

   Every graph is made twice. In the second copy the frames of every filter are cached, which keeps
   the filters from running together, so each makes whole frames. Both copies must give the same
   frames. What a filter writes is a hash of every byte of the rows it may read, so a row that is
   missing, already overwritten or one too far changes the output. Meanwhile the callbacks check
   what VapourSynth4.h promises them:

     process     rows inside the plane, none written twice, never for a plane that is passed through,
                 one call of a frame at a time, buffers that are NULL exactly when the window names no
                 plane, and output rows aligned to 32 bytes
     beginFrame  a frame that exists, with the output's size
     frame state handed to the filter it belongs to and given back to endFrame exactly once, also when
                 the frame fails
     free        called for every filter that was made and for none that was refused

   Some filters fail on one of their frames, and then both copies must fail. Which error is reported
   when several do is up to the threads. Some descriptions are invalid and must be refused. One graph
   in eight has dozens of filters, and planning how to run one must never take a second.

   Random windows alone hardly ever ask for two parts of a clip at rows far apart, which is what the
   rings between the filters are hardest to size for. So a good part of the filters come in groups
   that do what scripts do: filter the halves of a clip differently, paste a filtered part back, move
   a clip or crop off all of a filter. Another group zooms a few times by a rate with so many digits
   that the rates multiplied don't fit in 64 bits.

   Runs without a GPU, and with the smallest bands of rows there are, which makes the rings as small
   as they get. Setting VS_TILED_BAND_BUDGET in the environment changes that: 131072 is what the
   core uses on its own.

   Passes when nothing above is broken and the core is freed without anything left in it. A failure
   prints the seed of its graph, and tiled_fuzz 1 <that seed> starts with that graph. */
#ifndef VS_USE_LATEST_API
#define VS_USE_LATEST_API
#endif
#ifndef VS_GRAPH_API
#define VS_GRAPH_API /* getTiledPlan */
#endif
#include "VapourSynth4.h"
#include "VSHelper4.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <random>
#include <string>
#include <utility>
#include <vector>

namespace {

const VSAPI *vsapi;
VSCore *core;

std::atomic<uint64_t> graphSeed{ 0 };
std::atomic<int> failures{ 0 };
std::atomic<int> liveStates{ 0 };
std::atomic<int> liveFilters{ 0 };
std::atomic<bool> refusalExpected{ false }; /* the core logs why it refused a description */

void fail(const std::string &what) {
    if (failures++ < 20)
        printf("  FAIL (seed %llu): %s\n", static_cast<unsigned long long>(graphSeed.load()), what.c_str());
}

void VS_CC logHandler(int msgType, const char *msg, void *) {
    if (msgType >= mtWarning && !refusalExpected)
        fail(std::string("the core logged: ") + msg);
}

uint64_t mix(uint64_t h, uint64_t v) {
    h ^= v + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2);
    h *= 0xff51afd7ed558ccdull;
    return h ^ (h >> 33);
}

uint64_t hashRow(const uint8_t *row, size_t bytes, uint64_t h) {
    for (size_t i = 0; i < bytes; i += 8) {
        uint64_t v = 0;
        memcpy(&v, row + i, std::min<size_t>(8, bytes - i));
        h = mix(h, v);
    }
    return h;
}

void fillRow(uint8_t *row, size_t bytes, uint64_t h) {
    for (size_t i = 0; i < bytes; i += 8) {
        h = mix(h, i);
        memcpy(row + i, &h, std::min<size_t>(8, bytes - i));
    }
}

/* a / b rounded down and up, for b > 0 */
int64_t floorDiv(int64_t a, int64_t b) {
    return a >= 0 ? a / b : -((-a + b - 1) / b);
}

int64_t ceilDiv(int64_t a, int64_t b) {
    return -floorDiv(-a, b);
}

struct PlaneSize {
    int width;
    int height;
    size_t rowBytes;
};

PlaneSize planeSize(const VSVideoInfo &vi, int plane) {
    const int width = vi.width >> (plane ? vi.format.subSamplingW : 0);
    const int height = vi.height >> (plane ? vi.format.subSamplingH : 0);
    return { width, height, static_cast<size_t>(width) * vi.format.bytesPerSample };
}

/* Whether plane a of one clip can stand in for plane b of another. */
bool samePlane(const VSVideoInfo &vi1, int a, const VSVideoInfo &vi2, int b) {
    const PlaneSize s1 = planeSize(vi1, a), s2 = planeSize(vi2, b);
    return s1.width == s2.width && s1.height == s2.height && vi1.format.sampleType == vi2.format.sampleType && vi1.format.bytesPerSample == vi2.format.bytesPerSample;
}

/* The instance data of every filter made here. */
struct Filter {
    uint64_t id = 0;
    VSVideoInfo vi = {};
    std::vector<VSNode *> nodes;
    std::vector<VSVideoInfo> inputs;
    std::vector<VSTileInput> tiles;           /* of a tiled filter */
    std::vector<std::pair<int, int>> frames;  /* of a frame map, per output frame the input and its frame */
    int passthroughPlanes = 0;
    bool hasState = false;
    int failingFrame = -1;

    Filter() {
        liveFilters++;
    }

    ~Filter() {
        for (VSNode *node : nodes)
            vsapi->freeNode(node);
        liveFilters--;
    }

    Filter(const Filter &) = delete;
    Filter &operator=(const Filter &) = delete;

    void addInput(VSNode *node) {
        nodes.push_back(vsapi->addNodeRef(node));
        inputs.push_back(*vsapi->getVideoInfo(node));
    }
};

void VS_CC filterFree(void *instanceData, VSCore *, const VSAPI *) {
    delete static_cast<Filter *>(instanceData);
}

struct FrameState {
    const Filter *owner;
    std::vector<char> written[3]; /* per row */
    std::atomic<int> callsInside{ 0 };
};

int VS_CC beginFrame(int n, const VSVideoInfo *const *inputInfo, VSVideoInfo *outputInfo, const VSMap *const *inputProps, VSMap *outputProps,
    void **frameState, void *instanceData, char *errorMessage, int errorMessageSize, VSCore *, const VSAPI *) {
    const Filter *d = static_cast<const Filter *>(instanceData);
    if (n < 0 || n >= d->vi.numFrames)
        fail("beginFrame was called for a frame that doesn't exist");
    if (outputInfo->width != d->vi.width || outputInfo->height != d->vi.height || !inputInfo[0] || !inputProps[0])
        fail("beginFrame got the wrong video info");
    if (n == d->failingFrame) {
        snprintf(errorMessage, errorMessageSize, "frame %d fails on purpose", n);
        return 0;
    }
    int error;
    const uint64_t trail = static_cast<uint64_t>(vsapi->mapGetInt(inputProps[0], "Trail", 0, &error));
    vsapi->mapSetInt(outputProps, "Trail", static_cast<int64_t>(mix(mix(trail, d->id), n) >> 1), maReplace);
    if (d->hasState) {
        FrameState *state = new FrameState;
        state->owner = d;
        for (int p = 0; p < d->vi.format.numPlanes; p++)
            state->written[p].assign(planeSize(d->vi, p).height, 0);
        *frameState = state;
        liveStates++;
    }
    return 1;
}

void VS_CC endFrame(void *frameState, void *instanceData) {
    const Filter *d = static_cast<const Filter *>(instanceData);
    FrameState *state = static_cast<FrameState *>(frameState);
    if (!d->hasState)
        return;
    if (!state) {
        fail("endFrame was called without the frame state");
        return;
    }
    if (state->owner != d)
        fail("endFrame got the frame state of another filter");
    delete state;
    liveStates--;
}

/* Every row written is a hash of the filter, the plane, the row number and all the rows of the inputs
   that the windows let it read. */
void VS_CC process(const VSTileRegion *region, const VSTileBuffer *src, const VSTileBuffer *dst, void *frameState, void *instanceData) {
    const Filter *d = static_cast<const Filter *>(instanceData);
    const int plane = region->plane;
    if (plane < 0 || plane >= d->vi.format.numPlanes) {
        fail("process was called for a plane that doesn't exist");
        return;
    }
    const PlaneSize size = planeSize(d->vi, plane);
    if (region->width != size.width || region->height != size.height || region->rowStart < 0 || region->rowStart >= region->rowEnd || region->rowEnd > size.height) {
        fail("process got rows outside the plane");
        return;
    }
    if ((d->passthroughPlanes >> plane) & 1)
        fail("process was called for a plane that is passed through");
    if (reinterpret_cast<uintptr_t>(dst->ptr) % 32 || dst->stride % 32)
        fail("process got rows to write that aren't aligned");
    FrameState *state = static_cast<FrameState *>(frameState);
    if (d->hasState && (!state || state->owner != d)) {
        fail("process got the wrong frame state");
        return;
    }
    if (state && state->callsInside++)
        fail("two process calls of the same frame ran at once");

    for (int row = region->rowStart; row < region->rowEnd; row++) {
        if (state && state->written[plane][row]++)
            fail("process was called twice for the same row");
        uint64_t h = mix(mix(d->id, plane), row);
        for (size_t i = 0; i < d->tiles.size(); i++) {
            const VSTileWindow &window = d->tiles[i].windows[plane];
            if ((window.plane < 0) != !src[i].ptr) {
                fail("process got a buffer for a window that names no plane, or none for one that does");
                continue;
            }
            if (window.plane < 0)
                continue;
            const PlaneSize input = planeSize(d->inputs[i], window.plane ? window.plane - 1 : plane);
            const int64_t rateNum = window.rateNum ? window.rateNum : 1;
            const int64_t rateDen = window.rateDen ? window.rateDen : 1;
            const int64_t first = std::max<int64_t>(floorDiv(row * rateNum, rateDen) + window.offset - window.haloTop, 0);
            const int64_t end = std::min<int64_t>(ceilDiv((row + 1) * rateNum, rateDen) + window.offset + window.haloBottom, input.height);
            for (int64_t r = first; r < end; r++)
                h = hashRow(vsh::tileRow(&src[i], static_cast<int>(r)), input.rowBytes, h);
        }
        fillRow(vsh::tileRow(dst, row), size.rowBytes, h);
    }

    if (state)
        state->callsInside--;
}

int VS_CC mapFrame(int n, int *input, void *instanceData) {
    const Filter *d = static_cast<const Filter *>(instanceData);
    if (n < 0 || n >= static_cast<int>(d->frames.size())) {
        fail("mapFrame was asked about a frame that doesn't exist");
        return 0;
    }
    *input = d->frames[n].first;
    return d->frames[n].second;
}

const VSFrame *VS_CC sourceGetFrame(int n, int activationReason, void *instanceData, void **, VSFrameContext *, VSCore *, const VSAPI *) {
    if (activationReason != arInitial)
        return nullptr;
    const Filter *d = static_cast<const Filter *>(instanceData);
    VSFrame *frame = vsapi->newVideoFrame(&d->vi.format, d->vi.width, d->vi.height, nullptr, core);
    for (int p = 0; p < d->vi.format.numPlanes; p++) {
        const PlaneSize size = planeSize(d->vi, p);
        uint8_t *ptr = vsapi->getWritePtr(frame, p);
        for (int row = 0; row < size.height; row++)
            fillRow(ptr + row * vsapi->getStride(frame, p), size.rowBytes, mix(mix(mix(d->id, n), p), row));
    }
    vsapi->mapSetInt(vsapi->getFramePropertiesRW(frame), "Trail", static_cast<int64_t>(mix(d->id, n) >> 1), maReplace);
    return frame;
}

/* An ordinary filter that hands its input's frames on, which none of the others can run together with. */
const VSFrame *VS_CC ordinaryGetFrame(int n, int activationReason, void *instanceData, void **, VSFrameContext *frameCtx, VSCore *, const VSAPI *) {
    const Filter *d = static_cast<const Filter *>(instanceData);
    if (activationReason == arInitial)
        vsapi->requestFrameFilter(n, d->nodes[0], frameCtx);
    else if (activationReason == arAllFramesReady)
        return vsapi->getFrameFilter(n, d->nodes[0], frameCtx);
    return nullptr;
}

/* Makes a filter from its description in one of the two ways the API has. Only the first says why
   when it refuses, the second leaves that to the log. */
template<typename ThroughMap, typename Direct, typename Desc>
VSNode *create(bool useMap, ThroughMap throughMap, Direct direct, const char *name, const Desc &desc, std::string &error) {
    if (!useMap)
        return direct(name, &desc, core);
    VSMap *map = vsapi->createMap();
    throughMap(map, name, &desc, core);
    VSNode *node = nullptr;
    if (const char *message = vsapi->mapGetError(map))
        error = message;
    else
        node = vsapi->mapGetNode(map, "clip", 0, nullptr);
    vsapi->freeMap(map);
    return node;
}

/* A graph that only depends on its seed: the last node reads some of the others, and those the ones
   before them. No two draws or new filters are arguments of the same call, as compilers evaluate
   those in any order. */
class Graph {
    std::mt19937_64 random;
    const uint64_t seed;
    const bool wholeFrames;
    bool large = false;
    std::vector<VSNode *> nodes;

    int draw(int first, int last) {
        return first + static_cast<int>(random() % static_cast<uint64_t>(last - first + 1));
    }

    bool oneIn(int n) {
        return draw(1, n) == 1;
    }

    template<typename T, size_t N>
    T drawOne(const T (&values)[N]) {
        return values[draw(0, static_cast<int>(N) - 1)];
    }

    /* Mostly the newest, which makes chains, and now and then an older one, which makes branches. */
    VSNode *drawNode() {
        return draw(1, 10) <= 6 ? nodes.back() : nodes[draw(0, static_cast<int>(nodes.size()) - 1)];
    }

    VSVideoFormat drawFormat() {
        static const int families[] = { cfGray, cfYUV, cfYUV, cfRGB };
        static const int depths[] = { 8, 8, 10, 16, 32 };
        const int family = drawOne(families);
        const int bits = drawOne(depths);
        const int subSampling = family == cfYUV ? draw(0, 2) : 0;
        VSVideoFormat format;
        vsapi->queryVideoFormat(&format, family, bits == 32 ? stFloat : stInteger, bits, subSampling ? 1 : 0, subSampling == 2 ? 1 : 0, core);
        return format;
    }

    std::unique_ptr<Filter> newFilter(const VSVideoInfo &vi) {
        std::unique_ptr<Filter> d(new Filter);
        d->id = mix(seed, nodes.size() + 1);
        d->vi = vi;
        return d;
    }

    void add(VSNode *node) {
        if (wholeFrames)
            vsapi->setCacheMode(node, cmForceEnable);
        nodes.push_back(node);
    }

    /* Takes what create returned for d, which the node owns from then on. */
    void addCreated(VSNode *node, std::unique_ptr<Filter> &d, bool valid, bool useMap, const std::string &error) {
        if (node) {
            d.release();
            if (!valid)
                fail("an invalid description was accepted");
            add(node);
        } else if (valid) {
            fail("a valid description was refused: " + error);
        } else if (useMap && error.empty()) {
            fail("a description was refused without saying why");
        }
    }

    void addSource() {
        VSVideoInfo vi = {};
        vi.format = drawFormat();
        vi.fpsNum = 24;
        vi.fpsDen = 1;
        vi.width = large ? 64 : oneIn(4) ? 2048 : 8 * draw(2, 40);
        vi.height = large ? 64 : 4 * draw(2, 70);
        vi.numFrames = large ? 2 : draw(1, 6);
        std::unique_ptr<Filter> d = newFilter(vi);
        Filter *data = d.release();
        add(vsapi->createVideoFilter2("Source", &data->vi, sourceGetFrame, filterFree, fmParallel, nullptr, 0, data, core));
    }

    /* A window onto one of an input's planes, or onto none of them. */
    VSTileWindow drawWindow(const VSVideoInfo &input, int plane) {
        VSTileWindow window = {};
        const int numPlanes = input.format.numPlanes;
        if (plane >= numPlanes || oneIn(5))
            window.plane = oneIn(6) ? -1 : draw(1, numPlanes);
        const int height = window.plane < 0 ? 1 : planeSize(input, window.plane ? window.plane - 1 : plane).height;
        const int rate = draw(0, 6);
        if (rate == 0) {
            window.rateNum = 1;
            window.rateDen = 1;
        } else if (rate == 1) {
            window.rateNum = 2;
            window.rateDen = 1;
        } else if (rate == 2) {
            window.rateNum = 1;
            window.rateDen = 2;
        } else if (rate == 3) {
            window.rateNum = draw(1, 7);
            window.rateDen = draw(1, 7);
        }
        if (!oneIn(3)) {
            static const int halos[] = { 0, 1, 1, 2, 3, 12 };
            window.haloTop = drawOne(halos);
            window.haloBottom = oneIn(4) ? draw(0, 5) : window.haloTop;
        }
        if (oneIn(3))
            window.offset = draw(-height, height);
        /* far more rows than there are, and none of them */
        if (oneIn(40))
            window.haloTop = 1000000;
        if (oneIn(60))
            window.offset = oneIn(2) ? 2000000000 : -2000000000;
        return window;
    }

    /* Breaks a description in one of the ways that must be refused. */
    void spoil(VSTiledFilterDesc &desc, Filter &d) {
        const int plane = draw(0, d.vi.format.numPlanes - 1);
        VSTileWindow &window = d.tiles[draw(0, static_cast<int>(d.tiles.size()) - 1)].windows[plane];
        const int way = draw(0, 6);
        const bool windowIsUsed = !((d.passthroughPlanes >> plane) & 1);
        if (way == 0 && windowIsUsed) {
            window.plane = -2;
        } else if (way == 1 && windowIsUsed) {
            window.rateNum = 0;
            window.rateDen = 3;
        } else if (way == 2 && windowIsUsed) {
            window.haloTop = -1;
        } else if (way == 3 && windowIsUsed) {
            window.plane = 4;
        } else if (way == 4) {
            /* a flag nothing has, or the one the core keeps to filters with two inputs */
            desc.flags = desc.numInputs == 2 || oneIn(2) ? 64 : 1 << 29;
        } else if (way == 5) {
            desc.passthroughPlanes |= 1 << 3;
        } else {
            desc.numInputs = 0;
        }
    }

    void addTiled() {
        static const int counts[] = { 1, 1, 1, 2, 2, 3 };
        const int numInputs = drawOne(counts);
        std::vector<VSNode *> inputs;
        for (int i = 0; i < numInputs; i++)
            inputs.push_back(drawNode());
        VSVideoInfo vi = *vsapi->getVideoInfo(inputs[0]);
        if (oneIn(3))
            vi.height = 4 * draw(1, 80);
        if (oneIn(6))
            vi.numFrames = draw(1, 7);
        const VSVideoFormat format = drawFormat();
        if (oneIn(5) && vi.width % (1 << format.subSamplingW) == 0 && vi.height % (1 << format.subSamplingH) == 0)
            vi.format = format;

        std::unique_ptr<Filter> d = newFilter(vi);
        for (VSNode *node : inputs)
            d->addInput(node);
        for (int i = 0; i < numInputs; i++) {
            VSTileInput tile = {};
            tile.node = d->nodes[i];
            for (int p = 0; p < vi.format.numPlanes; p++)
                tile.windows[p] = drawWindow(d->inputs[i], p);
            d->tiles.push_back(tile);
        }

        VSTiledFilterDesc desc = {};
        desc.vi = &d->vi;
        desc.inputs = d->tiles.data();
        desc.numInputs = numInputs;
        desc.process = process;
        desc.free = filterFree;
        desc.instanceData = d.get();
        if (oneIn(15))
            desc.flags = tfWholeFrames;
        for (int p = 0; p < vi.format.numPlanes; p++) {
            for (int i = 0; i < numInputs && !((desc.passthroughPlanes >> p) & 1); i++) {
                if (oneIn(6) && p < d->inputs[i].format.numPlanes && samePlane(d->inputs[i], p, vi, p)) {
                    desc.passthroughPlanes |= 1 << p;
                    desc.passthroughInput[p] = i;
                }
            }
        }
        d->passthroughPlanes = desc.passthroughPlanes;
        if (oneIn(2)) {
            desc.beginFrame = beginFrame;
            d->hasState = oneIn(2);
            if (d->hasState || oneIn(2))
                desc.endFrame = endFrame;
            if (oneIn(large ? 200 : 25))
                d->failingFrame = draw(0, vi.numFrames - 1);
        }
        const bool valid = !oneIn(25);
        if (!valid)
            spoil(desc, *d);

        const bool useMap = oneIn(2);
        std::string error;
        refusalExpected = !valid;
        VSNode *node = create(useMap, vsapi->createTiledVideoFilter, vsapi->createTiledVideoFilter2, "Tiled", desc, error);
        refusalExpected = false;
        addCreated(node, d, valid, useMap, error);
    }

    struct Rows {
        VSNode *node;
        int offset; /* of the luma plane */
        int halo;
        int rateNum = 1;
        int rateDen = 1;
    };

    /* A tiled filter reading each input a number of rows further down, with the format and width of the
       first one. This is all that cropping, adding borders, stacking and merging are here, and with a
       rate it is a zoom. */
    VSNode *addRows(const std::vector<Rows> &inputs, int height) {
        VSVideoInfo vi = *vsapi->getVideoInfo(inputs[0].node);
        vi.height = height;
        std::unique_ptr<Filter> d = newFilter(vi);
        for (const Rows &input : inputs) {
            d->addInput(input.node);
            VSTileInput tile = {};
            tile.node = input.node;
            for (int p = 0; p < vi.format.numPlanes; p++) {
                tile.windows[p].offset = input.offset / (1 << (p ? vi.format.subSamplingH : 0));
                tile.windows[p].haloTop = input.halo;
                tile.windows[p].haloBottom = input.halo;
                tile.windows[p].rateNum = input.rateNum;
                tile.windows[p].rateDen = input.rateDen;
            }
            d->tiles.push_back(tile);
        }
        VSTiledFilterDesc desc = {};
        desc.vi = &d->vi;
        desc.inputs = d->tiles.data();
        desc.numInputs = static_cast<int>(d->tiles.size());
        desc.process = process;
        desc.free = filterFree;
        desc.instanceData = d.get();
        std::string error;
        VSNode *node = create(true, vsapi->createTiledVideoFilter, vsapi->createTiledVideoFilter2, "Rows", desc, error);
        addCreated(node, d, true, true, error);
        return nodes.back();
    }

    static int heightOf(VSNode *node) {
        return vsapi->getVideoInfo(node)->height;
    }

    VSNode *filtered(VSNode *node, int count) {
        static const int halos[] = { 0, 1, 1, 1, 2, 3, 6 };
        for (int i = 0; i < count; i++)
            node = addRows({ { node, 0, drawOne(halos) } }, heightOf(node));
        return node;
    }

    VSNode *cropped(VSNode *node, int top, int bottom) {
        return addRows({ { node, top, 0 } }, heightOf(node) - top - bottom);
    }

    VSNode *bordered(VSNode *node, int top, int bottom) {
        return addRows({ { node, -top, 0 } }, heightOf(node) + top + bottom);
    }

    VSNode *stacked(VSNode *upper, VSNode *lower) {
        return addRows({ { upper, 0, 0 }, { lower, -heightOf(upper), 0 } }, heightOf(upper) + heightOf(lower));
    }

    VSNode *merged(VSNode *node1, VSNode *node2) {
        return addRows({ { node1, 0, 0 }, { node2, 0, 0 } }, heightOf(node1));
    }

    void addParts() {
        VSNode *node = drawNode();
        const int height = heightOf(node);
        if (height < 16 || height % 4)
            return;
        const int cut = 4 * draw(1, height / 4 - 1);
        const int first = draw(0, 6), second = draw(0, 3), third = draw(0, 2);
        const bool lower = oneIn(2);
        switch (draw(0, 4)) {
        case 0: { /* the upper part of one chain over the lower part of another */
            VSNode *upperPart = cropped(filtered(node, first), 0, height - cut);
            stacked(upperPart, cropped(filtered(node, second + third), cut, 0));
            break;
        }
        case 1: { /* a part filtered before and after it is cut out, pasted back over all of it */
            VSNode *whole = filtered(node, first);
            VSNode *part = cropped(filtered(node, second), lower ? cut : 0, lower ? 0 : height - cut);
            merged(whole, bordered(filtered(part, third), lower ? cut : 0, lower ? 0 : height - cut));
            break;
        }
        case 2: { /* moved down or up, the rest cropped off */
            VSNode *moved = bordered(filtered(node, third), lower ? cut : 0, lower ? 0 : cut);
            VSNode *shifted = cropped(moved, lower ? 0 : cut, lower ? cut : 0);
            merged(shifted, filtered(node, second));
            break;
        }
        case 3: { /* zoomed in a little at a time */
            for (int i = 0; i < first + 3; i++)
                node = addRows({ { node, 0, third, 64887, 65536 } }, height);
            break;
        }
        default: { /* a filter that is cropped off entirely */
            VSNode *moved = cropped(bordered(node, cut, 0), 0, cut);
            VSNode *unseen = filtered(moved, third + 1);
            VSNode *other = filtered(node, second);
            VSNode *both = lower ? stacked(unseen, other) : stacked(other, unseen);
            VSNode *seen = merged(moved, node);
            merged(seen, cropped(both, lower ? height : 0, lower ? 0 : height));
            break;
        }
        }
    }

    void addFrameMap() {
        VSNode *first = drawNode();
        VSVideoInfo vi = *vsapi->getVideoInfo(first);
        std::vector<VSNode *> alike;
        for (VSNode *node : nodes) {
            const VSVideoInfo *other = vsapi->getVideoInfo(node);
            if (other->width == vi.width && other->height == vi.height && vsh::isSameVideoFormat(&other->format, &vi.format))
                alike.push_back(node);
        }
        vi.numFrames = draw(1, 9);
        std::unique_ptr<Filter> d = newFilter(vi);
        d->addInput(first);
        if (oneIn(3))
            d->addInput(alike[draw(0, static_cast<int>(alike.size()) - 1)]);
        for (int n = 0; n < vi.numFrames; n++) {
            const int input = draw(0, static_cast<int>(d->inputs.size()) - 1);
            const int numFrames = d->inputs[input].numFrames;
            /* now and then past either end of the input, which is clamped to it */
            const int frame = oneIn(10) ? draw(-5, numFrames + 5) : draw(0, numFrames - 1);
            d->frames.emplace_back(input, frame);
        }

        std::vector<VSFilterDependency> dependencies;
        for (VSNode *node : d->nodes)
            dependencies.push_back({ node, rpGeneral });
        VSFrameMapFilterDesc desc = {};
        desc.vi = &d->vi;
        desc.inputs = dependencies.data();
        desc.numInputs = static_cast<int>(dependencies.size());
        desc.mapFrame = mapFrame;
        desc.beginFrame = oneIn(3) ? beginFrame : nullptr;
        desc.free = filterFree;
        desc.instanceData = d.get();
        const bool useMap = oneIn(2);
        std::string error;
        VSNode *node = create(useMap, vsapi->createFrameMapVideoFilter, vsapi->createFrameMapVideoFilter2, "FrameMap", desc, error);
        addCreated(node, d, true, useMap, error);
    }

    void addPlaneMap() {
        VSVideoInfo vi = *vsapi->getVideoInfo(drawNode());
        if (oneIn(3)) {
            const VSVideoFormat format = vi.format;
            vsapi->queryVideoFormat(&vi.format, cfGray, format.sampleType, format.bitsPerSample, 0, 0, core);
        }
        std::unique_ptr<Filter> d = newFilter(vi);
        VSPlaneMapFilterDesc desc = {};
        for (int p = 0; p < vi.format.numPlanes; p++) {
            std::vector<std::pair<VSNode *, int>> candidates;
            for (VSNode *node : nodes) {
                const VSVideoInfo &other = *vsapi->getVideoInfo(node);
                for (int q = 0; q < other.format.numPlanes; q++)
                    if (samePlane(other, q, vi, p))
                        candidates.emplace_back(node, q);
            }
            const int last = static_cast<int>(candidates.size()) - 1;
            const std::pair<VSNode *, int> chosen = candidates[draw(std::max(0, last - 5), last)];
            size_t input = 0;
            while (input < d->nodes.size() && d->nodes[input] != chosen.first)
                input++;
            if (input == d->nodes.size())
                d->addInput(chosen.first);
            desc.planeInput[p] = static_cast<int>(input);
            desc.planeSource[p] = chosen.second;
        }
        desc.vi = &d->vi;
        desc.inputs = d->nodes.data();
        desc.numInputs = static_cast<int>(d->nodes.size());
        desc.beginFrame = oneIn(4) ? beginFrame : nullptr;
        desc.free = filterFree;
        desc.instanceData = d.get();
        const bool useMap = oneIn(2);
        std::string error;
        VSNode *node = create(useMap, vsapi->createPlaneMapVideoFilter, vsapi->createPlaneMapVideoFilter2, "PlaneMap", desc, error);
        addCreated(node, d, true, useMap, error);
    }

    /* One of the core's own filters, which run together with these. It may refuse the clip. */
    void addStandard() {
        static const char *const names[] = { "Invert", "Median", "FlipVertical", "Turn180", "SeparateFields", "Reverse" };
        const char *name = drawOne(names);
        VSMap *args = vsapi->createMap();
        vsapi->mapSetNode(args, "clip", drawNode(), maReplace);
        if (!strcmp(name, "SeparateFields"))
            vsapi->mapSetInt(args, "tff", 1, maReplace);
        VSMap *result = vsapi->invoke(vsapi->getPluginByID(VSH_STD_PLUGIN_ID, core), name, args);
        if (!vsapi->mapGetError(result))
            add(vsapi->mapGetNode(result, "clip", 0, nullptr));
        vsapi->freeMap(args);
        vsapi->freeMap(result);
    }

    void addOrdinary() {
        VSNode *input = drawNode();
        std::unique_ptr<Filter> d = newFilter(*vsapi->getVideoInfo(input));
        d->addInput(input);
        const VSFilterDependency dependency = { input, rpStrictSpatial };
        Filter *data = d.release();
        add(vsapi->createVideoFilter2("Ordinary", &data->vi, ordinaryGetFrame, filterFree, fmParallel, &dependency, 1, data, core));
    }

public:
    Graph(uint64_t seed, bool wholeFrames) : random(seed), seed(seed), wholeFrames(wholeFrames) {
        large = oneIn(8);
        addSource();
        if (oneIn(2))
            addSource();
        const int count = large ? draw(10, 30) : draw(1, 10);
        for (int i = 0; i < count; i++) {
            const int kind = draw(1, 100);
            if (kind <= 38)
                addTiled();
            else if (kind <= 62)
                addParts();
            else if (kind <= 74)
                addFrameMap();
            else if (kind <= 86)
                addPlaneMap();
            else if (kind <= 95)
                addStandard();
            else
                addOrdinary();
        }
    }

    ~Graph() {
        for (VSNode *node : nodes)
            vsapi->freeNode(node);
    }

    Graph(const Graph &) = delete;
    Graph &operator=(const Graph &) = delete;

    VSNode *output() const {
        return nodes.back();
    }

    /* How many of the graph's filters the plan for the output's first frame runs together, 0 when
       the output isn't a tiled filter. Nodes that a filter of the core made for itself, as
       SeparateFields does, don't count. */
    int filtersTogether() const {
        const auto start = std::chrono::steady_clock::now();
        VSMap *plan = vsapi->getTiledPlan(output(), 0);
        const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
        if (seconds > 1)
            fail("planning took " + std::to_string(seconds) + " s");
        if (!plan)
            return 0;
        int count = 0;
        const int numNodes = vsapi->mapNumElements(plan, "nodes");
        for (int i = 0; i < numNodes; i++) {
            VSNode *node = vsapi->mapGetNode(plan, "nodes", i, nullptr);
            count += std::find(nodes.begin(), nodes.end(), node) != nodes.end();
            vsapi->freeNode(node);
        }
        vsapi->freeMap(plan);
        return count;
    }
};

struct RenderedFrame {
    bool failed = false;
    uint64_t hash = 0; /* of its pixels and of the properties the filters set */
};

struct Render {
    std::mutex lock;
    std::condition_variable allArrived;
    std::vector<RenderedFrame> frames;
    size_t arrived = 0;
};

void VS_CC frameDone(void *userData, const VSFrame *frame, int n, VSNode *node, const char *) {
    RenderedFrame result;
    if (frame) {
        const VSVideoInfo &vi = *vsapi->getVideoInfo(node);
        for (int p = 0; p < vi.format.numPlanes; p++) {
            const PlaneSize size = planeSize(vi, p);
            for (int row = 0; row < size.height; row++)
                result.hash = hashRow(vsapi->getReadPtr(frame, p) + row * vsapi->getStride(frame, p), size.rowBytes, result.hash);
        }
        int error;
        result.hash = mix(result.hash, static_cast<uint64_t>(vsapi->mapGetInt(vsapi->getFramePropertiesRO(frame), "Trail", 0, &error)));
        vsapi->freeFrame(frame);
    } else {
        result.failed = true;
    }
    Render *render = static_cast<Render *>(userData);
    /* notified under the lock, as render is gone once the waiting thread has seen the last frame */
    std::lock_guard<std::mutex> guard(render->lock);
    render->frames[n] = result;
    if (++render->arrived == render->frames.size())
        render->allArrived.notify_one();
}

/* Every frame of node, all requested at once. */
std::vector<RenderedFrame> renderAll(VSNode *node) {
    Render render;
    const int numFrames = vsapi->getVideoInfo(node)->numFrames;
    render.frames.resize(numFrames);
    for (int n = 0; n < numFrames; n++)
        vsapi->getFrameAsync(n, node, frameDone, &render);
    std::unique_lock<std::mutex> guard(render.lock);
    render.allArrived.wait(guard, [&render] { return render.arrived == render.frames.size(); });
    return render.frames;
}

/* No graph has a clip whose size varies. This hands a gray one on through a plane map that leaves
   the entries for the planes gray doesn't have zero, which must be accepted. */
void checkGrayOfVaryingSize() {
    VSPlugin *plugin = vsapi->getPluginByID(VSH_STD_PLUGIN_ID, core);
    const int widths[] = { 64, 96 };
    VSMap *clips = vsapi->createMap();
    for (int width : widths) {
        VSMap *args = vsapi->createMap();
        vsapi->mapSetInt(args, "format", pfGray8, maReplace);
        vsapi->mapSetInt(args, "width", width, maReplace);
        vsapi->mapSetInt(args, "height", 32, maReplace);
        vsapi->mapSetInt(args, "length", 1, maReplace);
        VSMap *result = vsapi->invoke(plugin, "BlankClip", args);
        vsapi->mapConsumeNode(clips, "clips", vsapi->mapGetNode(result, "clip", 0, nullptr), maAppend);
        vsapi->freeMap(args);
        vsapi->freeMap(result);
    }
    vsapi->mapSetInt(clips, "mismatch", 1, maReplace);
    VSMap *result = vsapi->invoke(plugin, "Splice", clips);
    VSNode *varying = vsapi->mapGetNode(result, "clip", 0, nullptr);
    vsapi->freeMap(clips);
    vsapi->freeMap(result);

    VSPlaneMapFilterDesc desc = {};
    desc.vi = vsapi->getVideoInfo(varying);
    desc.inputs = &varying;
    desc.numInputs = 1;
    if (VSNode *node = vsapi->createPlaneMapVideoFilter2("PlaneMap", &desc, core)) {
        for (int n = 0; n < 2; n++) {
            const VSFrame *frame = vsapi->getFrame(n, node, nullptr, 0);
            if (!frame || vsapi->getFrameWidth(frame, 0) != widths[n])
                fail("a plane map of a gray clip whose size varies gives the wrong frames");
            vsapi->freeFrame(frame);
        }
        vsapi->freeNode(node);
    } else {
        fail("a plane map of a gray clip whose size varies was refused");
    }
    vsapi->freeNode(varying);
}

} // namespace

int main(int argc, char **argv) {
    setvbuf(stdout, nullptr, _IONBF, 0);
    const double seconds = argc > 1 ? atof(argv[1]) : 30;
    const uint64_t seed = argc > 2 ? strtoull(argv[2], nullptr, 10) : static_cast<uint64_t>(std::chrono::system_clock::now().time_since_epoch().count() / 1000);
    const int threads = argc > 3 ? std::max(1, atoi(argv[3])) : 4;

    if (!getenv("VS_TILED_BAND_BUDGET")) {
#ifdef _WIN32
        _putenv_s("VS_TILED_BAND_BUDGET", "1");
#else
        setenv("VS_TILED_BAND_BUDGET", "1", 1);
#endif
    }

    vsapi = getVapourSynthAPI(VAPOURSYNTH_API_VERSION);
    /* getTiledPlan is a graph function, which needs exactly the core this was built for */
    if (!vsapi || vsapi->getAPIVersion() != VAPOURSYNTH_API_VERSION) {
        printf("needs a core with API %d.%d\n", VAPOURSYNTH_API_MAJOR, VAPOURSYNTH_API_MINOR);
        return 3;
    }
    core = vsapi->createCore(0);
    vsapi->addLogHandler(logHandler, nullptr, nullptr, core);
    vsapi->setThreadCount(threads, core);
    printf("tiled_fuzz: %g s, seed %llu, %d threads\n", seconds, static_cast<unsigned long long>(seed), threads);

    checkGrayOfVaryingSize();
    int graphs = 0, together = 0, frames = 0, failedFrames = 0;
    const auto start = std::chrono::steady_clock::now();
    do {
        graphSeed = seed + graphs;
        {
            const Graph tiled(graphSeed, false), whole(graphSeed, true);
            if (tiled.filtersTogether() > 1)
                together++;
            if (whole.filtersTogether() > 1)
                fail("the copy that should make whole frames runs filters together");
            const std::vector<RenderedFrame> a = renderAll(tiled.output()), b = renderAll(whole.output());
            if (a.size() != b.size())
                fail("the two copies differ in length");
            for (size_t n = 0; n < std::min(a.size(), b.size()); n++) {
                frames++;
                failedFrames += a[n].failed;
                if (a[n].failed != b[n].failed)
                    fail("frame " + std::to_string(n) + " only fails " + (a[n].failed ? "when filters run together" : "as whole frames"));
                else if (a[n].hash != b[n].hash)
                    fail("frame " + std::to_string(n) + " differs from the one made of whole frames");
            }
        }
        if (const int left = liveStates.exchange(0))
            fail(std::to_string(left) + " frame states were never given back");
        graphs++;
    } while (std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count() < seconds);

    /* about two graphs in five have some, so this many without any means that nothing was tested */
    if (graphs >= 50 && !together)
        fail("no graph had filters running together, is VS_TILED_FUSION=0 set?");

    vsapi->freeCore(core);
    if (const int left = liveFilters)
        fail(std::to_string(left) + " filters were never freed");

    printf("  %d graphs, %d of them with filters running together, %d frames, %d of them failing on purpose\n", graphs, together, frames, failedFrames);
    if (failures) {
        printf("FAILED: %d failures (seed %llu)\n", failures.load(), static_cast<unsigned long long>(seed));
        return 1;
    }
    printf("ALL PASS\n");
    return 0;
}
