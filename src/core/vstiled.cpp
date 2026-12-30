/*
* Copyright (c) 2026 Fredrik Mellbin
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

/* Tiled filters (createTiledVideoFilter), frame maps (createFrameMapVideoFilter) and plane maps
   (createPlaneMapVideoFilter).

   The words used in this file:

     tree        What one frame request of a tiled node computes in one go: the requested node,
                 which is its root, and the nodes below it that run together with it.
     fused       In a tree. A fused node has joined the tree, and its frame is never requested.
     external    A frame that the tree requests as usual, because its node can't join or is better
                 off not joining. Each has a reason, which getTiledPlan reports.
     read        A node in a tree is read when something in the tree reads its rows. One that isn't
                 is there for its properties alone, and only its beginFrame runs.
     recomputed  Fused although other frames or consumers read the same rows. Every tree reading
                 them then computes them again instead of requesting a cached frame.
     band        The rows the root writes at a time. Every fused node is called for the rows of its
                 own that a band needs.
     ring        The buffer a fused node writes the rows of a plane to and its readers read them
                 from. It wraps around and holds only the rows still needed.
     halo        The rows a window reads above and below the ones it maps to.
     walk        One pass of planning a tree. planTree walks again whenever a walk finds out
                 something that changes the plan.

   The tree. A tiled node's getFrame is tiledGetFrame below. For every frame it first plans a tree:
   starting at the requested node it walks the inputs, and each input that is itself tiled and
   fusable (see VSNode::fusableInto and addInput) joins the tree instead of being requested.
   Everything else is an external and is requested as usual. Once those frames arrive, every node's
   beginFrame runs, inputs first, so the frame properties flow up the tree the way they would
   through real frames. Then each plane is produced on its own: the tree is pulled from the top in
   bands of rows, every fused node writing into a small ring that its consumer reads, so the frames
   between the nodes never exist.

   Shared nodes. A node that several consumers read joins too, provided every one of their edges
   into it is in the tree, at the same frame. It is then planned once and produced once, into one
   ring that holds what all its readers need (planTree, measureReaders and ringRows). So the tree
   is really a graph without cycles. A node that is also read by a consumer outside the tree, or
   at another frame, doesn't join this way: it keeps its cache and is an external, which computes
   it once as well.

   Frame maps. A frame map's output frame is a frame of one of its inputs, so the walk goes through
   a fusable frame map as well: it asks the frame map which input and frame that is and goes on
   from there, and the frame map joins the tree only to have its beginFrame run. Every node in the
   tree therefore makes a frame of its own number, which is the requested one until a frame map
   changes it, and an external is a node and a frame number. A frame map outside a tree is a node
   like any other, whose getFrame (frameMapGetFrame) requests the one frame it maps to.

   Plane maps. A plane map is seen through the same way: it joins the tree with all its inputs, at
   its own frame, and each plane it gives is followed into the input and plane it comes from. The
   plane being produced can therefore be another plane of the node producing it: output plane 1
   may be plane 2 of a node further down, which only works because a plane map's planes keep
   their size. An input the plane map only takes properties from joins the tree as well, so a
   tiled node there runs its beginFrame and never its process. Outside a tree, planeMapGetFrame
   makes the frame from the input frames' planes, sharing them.

   Repeated planes. Plane maps can also make one plane of a node part of several planes of the
   root: a plane given twice, or given once and read again by a node that gives another plane. The
   planes of the root are produced one after the other, each with rings of its own, so that node
   would compute its plane once for each of them. planTree finds such a node and makes it an
   external instead, whose frame holds the plane for all of them (listRepeated).

   Planes passed through. A node passing a plane through hands on its input's plane as it is, so
   for that plane it drops out of the tree: its consumer reads whatever produces the input's plane
   directly. A plane the root passes through all the way from an external frame is shared with
   that frame. A frame map passes every plane through. A node whose plane nothing in the tree
   reads is not run for that plane.

   Windows. Each input of a tiled node has a window for every output plane (VSTileWindow): which
   of the input's planes is read when the output plane's rows are written, and which rows of it. A
   tree follows a window into the plane of the same number, at the window's rate and shifted by
   its offset, so an input can have another size than its reader. An input's rows are produced
   from the first one any reader needs to the last one, into a ring sized by where its readers
   work (measureReaders). A node that two readers read at different rates is an external, since
   their reading drifts apart over the plane. An input whose window reads another plane, such as
   MaskedMerge's mask standing in for subsampled chroma, is an external whenever its rows are read
   (VSTiledFilter::requested), handed to the node as a whole frame. Nothing about it then depends
   on the plane being produced, and the runs of the planes, which happen one after the other, all
   read the same frame. Where only the properties of such an input are read, as by a node passing
   every plane through, it may join.

   Recomputing. Cheap nodes, which are the frame maps, the plane maps and the tiled nodes flagged
   internalCheapRows, also join where other frames or consumers read the same rows, which the tree
   then computes again (addInput). DoubleWeave reads each field for two of its frames, for
   instance, and a SeparateFields making those fields still runs together with it that way.

   Fields. A filter on the fields DoubleWeave reads would be an external when it isn't cheap. But
   filtered fields are mostly woven back into the frames they came from, by a SelectEvery picking
   every second woven frame, and then only one of the two woven frames reading a field is ever
   requested. What DoubleWeave weaves then joins the tree, at both fields, as if it had a single
   consumer (addInputs). The reinterlacing idiom, SeparateFields, SelectEvery, DoubleWeave and
   SelectEvery, runs as one tree that way, with any tiled filters in between.

   Threads. A tree runs on the one thread that produces the root's frame, which is what keeps its
   rows in that core's cache. It also means that the inputs of a node with several fused inputs
   are computed one after the other, while the other threads compute other frames. Requesting such
   inputs as frames when threads had nothing to do, to compute them at the same time, was tried.
   It made single frames up to 1.6x faster at 4K, but with frames in flight threads are idle for a
   moment all the time, and the inputs it then turned into frames cost up to 16% of the
   throughput.

   What the threads must keep to is I35 to I39 in vsvulkanexec_protocol.md. No core lock is held
   while a callback of a filter or map runs, mapFrame during planning included. Trees on several
   threads call one filter at the same time, also for the same frame, so only what its beginFrame
   leaves in frameState belongs to one of them. Planning asks the nodes about their caches,
   consumers and readers one at a time, and those can change between two answers. So the answers
   only ever decide what a frame costs, never its pixels. And a plan names nodes by plain
   pointers, which is safe because it only reaches them through the root's dependencies.

   Whole frames. With no fused input the tree is the one node and each plane is a single call over
   the whole plane, the same work a non-tiled filter does. A node making whole frames
   (tfWholeFrames, and every node whose output format or size varies) is always such a tree, its
   inputs all frames of any format and size. Where its output varies, each frame takes input 0's
   frame's format and size, or what its beginFrame chooses, which is why every node begins before
   the frame exists. */

#include "vstiled.h"
#include "vscore.h"
#include "cpucache.h"
#include "lockorder.h"
#include "VSHelper4.h"
#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <memory>
#include <numeric>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

/* What writing rows of one output plane reads of one input, as the core keeps a VSTileWindow:
   rows [a, b) read rows [floor(a * rateNum / rateDen) + offset - haloTop,
   ceil(b * rateNum / rateDen) + offset + haloBottom) of the input's plane `plane`. */
struct TileWindow {
    int plane = -1; /* -1 when none of the input's rows are read */
    int offset = 0;
    int rateNum = 1; /* in lowest terms */
    int rateDen = 1;
    int haloTop = 0; /* clamped to the input plane's height, which already means all of it */
    int haloBottom = 0;
};

/* What a tiled node's description has beyond the common part. */
struct VSTiledFilter : VSFusableFilter {
    static constexpr Kind thisKind = Kind::Tiled;

    VSVideoInfo vi = {};
    /* Per input and output plane. A plane passed through has none (plane -1), and of a node making
       whole frames only the planes are used. */
    std::vector<std::array<TileWindow, 3>> windows;
    /* Per input, whether one of its windows makes its ring the whole plane, even at the smallest
       band this node reads it with. Running such an input together with this node would save no
       memory traffic and only keep its planes around for longer, so it is always requested as a
       frame. So is every input of a node making whole frames, for which this is set as well. */
    std::vector<char> readsWhole;
    /* Per input, whether any of its rows are read: by a window of a processed plane, or as a plane
       passed through. */
    std::vector<char> readsInput;
    /* Per input, why it is requested as a frame whenever its rows are read, or null when it can
       run together with the node. The one reason is "other_plane": a window reading another plane
       than the one written, which a tree doesn't follow. */
    std::vector<const char *> requested;
    int passthroughPlanes = 0;
    int passthroughInput[3] = {};
    /* internalCheapRows: computing its rows again for every tree reading them beats caching them. */
    bool cheap = false;
    /* internalReadsNext: input 1 is a frame map only this node reads, whose frame n is frame n + 1
       of input 0. */
    bool readsNext = false;
    /* The node makes its frames whole and never runs together with other filters. That is asked
       for with tfWholeFrames, and always so when vi's format or size varies, each frame then
       taking the format and size beginFrame leaves it. Its inputs come as frames of any format
       and size, and its halos and ring sizes are never used. */
    bool wholeFrames = false;
    VSTiledFilterProcess process = nullptr;
    VSTiledFilterEndFrame endFrame = nullptr;

    VSTiledFilter() : VSFusableFilter(thisKind) {
    }
};

/* What a frame map's description has beyond the common part. */
struct VSFrameMapFilter : VSFusableFilter {
    static constexpr Kind thisKind = Kind::FrameMap;

    VSFilterMapFrame mapFrame = nullptr;

    VSFrameMapFilter() : VSFusableFilter(thisKind) {
    }
};

/* What a plane map's description has beyond the common part. */
struct VSPlaneMapFilter : VSFusableFilter {
    static constexpr Kind thisKind = Kind::PlaneMap;

    VSVideoInfo vi = {}; /* where its format or size varies, every plane is that plane of one input */
    std::vector<char> readsInput; /* per input, whether an output plane comes from it */
    int planeInput[3] = {};
    int planeSource[3] = {};

    VSPlaneMapFilter() : VSFusableFilter(thisKind) {
    }
};

namespace {

/* The most nodes a tree may have, frame maps included, which bounds the recursion that plans and
   runs it. A longer chain becomes several trees with one frame between each, which costs too
   little to measure: per filter, 128 Inverts or 3x3 convolutions in a row took within 3% of the
   time of 64 (Gray8 1080p to GrayS 4K). Nodes planned only for their properties are counted on
   their own against the same bound, so that a long chain of them never takes the room of the
   nodes whose rows are read. */
constexpr int maxTreeNodes = 64;

/* The most a tree may compute again where other trees or frames read the same rows (see
   addInput). What counts is every tiled node whose rows the tree computes at or below a
   recomputed node, once for each frame of it. That work is repeated by every such tree, which
   beats reading a cached frame for the filters flagged internalCheapRows, but not without bound.
   Measured against the same chain with a cache (9800X3D, 1080p 8 bit, 4K 8 and 16 bit) for
   chains of Invert, Limiter, FlipHorizontal or AddBorders and Crop read at two frames, which
   counts every filter twice: 4 in a row ran 1.2-1.9x faster computed again with 4 threads and
   1.8-3.0x with 16, and 8 in a row 0.94-1.4x and 1.8-2.5x. */
constexpr int maxRecomputed = 16;

/* The bytes one band of rows may take in all the rings of a plane together, which sets the band
   height. The rings themselves take more: each holds the band and the rows read around it,
   rounded up to a power of two rows, which is twice this for 3x3 kernels. A per core L2 is shared
   by two threads, and the external inputs and the output stream through it as well. Measured
   (9800X3D), larger budgets were no faster for 4K frames and slower for frames small enough to
   stay in L3. VS_TILED_BAND_BUDGET replaces it (bandBudget). */
constexpr size_t defaultBandBudget = 128 * 1024;
constexpr int maxBandRows = 64;

/* The band starts from the most rows any reader in the plane reads around its own, at least 1
   and at most maxBandFloor, and doubles while the budget allows.

   A low start is what keeps wide frames inside the budget. From 4K on, a long chain's rings no
   longer fit it at 8 rows, and at 8K float a chain of 3x3 filters then took 15 MB of rings per
   tree, more than the L3 holds for 16 threads, and ran 7.5x slower than at 2 rows.

   Starting below the halo is not worth it. The ring holds those rows beside the band anyway, so
   its memory barely shrinks while the calls multiply, which made large vertical convolutions up
   to 2x slower at a band of 1.

   Measured from 1080p to 16K (9800X3D, 16 threads): long chains of point and 3x3 filters 1.3-1.9x
   faster than starting at 8 rows, nothing measurably slower. */
constexpr int maxBandFloor = 8;

/* The smallest band for a reader reading `halo` rows around the ones it writes, haloTop plus
   haloBottom. */
int bandFloor(int halo) {
    return std::clamp(halo, 1, maxBandFloor);
}

/* The bytes the rings of one tree may take, of which rows that only wait in a very tall ring don't
   count (layoutRings). Beyond it the node with the largest ring becomes a frame of its own, until
   the rest fits (planTree). Every thread runs a tree of its own, and rows that fall out of the L3
   are read from memory again for every filter in it. So the budget is two thirds of the L3 there
   is for each thread (ringMemoryBudget), as the frames read and written pass through it as well.

   Measured on eight CPUs with 1.1 to 6 MiB for each thread (test/tiling_thresholds.py), with
   chains of 17 to 62 filters from 1080p to 8K. The best value lay between 0.5 and 4 MiB. Two
   thirds of the L3 took 3% longer than that on average and half of it 2%, but 1 MiB 8% and 5 MiB
   53%. In scripts several filters often read the same clip, though, and a cut then takes more
   frames than it does in a chain. With 1.2 MiB for each thread, imitated by frames 5 times as
   wide (9800X3D), two of vs-jetpack's masks at 4K float ran 1.3x and 1.4x faster with two thirds
   than with half.

   Where the cores don't all have the same L3 it is two thirds of the average, but not more than
   the threads with the least have, whose rings would never fit then. That is 2 MiB on a 7950X3D,
   with 96 MiB for one half of the cores and 32 for the other, and as good as the best value on
   it and on a 9950X3D.

   Where the size of the L3 isn't known it is 1 MiB, which suits CPUs without one as well, such as
   Apple's, and is the most it gets where some of the cores have none, such as on Lunar Lake. Less
   than 512 KiB made the chains slower on all eight, and more than 4 MiB none of them faster, while
   a virtual machine often has the L3 of a computer it shares with others. */
constexpr size_t defaultRingMemoryBudget = 1024 * 1024;
constexpr size_t minRingMemoryBudget = 512 * 1024;
constexpr size_t maxRingMemoryBudget = 4 * 1024 * 1024;

/* VS_TILED_FUSION=0 makes every tiled node produce whole frames, to compare the two. Read once:
   it is a debugging switch, not something to change while a process runs. */
bool fusionEnabled() {
    static const bool enabled = [] {
        const char *value = std::getenv("VS_TILED_FUSION");
        return !(value && !std::strcmp(value, "0"));
    }();
    return enabled;
}

/* The environment variable `name` as a number of bytes, fallback when it is unset or anything
   but digits. */
size_t bytesFromEnvironment(const char *name, size_t fallback) {
    const char *value = std::getenv(name);
    if (!value)
        return fallback;
    const char *end = value + std::strlen(value);
    size_t bytes = fallback;
    auto [last, error] = std::from_chars(value, end, bytes);
    return error == std::errc() && last == end ? bytes : fallback;
}

/* The two cache budgets, which VS_TILED_BAND_BUDGET and VS_TILED_RING_MEMORY replace to measure
   them on other CPUs. Read once, like VS_TILED_FUSION. */
size_t bandBudget() {
    static const size_t bytes = bytesFromEnvironment("VS_TILED_BAND_BUDGET", defaultBandBudget);
    return bytes;
}

size_t ringMemoryBudget() {
    static const size_t bytes = [] {
        const L3PerThread l3 = getL3PerThread();
        const size_t fits = std::min({ l3.average / 3 * 2, l3.least, l3.everywhere ? maxRingMemoryBudget : defaultRingMemoryBudget });
        return bytesFromEnvironment("VS_TILED_RING_MEMORY", fits ? std::clamp(fits, minRingMemoryBudget, maxRingMemoryBudget) : defaultRingMemoryBudget);
    }();
    return bytes;
}

/* The rows of the ring behind a single reader that works on a band at a time: while it works on
   rows [a, b), with b - a at most a band, its input is produced up to b + haloBottom and the rows
   from a - haloTop on are still needed. The whole plane when a ring would be no smaller. */
int ringRows(int band, int haloTop, int haloBottom, int height) {
    int needed = band + haloTop + haloBottom;
    int rows = 1;
    while (rows < needed && rows < height)
        rows *= 2;
    return std::min(rows, height);
}

ptrdiff_t ringStride(int width, const VSVideoFormat &format) {
    const ptrdiff_t alignment = VSFrame::alignment;
    return (static_cast<ptrdiff_t>(width) * format.bytesPerSample + (alignment - 1)) & ~(alignment - 1);
}

/* desc as the kind of description T is, null when it is another kind or there is none. */
template<typename T>
const T *as(const VSFusableFilter *desc) {
    return desc && desc->kind == T::thisKind ? static_cast<const T *>(desc) : nullptr;
}

/* Which input frame n of a frame map comes from, -1 when mapFrame names one that does not exist,
   and in frame the frame of it, clamped to that input. */
int mapFrame(const VSFrameMapFilter *map, int n, int &frame) {
    int input = 0;
    VS_LOCK_BOUNDARY("a frame map's mapFrame");
    frame = map->mapFrame ? map->mapFrame(n, &input, map->instanceData) : n;
    if (input < 0 || static_cast<size_t>(input) >= map->inputs.size())
        return -1;
    frame = map->inputs[input]->clampFrameNumber(frame);
    return input;
}

/* The video info of frame, the format and size being the frame's and the rest its clip's, vi. */
VSVideoInfo frameInfo(const VSVideoInfo &vi, const VSFrame *frame) {
    VSVideoInfo info = vi;
    info.format = *frame->getVideoFormat();
    info.width = frame->getWidth(0);
    info.height = frame->getHeight(0);
    return info;
}

/* The video info a node with vi starts a frame with: vi, the format and size where they vary
   being those of source, the frame its planes come from. */
VSVideoInfo frameGeometry(const VSVideoInfo &vi, const VSVideoInfo &source) {
    VSVideoInfo info = vi;
    if (info.format.colorFamily == cfUndefined)
        info.format = source.format;
    if (!info.width) {
        info.width = source.width;
        info.height = source.height;
    }
    return info;
}

/* A reference to something in the tree or to one of the external frames the tree requests. It
   says what a plan node reads (PlanNode::inputs), where an entry is a plan node, an index into
   Plan::nodes. It also says where the rows of a plane come from (Source), where an entry is a
   producer, an index into PlaneRun::producers. An external frame is a slot of Plan::externals in
   both. The two share one int, an entry as its index and an external frame as -(slot + 1). */
class Ref {
    int value;

    explicit Ref(int value) : value(value) {
    }
public:
    static Ref entry(int index) {
        return Ref(index);
    }

    static Ref external(int slot) {
        return Ref(-slot - 1);
    }

    bool isExternal() const {
        return value < 0;
    }

    int index() const {
        assert(value >= 0);
        return value;
    }

    int slot() const {
        assert(value < 0);
        return -value - 1;
    }
};

/* A node of the tree and the frame of it the tree makes, as planTree decides them; nothing of it
   changes once planTree has returned. */
struct PlanNode {
    VSNode *node = nullptr;
    const VSFusableFilter *desc = nullptr; /* the node's description, of whichever kind */
    int frame = 0; /* the number of the frame the node makes */
    std::vector<Ref> inputs; /* per input; a frame map has one, the input its frame comes from */
    /* edges is how many consumer edges in the tree reach the node. consumerEdges is how many it
       has in all (VSNode::sharedConsumerEdges) when it joined as a node several consumers read,
       else 0. A shared node only stays in the tree when the two agree; see planTree. */
    size_t edges = 0;
    size_t consumerEdges = 0;
    bool read = false; /* whether anything in the tree reads its rows, not only its properties */
    bool readWhole = false; /* whether addReader has dealt with it and with everything below it already */
    /* recomputed: it joined although other frames or consumers read the same rows, which this
       tree then computes again instead of reading a cached frame (see addInput). recomputing: it
       did, or a node above it on the way it was planned from did, so the tree computes this
       node's rows again as well. */
    bool recomputed = false;
    bool recomputing = false;
};

/* The nearest recomputed node (PlanNode::recomputed) above an input being planned, or that input
   itself, and the reason it would have been an external for had it not been recomputed. */
struct Recomputed {
    VSNode *node;
    int frame;
    const char *reason;
};

/* A frame of a node that the tree requests instead of computing it, and why: the first reason
   found for keeping it out of the tree. The reasons are the names getTiledPlan reports. */
struct External {
    VSNode *node;
    int frame;
    const char *reason;
};

/* What a walk of planTree found out about a frame of a node, for the walks after it to follow:
     keptOut    the tree has to keep it out, for this reason (the first one found), else null
     read       something reads its rows although a walk first reached it for its properties
                alone, so it is planned as read from the start
     recompute  readers outside the tree read it as well, and being cheap it joins anyway,
                recomputed */
struct Rule {
    VSNode *node;
    int frame;
    const char *keptOut;
    bool read;
    bool recompute;
};

struct Plan {
    std::vector<PlanNode> nodes; /* inputs before their consumer, the root last */
    std::vector<External> externals;
    /* The rest is only used while planning. */
    int planned = 0; /* what this walk has spent of maxTreeNodes on nodes whose rows are read */
    int propsOnly = 0; /* and on nodes only planned for their properties, bounded the same */
    int recomputed = 0; /* what it has spent of maxRecomputed */
    std::vector<Rule> rules; /* what the walks so far found out */
    bool walkAgain = false; /* this walk found out more, so another one follows */
    /* The nodes whose frames the tree requests below a recomputed node. Every tree computing that
       node again requests them too, so tiledGetFrame has their caches kept on
       (VSNode::requestedAgainByTrees). */
    std::vector<VSNode *> requestedAgain;
    /* The recomputed nodes that took an earlier walk past maxRecomputed, and what each would be
       an external for otherwise. Every frame of such a node is an external from then on, not just
       the frame that went over: with one frame of a node computed again and the next requested,
       the trees of the frames around would have each of them made both ways. */
    std::vector<Recomputed> overBudget;
    bool wentOverBudget = false; /* in this walk */
    /* The nodes that two consumers in the tree read, but never one frame of them twice, whatever
       the request patterns say. They join like a node with a single consumer (addInputs). */
    std::vector<const VSNode *> readOnce;
    /* Set for explainTiledPlan, which must change nothing about how frames are made: its asks
       don't count toward the lapse of a cache kept on for trees (VSNode::fusableInto). */
    bool explaining = false;
};

/* The entry for frame `frame` of node in list, null when there is none. */
template<typename T>
const T *find(const std::vector<T> &list, const VSNode *node, int frame) {
    for (const T &entry : list)
        if (entry.node == node && entry.frame == frame)
            return &entry;
    return nullptr;
}

/* The rule about frame `frame` of node, made when there is none yet. */
Rule &rule(Plan &plan, VSNode *node, int frame) {
    for (Rule &entry : plan.rules)
        if (entry.node == node && entry.frame == frame)
            return entry;
    plan.rules.push_back({ node, frame, nullptr, false, false });
    return plan.rules.back();
}

/* Makes frame `frame` of node an external for the reason given, unless a reason came first. */
void keepOut(Plan &plan, VSNode *node, int frame, const char *reason) {
    Rule &kept = rule(plan, node, frame);
    if (!kept.keptOut)
        kept.keptOut = reason;
}

/* The external for frame `frame` of node, which is added for the reason given when the plan has
   none yet. */
Ref addExternal(Plan &plan, VSNode *node, int frame, const char *reason) {
    frame = node->clampFrameNumber(frame);
    const External *found = find(plan.externals, node, frame);
    if (!found) {
        plan.externals.push_back({ node, frame, reason });
        found = &plan.externals.back();
    }
    return Ref::external(static_cast<int>(found - plan.externals.data()));
}

int addTiled(Plan &plan, VSNode *node, int n, bool read, const Recomputed *recomputing, bool belowRecomputed);
void addInputs(Plan &plan, PlanNode &planNode, const std::vector<char> &reads, const std::vector<char> &readsWhole, bool read, const Recomputed *recomputing, bool belowRecomputed, const std::vector<const char *> *requested = nullptr);

/* Whether a node is cheap enough to compute again in every tree that reads it, rather than have it
   cached: a frame or plane map, which computes nothing, or a tiled node flagged internalCheapRows. */
bool isCheap(const VSFusableFilter *desc) {
    const VSTiledFilter *filter = as<VSTiledFilter>(desc);
    return !filter || filter->cheap;
}

/* The index of the plan node for frame `frame` of node, -1 when the plan has none. */
int findNode(const Plan &plan, const VSNode *node, int frame) {
    for (size_t i = 0; i < plan.nodes.size(); i++)
        if (plan.nodes[i].node == node && plan.nodes[i].frame == frame)
            return static_cast<int>(i);
    return -1;
}

/* Called when a further reader reaches plan node index, which the tree holds already, and reads
   it whole. A tiled node read whole never joins: had this reader reached it first, it would have
   been an external for every reader (addInput). So a rule keeps the tiled node out, and a new
   walk plans it that way. A map has no rows of its own and passes the reading on to what it
   reads. Once is enough for every node, as everything below it was planned before it: without
   that, maps that each read the one below twice would double the work with every level. Nothing
   is done for a node that is only there for its properties. */
void addReader(Plan &plan, int index) {
    PlanNode &node = plan.nodes[index];
    if (!node.read || node.readWhole)
        return;
    node.readWhole = true;
    if (as<VSTiledFilter>(node.desc)) {
        if (const Rule *known = find(plan.rules, node.node, node.frame); !known || !known->keptOut) {
            keepOut(plan, node.node, node.frame, "whole_plane");
            plan.walkAgain = true;
        }
    } else if (const VSPlaneMapFilter *planes = as<VSPlaneMapFilter>(node.desc)) {
        for (size_t i = 0; i < node.inputs.size(); i++)
            if (!node.inputs[i].isExternal() && planes->readsInput[i])
                addReader(plan, node.inputs[i].index());
    } else if (!node.inputs[0].isExternal()) {
        addReader(plan, node.inputs[0].index());
    }
}

/* How far around a frame showsOften asks a frame map about the frames next to it. */
constexpr int showWindow = 16;

/* Whether more than two frames of a frame map show frame `mapped` of its input `input`, its
   frame n being one of them. Asks the map about the showWindow frames on either side of n and
   about those one and two of the input's lengths away. That is where the std frame maps that
   show a frame more than twice do it: FreezeFrames and DuplicateFrames next to it, SelectEvery
   within one cycle of its offsets, Loop a length away. */
bool showsOften(const VSFrameMapFilter *map, VSNode *node, int n, int input, int mapped) {
    const int64_t numFrames = node->getVideoInfo().numFrames;
    const int64_t period = map->inputs[input]->getVideoInfo().numFrames;
    const auto shows = [=](int64_t other) {
        int frame;
        return other >= 0 && other < numFrames && other != n && mapFrame(map, static_cast<int>(other), frame) == input && frame == mapped;
    };
    int others = 0;
    for (int64_t other = static_cast<int64_t>(n) - showWindow; other <= static_cast<int64_t>(n) + showWindow && others < 2; other++)
        others += shows(other);
    for (int k : { -2, -1, 1, 2 }) {
        const int64_t offset = k * period;
        if (others < 2 && (offset < -showWindow || offset > showWindow))
            others += shows(n + offset);
    }
    return others >= 2;
}

/* Whether more than two frames of a consumer read the frame being planned, which keeps a cheap
   source from being computed again (see addInput). For the inputs of tiled nodes and plane maps
   that is known outright. A frame map has to be asked (showsOften), which is only done where the
   answer decides something: asking takes dozens of mapFrame calls, each a search through the
   frames a DeleteFrames or a Splice of many clips was given. */
struct ReadOften {
    bool known = false; /* the answer, when there is no frame map to ask */
    const VSFrameMapFilter *map = nullptr; /* else the one to ask, about its frame n of node showing frame mapped of input */
    VSNode *node = nullptr;
    int n = 0;
    int input = 0;
    int mapped = 0;
    bool operator()() const { return map ? showsOften(map, node, n, input, mapped) : known; }
};

/* Plans frame `frame` of source, an input of consumer, which is in the tree. Returns what goes in
   consumer's inputs: source's plan node when it joins the tree, else an external.

   source joins when it is fusable and the limits allow, a frame or plane map along with what it
   takes its frames from. So does one that is read once although its consumers' request patterns
   allow more (Plan::readOnce). A source several consumers read can join as well, once. A consumer
   reaching it again adds an edge to the node already there, which planTree checks against the
   edges the node has in all, and adds the rows that consumer reads (addReader). What the rings of
   the tree take is only known once a walk is done; see planTree.

     readsWhole       The tiled node reading the input reads it whole, which no tiled source joins
                      for. Maps hand this on, as they keep the planes' sizes.
     keptOut          When not null, the frame is an external anyway, for that reason. A rule an
                      earlier walk made does the same.
     read             False says that nothing reads the rows of the input, only its properties. It
                      then joins whatever readsWhole says, since it never gets a ring, and counts
                      against the bound of such nodes (Plan::propsOnly).
     recomputing      The nearest recomputed node above, null when there is none.
     belowRecomputed  Whether there is a recomputed node anywhere above. It differs from
                      recomputing below a reader of properties alone, see the end.
     readOften        Whether more than two frames of consumer read the frame.

   Recomputing. A cheap source (isCheap) also joins where the same rows are read elsewhere, by
   other frames of its consumer (a request pattern that isn't strictly spatial) or by consumers
   outside the tree. The tree then computes them again instead of requesting the cached frame.
   There are two exceptions:
   - More than two frames of the consumer read the frame, which readOften says. A still under a
     longer clip, or a frame a Loop or FreezeFrames repeats, is computed once by its cache
     instead of once for every frame showing it.
   - Some consumer takes the source's frames whole whatever trees do (VSNode::framesTaken), a
     filter that isn't tiled or a tiled one reading it whole. That frame is made anyway, and
     holds the rows.

   Everything below a recomputed node is computed again with it, and there only a cheap source
   joins. Every other source is requested as a frame, by each of the trees computing the node
   above again. So its cache has to keep the frame for all of them, which its consumers' request
   patterns alone would not have it do (Plan::requestedAgain). As long as they do, a tree computing
   the node above only once requests such a source as well, or it would be computed a second time
   there: neither fusableInto nor sharedConsumerEdges nor readOnlyBy accepts it then.

   What a tree computes again is bounded by maxRecomputed. The node that would pass the bound
   makes the nearest recomputed node above it an external in a new walk, at every frame of it. As
   a frame of its own that node is computed once, with everything below it (Plan::overBudget).

   A reader of the properties alone (read false) has no rows computed for it. So what it would
   make of the source's rows, read whole or computed again, is left to the readers of its rows,
   also where an earlier walk found such a reader and has the source planned as read from the
   start. It clears recomputing, but not belowRecomputed: what is planned below it is still
   planned by every tree computing the node above again. */
Ref addInput(Plan &plan, VSNode *consumer, VSNode *source, int frame, bool readsWhole, const char *keptOut, bool read, const Recomputed *recomputing, bool belowRecomputed, const ReadOften &readOften) {
    /* A frame past the end of source is its last one, as a request for it would be: an input
       shorter than its consumer repeats its last frame, which a recomputed one does in the tree. */
    frame = source->clampFrameNumber(frame);
    belowRecomputed = belowRecomputed || recomputing;
    const bool consumerOnce = !belowRecomputed; /* the tree computes consumer once, not again beside other trees */
    /* Kept out below a node the tree computes again, the frame is requested by every tree that
       does. belowRecomputed, as captured here, is about the nodes above, whatever it and
       recomputing are set to further down. */
    const auto external = [&plan, source, frame, belowRecomputed](const char *reason) {
        if (belowRecomputed)
            plan.requestedAgain.push_back(source);
        return addExternal(plan, source, frame, reason);
    };
    if (!source->getFusable())
        return external("not_tiled");
    const VSTiledFilter *tiled = as<VSTiledFilter>(source->getFusable());
    if (tiled && tiled->wholeFrames)
        return external("whole_frames");
    const Rule *known = find(plan.rules, source, frame);
    if (!keptOut && known)
        keptOut = known->keptOut;
    const bool readFromStart = known && known->read;
    for (const Recomputed &node : plan.overBudget)
        if (!keptOut && node.node == source)
            keptOut = node.reason;
    if (!keptOut) {
        const int existing = findNode(plan, source, frame);
        if (existing >= 0) {
            PlanNode &node = plan.nodes[existing];
            /* Reached below a recomputed node after a consumer that isn't recomputed planned it,
               and what is below it, as rows only this tree computes. The trees computing that
               recomputed node again compute its rows too, though, and request what isn't cheap
               below as frames, which this tree would compute a second time. So it is planned anew:
               recomputed itself when it is cheap, and else a frame for every reader. */
            if (recomputing && read && !node.recomputing) {
                if (isCheap(node.desc))
                    rule(plan, source, frame).recompute = true;
                else
                    keepOut(plan, source, frame, "other_readers");
                plan.walkAgain = true;
                return Ref::entry(existing);
            }
            node.edges++;
            /* Planned for its properties alone, so nothing below it was planned to have rows. */
            if (read && !node.read && !readFromStart) {
                rule(plan, source, frame).read = true;
                plan.walkAgain = true;
            } else if (read && readsWhole) {
                addReader(plan, existing);
            }
            return Ref::entry(existing);
        }
    }

    if (!read) {
        recomputing = nullptr;
        readsWhole = false;
    }
    read = read || readFromStart;
    int &planned = read ? plan.planned : plan.propsOnly;
    size_t consumerEdges = 0;
    bool recomputed = false;
    const char *refusal = "other_readers";
    const bool cheap = isCheap(source->getFusable());
    if (!keptOut && planned >= maxTreeNodes)
        keptOut = "node_limit";
    /* One only giving properties computes no rows, whatever its filter costs. */
    if (!keptOut && recomputing && !cheap && read)
        keptOut = "other_readers";
    if (!keptOut && known && known->recompute) {
        if (source->framesTaken())
            keptOut = refusal;
        else
            recomputed = true;
    }
    const bool readOnce = std::find(plan.readOnce.begin(), plan.readOnce.end(), source) != plan.readOnce.end();
    /* One ask per walk, however many readers in the tree reach the source. */
    const bool counts = consumerOnce && !plan.explaining && !find(plan.externals, source, frame);
    if (!keptOut && !recomputed && !readOnce && !source->fusableInto(consumer, counts) && !(consumerEdges = source->sharedConsumerEdges(read && !cheap, counts))) {
        refusal = source->fusionRefusal();
        if (cheap && (!strcmp(refusal, "request_pattern") || !strcmp(refusal, "other_readers")) && !source->framesTaken() && !readOften())
            recomputed = true;
        else
            keptOut = refusal;
    }
    const Recomputed self = { source, frame, refusal };
    if (recomputed) {
        recomputing = &self;
        belowRecomputed = true; /* for what is planned below it */
    }
    /* Maps and nodes only giving properties compute nothing, so they don't count. */
    if (!keptOut && recomputing && tiled && read) {
        if (plan.recomputed < maxRecomputed) {
            plan.recomputed++;
        } else {
            /* Only the first one of a walk: with it out, the others may fit. */
            if (!plan.wentOverBudget)
                plan.overBudget.push_back(*recomputing);
            plan.wentOverBudget = true;
            plan.walkAgain = true;
            keptOut = recomputing->reason;
        }
    }
    if (!keptOut) {
        int index = -1;
        const VSFusableFilter *desc = source->getFusable();
        if (const VSPlaneMapFilter *planes = as<VSPlaneMapFilter>(desc)) {
            planned++;
            PlanNode planNode;
            planNode.node = source;
            planNode.desc = planes;
            planNode.frame = frame;
            addInputs(plan, planNode, planes->readsInput, std::vector<char>(planes->inputs.size(), readsWhole), read, recomputing, belowRecomputed);
            plan.nodes.push_back(std::move(planNode));
            index = static_cast<int>(plan.nodes.size()) - 1;
        } else if (const VSFrameMapFilter *map = as<VSFrameMapFilter>(desc)) {
            /* A frame map naming an input that does not exist is left to its own getFrame, which
               fails the frame saying so. */
            int mapped;
            const int input = mapFrame(map, frame, mapped);
            if (input >= 0) {
                planned++;
                PlanNode planNode;
                planNode.node = source;
                planNode.desc = map;
                planNode.frame = frame;
                planNode.inputs.push_back(addInput(plan, source, map->inputs[input], mapped, readsWhole, nullptr, read, recomputing, belowRecomputed, ReadOften{ false, map, source, frame, input, mapped }));
                plan.nodes.push_back(std::move(planNode));
                index = static_cast<int>(plan.nodes.size()) - 1;
            } else {
                keptOut = "bad_map";
            }
        } else if (!read) {
            index = addTiled(plan, source, frame, false, recomputing, belowRecomputed);
        } else if (readsWhole) {
            keptOut = "whole_plane";
        } else {
            index = addTiled(plan, source, frame, true, recomputing, belowRecomputed);
        }
        if (index >= 0) {
            PlanNode &node = plan.nodes[index];
            node.edges = 1;
            node.consumerEdges = consumerEdges;
            node.read = read;
            node.recomputed = recomputed;
            node.recomputing = recomputing != nullptr;
            return Ref::entry(index);
        }
    }
    return external(keptOut);
}

/* Plans the inputs of planNode, a tiled node or a plane map, at its frame.
     reads       Per input, whether planNode reads its rows.
     readsWhole  Per input, whether planNode reads it whole.
     read        Whether anything reads the rows of planNode itself. If not, nothing below it is
                 read either.
     requested   When given, per input, why it is requested as a frame whenever its rows are read
                 (VSTiledFilter::requested), or null. An input only giving properties stays free
                 to join.
   recomputing and belowRecomputed are those of addInput. */
void addInputs(Plan &plan, PlanNode &planNode, const std::vector<char> &reads, const std::vector<char> &readsWhole, bool read, const Recomputed *recomputing, bool belowRecomputed, const std::vector<const char *> *requested) {
    const std::vector<VSNode *> &inputs = planNode.desc->inputs;
    VSNode *node = planNode.node;
    const int n = planNode.frame;
    const size_t numInputs = inputs.size();

    /* A node making whole frames reads every input whole, which only a frame holds. */
    const VSTiledFilter *filter = as<VSTiledFilter>(planNode.desc);
    const char *const keptOutAll = filter && filter->wholeFrames ? "whole_frames" : fusionEnabled() ? nullptr : "fusion_disabled";

    /* Frame n of a node with readsNext reads frames n and n + 1 of input 0, so input 0's frame n
       is read by the node's frames n - 1 and n. When two frames next to each other are never both
       requested from the node, only one of those is, and as long as nothing else reads input 0,
       each of its frames is read once. Not when other trees compute the node again, though. They
       request what isn't cheap below it as frames (addInput), and so must a tree that computes
       the node once. */
    if (filter && filter->readsNext && !recomputing && !belowRecomputed && node->framesReadApart() && inputs[0]->readOnlyBy(node, inputs[1], !plan.explaining))
        plan.readOnce.push_back(inputs[0]);

    /* An input shorter than the node shows its last frame to every frame of the node from there
       on. That frame is read often (ReadOften) when those are more than two. */
    const int numFrames = node->getVideoInfo().numFrames;
    planNode.inputs.reserve(numInputs);
    for (size_t i = 0; i < numInputs; i++) {
        const char *keptOut = keptOutAll;
        if (!keptOut && requested && read && reads[i])
            keptOut = (*requested)[i];
        const int length = inputs[i]->getVideoInfo().numFrames;
        const bool readOften = n >= length - 1 && numFrames - length >= 2;
        planNode.inputs.push_back(addInput(plan, node, inputs[i], n, readsWhole[i] != 0, keptOut, read && reads[i], recomputing, belowRecomputed, ReadOften{ readOften }));
    }
}

/* Plans frame n of node, a tiled node, and what it reads, and returns its plan index. read is
   false when nothing reads its rows. recomputing and belowRecomputed are those of addInput: the
   nearest recomputed node above, which has the other trees compute this node's rows as well, and
   whether there is one anywhere above. */
int addTiled(Plan &plan, VSNode *node, int n, bool read, const Recomputed *recomputing, bool belowRecomputed) {
    (read ? plan.planned : plan.propsOnly)++;
    const VSTiledFilter *filter = as<VSTiledFilter>(node->getFusable());
    PlanNode planNode;
    planNode.node = node;
    planNode.desc = node->getFusable();
    planNode.frame = n;
    addInputs(plan, planNode, filter->readsInput, filter->readsWhole, read, recomputing, belowRecomputed, &filter->requested);
    plan.nodes.push_back(std::move(planNode));
    return static_cast<int>(plan.nodes.size()) - 1;
}

/* The input that node takes its plane `plane` from as it is, with plane set to which plane of
   that input it is: a frame map's one input, the input and plane a plane map takes it from, or
   the input a tiled node passes it through from. Null for a tiled node processing the plane,
   which makes it itself. */
const Ref *handsOn(const PlanNode &node, int &plane) {
    if (as<VSFrameMapFilter>(node.desc))
        return &node.inputs[0];
    if (const VSPlaneMapFilter *planes = as<VSPlaneMapFilter>(node.desc)) {
        const Ref *input = &node.inputs[planes->planeInput[plane]];
        plane = planes->planeSource[plane];
        return input;
    }
    const VSTiledFilter *filter = as<VSTiledFilter>(node.desc);
    if (!(filter->passthroughPlanes & (1 << plane)))
        return nullptr;
    return &node.inputs[filter->passthroughInput[plane]];
}

/* Per plan node and plane of it, the planes of the root it is made for, a bit each. */
typedef std::vector<std::array<uint8_t, 3>> ProducedFor;

/* Sets bit in producedFor for every tiled node, and plane of it, that plane `plane` of plan node
   index is made from. Those are the ones resolve() makes producers for. When stop is given, goes
   no further down from a node marked in it. */
void markProduced(const Plan &plan, int index, int plane, uint8_t bit, ProducedFor &producedFor, const std::vector<char> *stop) {
    const PlanNode &node = plan.nodes[index];
    if (const Ref *input = handsOn(node, plane)) {
        if (!input->isExternal())
            markProduced(plan, input->index(), plane, bit, producedFor, stop);
        return;
    }
    if (producedFor[index][plane] & bit)
        return;
    producedFor[index][plane] |= bit;
    if (stop && (*stop)[index])
        return;
    const VSTiledFilter *filter = as<VSTiledFilter>(node.desc);
    for (size_t i = 0; i < node.inputs.size(); i++)
        if (!node.inputs[i].isExternal() && filter->windows[i][plane].plane >= 0)
            markProduced(plan, node.inputs[i].index(), filter->windows[i][plane].plane, bit, producedFor, stop);
}

/* ProducedFor for the whole plan: every plane of the root followed down with a bit of its own
   (markProduced). */
ProducedFor producedFor(const Plan &plan, const std::vector<char> *stop) {
    const int root = static_cast<int>(plan.nodes.size()) - 1;
    ProducedFor result(plan.nodes.size(), std::array<uint8_t, 3>{});
    for (int p = 0; p < plan.nodes[root].node->getVideoInfo().format.numPlanes; p++)
        markProduced(plan, root, p, static_cast<uint8_t>(1 << p), result, stop);
    return result;
}

/* Whether one of a node's planes is made for more than one plane of the root. */
bool forSeveral(const std::array<uint8_t, 3> &planes) {
    for (uint8_t rootPlanes : planes)
        if (rootPlanes & (rootPlanes - 1))
            return true;
    return false;
}

/* Keeps out of the next walk the nodes with a plane that more than one plane of the root is made
   from, here called repeated, and says whether there are any. Only plane maps bring that about:
   without one, plane p of the root is made from plane p of everything. The planes of the root are
   produced one after the other, so a repeated node would compute that plane once for each of
   them, and write its rows as often. As an external it computes the plane once, into a frame.

   Not every repeated node is kept out. What is repeated below such a node leaves the tree with
   it, and may be repeated through it alone. So a node is only kept out when the ways to it that
   pass no other repeated node already make it repeated; any left over show in the next walk. The
   repeated node nearest the root always qualifies, as nothing repeated reads it. */
bool listRepeated(Plan &plan) {
    bool planeMaps = false;
    for (const PlanNode &node : plan.nodes)
        planeMaps = planeMaps || node.desc->kind == VSFusableFilter::Kind::PlaneMap;
    if (!planeMaps)
        return false;
    const ProducedFor all = producedFor(plan, nullptr);
    std::vector<char> repeated(plan.nodes.size(), 0);
    bool any = false;
    for (size_t i = 0; i < plan.nodes.size(); i++)
        any = (repeated[i] = forSeveral(all[i])) || any;
    if (!any)
        return false;
    const ProducedFor direct = producedFor(plan, &repeated);
    for (size_t i = 0; i < plan.nodes.size(); i++)
        if (repeated[i] && forSeveral(direct[i]))
            keepOut(plan, plan.nodes[i].node, plan.nodes[i].frame, "repeated_plane");
    return true;
}

/* Where the rows of a plane come from: a producer of the plane's run, or an external frame, and
   which plane of it they are, -1 when a window reads none. */
struct Source {
    Ref from;
    int plane;

    bool none() const {
        return plane < 0;
    }
};

/* What a plan node holds while one frame is made, from its beginFrame on. */
struct NodeRun {
    /* The format and size of the node's frame, which a node making whole frames may choose in its
       beginFrame; the node's own video info for every other. */
    VSVideoInfo info = {};
    std::unique_ptr<VSMap> props; /* its output properties when it has a beginFrame */
    const VSMap *result = nullptr; /* its output properties: props, or its first input's */
    void *frameState = nullptr;
    bool begun = false;
};

/* What making one frame of a plan holds beside the plan: the external frames, which it releases,
   and what every node's beginFrame made of its own. */
struct FrameRun {
    std::vector<const VSFrame *> frames; /* per external */
    std::vector<VSVideoInfo> infos; /* their video infos */
    std::vector<NodeRun> nodes; /* per plan node */

    FrameRun() = default;
    FrameRun(const FrameRun &) = delete;
    FrameRun &operator=(const FrameRun &) = delete;

    ~FrameRun() {
        for (const VSFrame *frame : frames)
            if (frame)
                const_cast<VSFrame *>(frame)->release();
    }
};

/* A node producing one plane, and where its rows go. */
struct Producer {
    int planIndex = 0;
    const VSTiledFilter *filter = nullptr; /* the plan node's */
    int plane = 0; /* of the node, which plane maps can make another than the output's */
    int width = 0; /* of that plane */
    int height = 0;
    /* Its inputs, the windows they are read through and, once placed, their buffers: entries
       first to first + count - 1 of the run's inputs, windows and src, which all the producers of
       the run share. */
    size_t first = 0;
    size_t count = 0;
    VSTileBuffer dst = {};
    size_t offset = 0; /* of its ring in the frame's ring memory */
    int ringRows = 0;
    size_t counted = 0; /* the bytes of its ring that count against the budget, see layoutRings */
    /* Where its readers work, which sizes its ring (see ringRows and measureReaders). lead and
       back are in its own rows and relative to the band the root works on.
         readers     How many producers of the run read it.
         lead        How far past the end of that band its readers have it produced.
         back        Where the rows its readers still need begin, from the start of that band, with
                     every reader as far back as it can be.
         halo        The most rows any one of its readers reads around its own.
         full        Whether some reader asks for it from the first band to its last row. One that
                     reads a part of it stops before that or starts later, and leaves it standing
                     still unless another reader moves it on.
         low         The furthest back it can be, from the start of that band: where its full
                     readers keep it, or without any the first row a reader still needs.
         start       The first row any of them needs, which is where it starts producing.
         alpha       How many of its rows a row of top's takes: the rates of the windows it is
                     read through, multiplied.
         fractional  One of those rates isn't a whole number, which leaves a row of rounding at
                     either end.
         mixed       Two readers read it at different alphas, which no ring smaller than the
                     plane serves, or its alpha doesn't fit in alphaNum and alphaDen. */
    int readers = 0;
    double lead = 0;
    double back = 0;
    int halo = 0;
    bool full = false;
    double low = 0;
    int start = 0;
    double alpha = 1;
    int64_t alphaNum = 1; /* alpha as a fraction in lowest terms, which is what readers are compared by */
    int64_t alphaDen = 1;
    bool fractional = false;
    bool mixed = false;
    /* The most rows one process call writes: the band, or when alpha is less than 1 its share of
       a band, alpha * band rounded up. Its inputs' rings hold what a call that size reads. A
       reader working ahead by its halo can want more rows than that at once, which are then
       written in several calls (produce). */
    int chunk = 0;
    /* What its ring holds beyond alpha * band + lead - back. That many rows would do if its
       readers stood exactly at their modelled positions and each call wrote exactly its share,
       but both come in whole rows (ringRows).
         positionExcess  How far readers stopping at whole rows drive it past alpha * band + lead.
                         Every window rounds the last row up, and the rate below carries that on.
         backFloor       Whether a window rounds the first row a reader still needs down.
         callExcess      The most one call of a reader reads beyond its share. A call writes a
                         whole number of rows (chunk), one more than a share that isn't whole,
                         which a window's rate makes several of this producer's. */
    double positionExcess = 0;
    bool backFloor = false;
    int callExcess = 0;
    int done = 0; /* rows written so far, from start */
};

/* One plane of the root's frame as it is laid out and produced: the producers it takes and how
   they read each other. */
struct PlaneRun {
    const Plan *plan = nullptr;
    FrameRun *frame = nullptr; /* the frame being made, null when the plane is only laid out */
    std::vector<Producer> producers;
    /* Every producer's inputs, windows and input buffers (see Producer::first). They share a few
       vectors per plane rather than having three for every producer, as every frame lays its
       planes out twice. */
    std::vector<Source> inputs;
    std::vector<const TileWindow *> windows;
    std::vector<VSTileBuffer> src;
    std::vector<std::array<int, 3>> producerOf; /* per plan node and plane of it, its producer or -1 */
    int plane = 0;
    int width = 0;
    int height = 0;
    int band = 0;
    size_t counted = 0; /* the bytes of all its rings that count against the budget, see layoutRings */
    int mixedRate = -1; /* a plan node with a producer that is mixed, see Producer::mixed */
#ifdef VS_TILED_VERIFY
    std::string verifyError; /* see verifyWindows */
#endif

    /* Empties the run for another plane, keeping the room its vectors have: every frame lays its
       planes out twice, and a thread makes one frame after another. */
    void reset() {
        plan = nullptr;
        frame = nullptr;
        producers.clear();
        inputs.clear();
        windows.clear();
        src.clear();
        producerOf.clear();
        plane = 0;
        width = 0;
        height = 0;
        band = 0;
        counted = 0;
        mixedRate = -1;
#ifdef VS_TILED_VERIFY
        verifyError.clear();
#endif
    }

    const Source &input(const Producer &producer, size_t j) const {
        return inputs[producer.first + j];
    }

    const TileWindow &window(const Producer &producer, size_t j) const {
        return *windows[producer.first + j];
    }
};

/* Where plane `plane` of plan node index comes from: its producer, made along with those of its
   inputs, or the external frame and plane it is passed through from. A producer has the size of
   its node's plane, which is constant for every node in a tree. Only top, the root's producer,
   is sized by the run instead, as a root making whole frames has no constant size. */
Source resolve(PlaneRun &run, int index, int plane) {
    const PlanNode &node = run.plan->nodes[index];
    if (const Ref *input = handsOn(node, plane))
        return input->isExternal() ? Source{ *input, plane } : resolve(run, input->index(), plane);

    /* A node several consumers in the tree read has one producer, which they all read. */
    if (run.producerOf.empty())
        run.producerOf.assign(run.plan->nodes.size(), { -1, -1, -1 });
    if (run.producerOf[index][plane] >= 0)
        return { Ref::entry(run.producerOf[index][plane]), plane };
    const VSTiledFilter *filter = as<VSTiledFilter>(node.desc);
    Producer producer;
    producer.planIndex = index;
    producer.filter = filter;
    producer.plane = plane;
    if (index == static_cast<int>(run.plan->nodes.size()) - 1) {
        producer.width = run.width;
        producer.height = run.height;
    } else {
        const VSVideoInfo &vi = filter->vi;
        producer.width = vi.width >> (plane ? vi.format.subSamplingW : 0);
        producer.height = vi.height >> (plane ? vi.format.subSamplingH : 0);
    }
    /* Its entries are taken before its inputs' producers take theirs, which keeps them together. */
    producer.first = run.inputs.size();
    producer.count = node.inputs.size();
    run.inputs.resize(producer.first + producer.count, Source{ Ref::entry(0), -1 });
    run.windows.resize(producer.first + producer.count);
    for (size_t i = 0; i < node.inputs.size(); i++) {
        const Ref input = node.inputs[i];
        const TileWindow &window = filter->windows[i][plane];
        /* An input read through another plane is always an external when the node's rows are
           read, addInputs requesting it as a frame; a fused input is read through its plane of the
           same number. */
        assert(window.plane < 0 || input.isExternal() || window.plane == plane);
        run.windows[producer.first + i] = &window;
        Source source = { input, -1 };
        if (window.plane >= 0)
            source = input.isExternal() ? Source{ input, window.plane } : resolve(run, input.index(), window.plane);
        run.inputs[producer.first + i] = source;
    }
    run.producers.push_back(producer);
    run.producerOf[index][plane] = static_cast<int>(run.producers.size()) - 1;
    return { Ref::entry(run.producerOf[index][plane]), plane };
}

/* Sets run up for plane `plane` of the root's frame, which has the format and size of vi, and
   resolves where that plane comes from. */
Source resolvePlane(PlaneRun &run, const Plan &plan, const VSVideoInfo &vi, int plane) {
    run.plan = &plan;
    run.plane = plane;
    run.width = vi.width >> (plane ? vi.format.subSamplingW : 0);
    run.height = vi.height >> (plane ? vi.format.subSamplingH : 0);
    size_t inputs = 0;
    for (const PlanNode &node : plan.nodes)
        inputs += node.inputs.size();
    run.producers.reserve(plan.nodes.size());
    run.inputs.reserve(inputs);
    run.windows.reserve(inputs);
    return resolve(run, static_cast<int>(plan.nodes.size()) - 1, plane);
}

/* a / b rounded towards minus infinity and towards plus infinity, for b > 0. */
int64_t floorDiv(int64_t a, int64_t b) {
    return a >= 0 ? a / b : -((-a + b - 1) / b);
}

int64_t ceilDiv(int64_t a, int64_t b) {
    return -floorDiv(-a, b);
}

/* Whether input j of producer is a producer of the run, which only an input it reads rows of from
   inside the tree is. */
bool fusedInput(const PlaneRun &run, const Producer &producer, size_t j) {
    const Source &input = run.input(producer, j);
    return !input.none() && !input.from.isExternal();
}

/* Whether producer i is ever called: top is, and any other when a reader wants some of its rows.
   One whose rows are all cropped off starts past its last row and never has its own inputs
   produced, so it doesn't count as a reader of them. Its start is settled once measureReaders has
   been through its readers. */
bool isCalled(const PlaneRun &run, size_t i, int top) {
    const Producer &producer = run.producers[i];
    return static_cast<int>(i) == top || (producer.readers && producer.start < producer.height);
}

/* Works out where the readers of every producer work, as Producer::lead, back, start and alpha
   describe it. top, which writes the frame, works on the root's band itself and starts at its
   first row. A window maps that into the input's rows: a reader working on its rows [a, b) has
   its input produced up to ceil(b * rate) + offset + haloBottom and still needs the rows from
   floor(a * rate) + offset - haloTop on.

   A reader isn't always as far ahead as its lead. That is where its own reader furthest ahead
   has it, but one that only reads a part of it, behind a crop say, stops asking when it has the
   rows it wants, or doesn't ask before the band gets to them. The reader is then as far back as
   its low, while others may have moved the input on all the same. So the rows an input is
   produced up to follow from the leads and the ones still needed from the lows.

   One pass from the end of run.producers suffices, as a producer comes after everything it reads
   there: every reader's own place is settled before the reader is used. */
void measureReaders(PlaneRun &run, int top) {
    run.mixedRate = -1;
    for (Producer &producer : run.producers) {
        producer.readers = 0;
        producer.lead = 0;
        producer.back = 0;
        producer.halo = 0;
        producer.full = false;
        producer.low = 0;
        producer.start = 0;
        producer.alpha = 1;
        producer.alphaNum = 1;
        producer.alphaDen = 1;
        producer.fractional = false;
        producer.mixed = false;
    }
    run.producers[top].full = true;
    for (size_t i = run.producers.size(); i-- > 0;) {
        Producer &reader = run.producers[i];
        if (!isCalled(run, i, top))
            continue;
        if (!reader.full)
            reader.low = reader.back;
        for (size_t j = 0; j < reader.count; j++) {
            if (!fusedInput(run, reader, j))
                continue;
            const TileWindow &window = run.window(reader, j);
            Producer &input = run.producers[run.input(reader, j).from.index()];
            const double rate = static_cast<double>(window.rateNum) / window.rateDen;
            /* Rates like 64887 / 65536 multiply up to a fraction that doesn't fit after a few
               filters in a row. The input is mixed then, which makes it an external (planTree),
               and its own tree starts at an alpha of 1 again. */
            constexpr int64_t most = std::numeric_limits<int64_t>::max();
            const bool fits = reader.alphaNum <= most / window.rateNum && reader.alphaDen <= most / window.rateDen;
            int64_t alphaNum = fits ? reader.alphaNum * window.rateNum : 1;
            int64_t alphaDen = fits ? reader.alphaDen * window.rateDen : 1;
            const int64_t divisor = std::gcd(alphaNum, alphaDen);
            alphaNum /= divisor;
            alphaDen /= divisor;
            const double alpha = static_cast<double>(alphaNum) / static_cast<double>(alphaDen);
            const double lead = reader.lead * rate + window.offset + window.haloBottom;
            /* Rounding the first row down takes up to this much more. */
            const double rounding = (window.rateDen - 1.0) / window.rateDen;
            const double back = reader.low * rate + window.offset - window.haloTop - rounding;
            if (reader.full && window.offset >= 0 && ceilDiv(static_cast<int64_t>(reader.height) * window.rateNum, window.rateDen) + window.offset >= input.height) {
                const double low = reader.low * rate + window.offset + window.haloBottom;
                input.low = input.full ? std::max(input.low, low) : low;
                input.full = true;
            }
            const int64_t first = floorDiv(static_cast<int64_t>(reader.start) * window.rateNum, window.rateDen) + window.offset - window.haloTop;
            const int start = static_cast<int>(std::clamp<int64_t>(first, 0, input.height));
            const bool fractional = reader.fractional || window.rateDen > 1;
            if (!input.mixed && (!fits || (input.readers && (alphaNum != input.alphaNum || alphaDen != input.alphaDen)))) {
                input.mixed = true;
                if (run.mixedRate < 0)
                    run.mixedRate = input.planIndex;
            }
            input.lead = input.readers ? std::max(input.lead, lead) : lead;
            input.back = input.readers ? std::min(input.back, back) : back;
            input.halo = std::max(input.halo, window.haloTop + window.haloBottom);
            input.start = input.readers ? std::min(input.start, start) : start;
            if (!input.readers || alpha > input.alpha) {
                input.alpha = alpha;
                input.alphaNum = alphaNum;
                input.alphaDen = alphaDen;
            }
            input.fractional = input.fractional || fractional;
            input.readers++;
        }
    }
}

/* The rows of a producer's ring, the whole plane when a ring would be no smaller.

   One reader works on a band of rows [a, b) at a time, which is alpha * band of the producer's.
   It has its input produced up to where its window maps b while it still needs the rows from
   where the window maps a. So it needs alpha * band + haloTop + haloBottom rows, wherever it is,
   as nothing else moves its input on.

   Several readers each have their own window. Once all of them work a band apart, the earliest
   row any of them needs is alpha * band + lead - back rows behind the furthest one produced,
   lead being the largest and back the smallest of theirs. Not at first, though. Each reader
   starts at the first row it needs, wherever it works later, while one ahead of it has had the
   producer run to alpha * band + lead. So the ring has to hold the rows from the producer's
   start, the first one produced, up to there.

   Readers at different alphas drift apart over the plane, so only the whole plane serves them.

   Readers stopping at whole rows and calls writing whole rows add some slack (see
   Producer::positionExcess): 2 rows for a fractional producer, a row of rounding at either end,
   unless how far its readers drive it ahead, or what one call of theirs reads, takes more.

   inUse asks for the rows in use at a time instead. With one reader that is the whole ring. Several
   can work far apart, such as on two clips stacked on top of each other, and the rows between them
   only wait. */
int ringRows(const Producer &producer, int band, bool inUse = false) {
    if (producer.mixed)
        return producer.height;
    const double slack = std::max({ producer.fractional ? 2.0 : 0.0, std::ceil(producer.positionExcess - 1e-9) + (producer.backFloor ? 1 : 0),
        static_cast<double>(producer.callExcess) });
    const double reach = producer.alpha * band + slack;
    double needed = reach + producer.halo;
    if (producer.readers > 1) {
        const double all = std::max(reach + producer.lead - producer.back, std::min<double>(producer.height, reach + producer.lead) - producer.start);
        needed = inUse ? std::min(all, needed * producer.readers) : all;
    }
    int64_t rows = 1;
    while (rows < needed && rows < producer.height)
        rows *= 2;
    return static_cast<int>(std::min<int64_t>(rows, producer.height));
}

/* Sets every producer's chunk from the run's band (see Producer::chunk). From the chunks it then
   sets the slack that whole calls, and readers stopping at whole rows, make each producer's ring
   need (see Producer::positionExcess). top has no excess to start with, as it stops exactly at
   the end of each band. One pass from the end suffices, as in measureReaders. */
void setChunks(PlaneRun &run, int top) {
    for (Producer &producer : run.producers) {
        producer.chunk = producer.alpha < 1 ? std::max(1, static_cast<int>(std::ceil(producer.alpha * run.band))) : run.band;
        producer.positionExcess = 0;
        producer.backFloor = false;
        producer.callExcess = 0;
    }
    for (size_t i = run.producers.size(); i-- > 0;) {
        const Producer &reader = run.producers[i];
        if (!isCalled(run, i, top))
            continue;
        const double beyond = std::max(0.0, reader.chunk - reader.alpha * run.band);
        for (size_t j = 0; j < reader.count; j++) {
            if (!fusedInput(run, reader, j))
                continue;
            const TileWindow &window = run.window(reader, j);
            Producer &input = run.producers[run.input(reader, j).from.index()];
            const double rate = static_cast<double>(window.rateNum) / window.rateDen;
            const bool rounds = window.rateDen > 1;
            input.positionExcess = std::max(input.positionExcess, reader.positionExcess * rate + (rounds ? (window.rateDen - 1.0) / window.rateDen : 0));
            input.backFloor = input.backFloor || rounds;
            input.callExcess = std::max(input.callExcess, static_cast<int>(std::ceil(beyond * rate - 1e-9)) + (rounds ? 2 : 0));
        }
    }
}

/* Lays out the rings of every producer but top, which writes the frame, for a band of `band`
   rows. Returns the bytes they take, and leaves those that count against ringMemoryBudget() in
   run.counted.

   Rows that only wait (ringRows) don't count in a ring that takes more than half of the budget by
   itself, such as the whole plane for a clip stacked on top of a filtered version of itself. Such
   a ring hardly fits beside others, and passing through memory once costs its rows no more than a
   frame in its place would. With rings of 2 to 500 MiB trees ran up to 2x faster whole than cut
   there (9800X3D).

   They do count in smaller rings. A ring is written round and round, so all of it has to stay in
   the L3 for the rows to be found there, and many rings of a medium height push each other out.
   With waiting rows left out of those as well, 20 steps merging a clip with a filtered version of
   itself ran 3x slower at 4K float. Several rings of more than half the budget would do the same
   and be better cut at some of them, but that takes something like merging a clip with itself
   moved 32 rows ten times over, which ran 1.2-1.3x slower than at best. */
size_t layoutRings(PlaneRun &run, int top, int band) {
    run.band = band;
    run.counted = 0;
    setChunks(run, top);
    const size_t tall = ringMemoryBudget() / 2;
    size_t total = 0;
    for (size_t i = 0; i < run.producers.size(); i++) {
        if (static_cast<int>(i) == top)
            continue;
        Producer &producer = run.producers[i];
        producer.ringRows = ringRows(producer, band);
        producer.dst.mask = producer.ringRows == producer.height ? ~0u : static_cast<unsigned>(producer.ringRows - 1);
        producer.offset = total;
        const size_t stride = static_cast<size_t>(producer.dst.stride);
        const size_t bytes = static_cast<size_t>(producer.ringRows) * stride;
        total += (bytes + 63) & ~static_cast<size_t>(63);
        producer.counted = bytes > tall ? static_cast<size_t>(ringRows(producer, band, true)) * stride : bytes;
        run.counted += producer.counted;
    }
    return total;
}

/* Picks the band height and lays out the rings (layoutRings). Returns the bytes the rings take. */
size_t layoutPlane(PlaneRun &run, int top) {
    measureReaders(run, top);
    /* What the rings take for a row of top's, which is alpha rows of each. */
    double rowBytes = 0;
    bool fractional = false;
    for (size_t i = 0; i < run.producers.size(); i++) {
        if (static_cast<int>(i) == top)
            continue;
        Producer &producer = run.producers[i];
        producer.dst.stride = ringStride(producer.width, producer.filter->vi.format);
        rowBytes += static_cast<double>(producer.dst.stride) * producer.alpha;
        fractional = fractional || producer.fractional;
    }

    if (!rowBytes) {
        run.band = run.height;
        setChunks(run, top);
        return 0;
    }

    int halo = 0;
    for (const Producer &reader : run.producers)
        for (size_t j = 0; j < reader.count; j++)
            if (fusedInput(run, reader, j))
                halo = std::max(halo, run.window(reader, j).haloTop + run.window(reader, j).haloBottom);
    int band = bandFloor(halo);
    const size_t budget = bandBudget();
    /* Doubling a floor that isn't a power of two must stop short of maxBandRows too. */
    while (band * 2 <= maxBandRows && band * 2 * rowBytes <= static_cast<double>(budget))
        band *= 2;
    size_t total = layoutRings(run, top, band);

    /* The ring of a fractional producer has 2 rows for the rounding, and like every ring a power
       of two rows. With a low band much of that is room for a higher one, which takes fewer calls
       and hardly any more memory: a 3x3 filter on fields that are woven back gets a ring of 8 rows
       for a band of 2, which is one row of each field, and for a band of 8 as well.

       Other rings double with the band, though, so all of them together may only grow by an
       eighth, and not past the budget of a tree, which would be cut for it (planTree). Measured at
       8K float (9800X3D, 16 threads), 6 convolutions on fields and 3 on the frames ran 1.2x slower
       with rings of 4.7 MiB for a band of 8 than with 3.4 to 3.75 MiB for one of 2 or 4. */
    const size_t most = total + total / 8;
    while (fractional && band * 2 <= maxBandRows) {
        const size_t higher = layoutRings(run, top, band * 2);
        if (higher > most || run.counted > ringMemoryBudget())
            return layoutRings(run, top, band);
        total = higher;
        band *= 2;
    }
    return total;
}

/* The bytes of the tree's rings that count against the budget (layoutRings) as tiledGetFrame lays
   them out for a frame of the root's own format and size. That is the most of any one plane's
   rings, as the planes are produced one after the other in the same memory. largest is set to the
   plan node whose ring counts the most for that plane, the deepest of those that count as much, or
   -1 when the tree has no rings. mixed is set to a plan node whose rates rule out a ring
   (Producer::mixed), or -1 when there is none. A root whose format varies makes whole frames and
   has no rings. */
size_t ringMemory(const Plan &plan, int &largest, int &mixed) {
    const VSVideoInfo &vi = plan.nodes.back().node->getVideoInfo();
    size_t most = 0;
    largest = -1;
    mixed = -1;
    /* Kept by the thread from one call to the next, see PlaneRun::reset. */
    thread_local PlaneRun run;
    for (int p = 0; p < vi.format.numPlanes; p++) {
        run.reset();
        const Source source = resolvePlane(run, plan, vi, p);
        if (source.from.isExternal())
            continue;
        const int top = source.from.index();
        layoutPlane(run, top);
        if (mixed < 0)
            mixed = run.mixedRate;
        if (run.counted <= most)
            continue;
        most = run.counted;
        size_t ring = 0;
        for (size_t i = 0; i < run.producers.size(); i++) {
            const Producer &producer = run.producers[i];
            if (static_cast<int>(i) != top && producer.counted > ring) {
                ring = producer.counted;
                largest = producer.planIndex;
            }
        }
    }
    return most;
}

/* Plans frame n of root, a tiled node. A walk plans the tree from the root down (addTiled,
   addInput). What a walk can't tell while it is under way is checked when it is done, and each
   thing found makes a rule (Plan::rules) that a new walk follows:

   - A shared node short of its edges. A node several consumers read joins the tree once, every
     consumer reaching it adding an edge (addInput), which is only right when the tree holds all
     of its edges at that frame: a consumer outside the tree, or one reading another frame of it,
     would compute those rows again, where its cache computes them once. So a walk ends with the
     edges of every shared node counted, and a node short of its edges is an external in a new
     walk, which can leave others short in turn. Its reason is that other readers need it, unless
     a reader in the tree requested it as a frame already, for a reason of its own, which is then
     the node's. A cheap node short of its edges, which no reader in the tree requested as a
     frame, joins the new walk recomputed instead (see addInput).
   - A shared node first reached for its properties alone and then by a reader of its rows, which
     is planned as read from the start.
   - A shared node that a reader after the first needs whole (addReader), which is an external,
     as it is when that reader reaches it first.
   - A node with a plane that several planes of the root are made from, which is an external
     (listRepeated).

   Once a walk is otherwise final, the tree is laid out as tiledGetFrame lays it out, and two more
   things can make a rule:

   - A node read at different rates, whose readers drift apart over the plane, is an external,
     and so is one whose rate takes too many digits to tell (measureReaders).
   - When the rings take more than ringMemoryBudget(), the node whose ring counts the most is an
     external (layoutRings). Its own tree keeps to the budget in turn. Taking the deepest of rings
     as large keeps as much of a uniform chain as fits. Where one reader's halo raised the band of
     the plane, and with it every ring, that reader's input has the largest ring, and leaving it
     out takes the halo from the band.

   A new walk only follows from a new rule, so there are at most as many as the tree has nodes,
   and usually none. */
void planTree(Plan &plan, VSNode *root, int n) {
    for (;;) {
        plan.nodes.clear();
        plan.externals.clear();
        plan.planned = 0;
        plan.propsOnly = 0;
        plan.recomputed = 0;
        plan.walkAgain = false;
        plan.requestedAgain.clear();
        plan.wentOverBudget = false;
        plan.readOnce.clear();
        plan.nodes[addTiled(plan, root, n, true, nullptr, false)].read = true;
        bool again = plan.walkAgain;
        for (const PlanNode &node : plan.nodes) {
            if (node.consumerEdges && node.edges != node.consumerEdges) {
                /* A cheap node no reader requested as a frame joins the next walk recomputed,
                   unless more than one edge outside the tree reads it, each of which may have a
                   tree of its own compute it once more, or a consumer takes its frames whole
                   anyway. */
                const External *requested = find(plan.externals, node.node, node.frame);
                if (!requested && isCheap(node.desc) && node.consumerEdges - node.edges <= 1 && !node.node->framesTaken())
                    rule(plan, node.node, node.frame).recompute = true;
                else
                    keepOut(plan, node.node, node.frame, requested ? requested->reason : "other_readers");
                again = true;
            }
        }
        if (again || listRepeated(plan))
            continue;
        int largest, mixed;
        const size_t bytes = ringMemory(plan, largest, mixed);
        if (mixed >= 0) {
            keepOut(plan, plan.nodes[mixed].node, plan.nodes[mixed].frame, "rate");
            continue;
        }
        if (bytes <= ringMemoryBudget() || largest < 0)
            return;
        keepOut(plan, plan.nodes[largest].node, plan.nodes[largest].frame, "ring_limit");
    }
}

/* Gives every producer of the run the buffer it writes: top the plane of dst, the others their
   rings in rings. Then gives every input the buffer it is read from: its producer's, the plane
   of an external frame, or a null ptr when no rows of it are read. */
void placePlane(PlaneRun &run, int top, uint8_t *rings, VSFrame *dst) {
    for (size_t i = 0; i < run.producers.size(); i++) {
        Producer &producer = run.producers[i];
        if (static_cast<int>(i) == top)
            producer.dst = { dst->getWritePtr(run.plane), dst->getStride(run.plane), ~0u };
        else
            producer.dst.ptr = rings + producer.offset;
        producer.done = producer.start;
    }
    run.src.resize(run.inputs.size());
    for (const Producer &producer : run.producers) {
        for (size_t j = 0; j < producer.count; j++) {
            const Source &input = run.input(producer, j);
            VSTileBuffer &buffer = run.src[producer.first + j];
            if (input.none()) {
                buffer = { nullptr, 0, ~0u };
            } else if (input.from.isExternal()) {
                /* An input of a node making whole frames can have fewer planes than its output. */
                const VSFrame *frame = run.frame->frames[input.from.slot()];
                if (input.plane < frame->getVideoFormat()->numPlanes)
                    buffer = { const_cast<uint8_t *>(frame->getReadPtr(input.plane)), frame->getStride(input.plane), ~0u };
                else
                    buffer = { nullptr, 0, ~0u };
            } else {
                buffer = run.producers[input.from.index()].dst;
            }
        }
    }
}

#ifdef VS_TILED_VERIFY
/* Built with VS_TILED_VERIFY, every process call first checks that each input produced in the tree
   holds the rows its window maps the rows written to, as far as the input has them: produced, and
   not yet overwritten in its ring. The first rows found missing fail the frame, which makes a test
   run of such a build find any ring sized too small, or any input not produced far enough. */
void verifyWindows(PlaneRun &run, const Producer &producer, int end) {
    if (!run.verifyError.empty())
        return;
    for (size_t i = 0; i < producer.count; i++) {
        if (!fusedInput(run, producer, i))
            continue;
        const TileWindow &window = run.window(producer, i);
        const Producer &input = run.producers[run.input(producer, i).from.index()];
        const int64_t first = std::max<int64_t>(floorDiv(static_cast<int64_t>(producer.done) * window.rateNum, window.rateDen) + window.offset - window.haloTop, 0);
        const int64_t last = std::min<int64_t>(ceilDiv(static_cast<int64_t>(end) * window.rateNum, window.rateDen) + window.offset + window.haloBottom, input.height);
        const int64_t kept = std::max<int64_t>(input.start, static_cast<int64_t>(input.done) - input.ringRows);
        if (first < last && (first < kept || last > input.done))
            run.verifyError = run.plan->nodes[producer.planIndex].node->getName() + " writing rows [" + std::to_string(producer.done) + ", " + std::to_string(end) + ") of plane " +
                std::to_string(producer.plane) + " reads rows [" + std::to_string(first) + ", " + std::to_string(last) + ") of " + run.plan->nodes[input.planIndex].node->getName() +
                ", whose ring holds [" + std::to_string(kept) + ", " + std::to_string(input.done) + ")";
    }
}
#endif

/* Has producer index write its rows up to row `rows`, a chunk at a time. Before each call its
   fused inputs are produced just far enough ahead: up to where their windows map the end of the
   chunk, as far as they have rows. */
void produce(PlaneRun &run, int index, int rows) {
    Producer &producer = run.producers[index];
    NodeRun &node = run.frame->nodes[producer.planIndex];
    const VSTiledFilter *filter = producer.filter;
    while (producer.done < rows) {
        int end = std::min(rows, producer.done + producer.chunk);
        for (size_t i = 0; i < producer.count; i++) {
            if (!fusedInput(run, producer, i))
                continue;
            const TileWindow &window = run.window(producer, i);
            const int input = run.input(producer, i).from.index();
            const int64_t needed = ceilDiv(static_cast<int64_t>(end) * window.rateNum, window.rateDen) + window.offset + window.haloBottom;
            produce(run, input, static_cast<int>(std::clamp<int64_t>(needed, 0, run.producers[input].height)));
        }
#ifdef VS_TILED_VERIFY
        verifyWindows(run, producer, end);
#endif
        VSTileRegion region = { producer.plane, producer.width, producer.height, producer.done, end, &node.info.format };
        VS_LOCK_BOUNDARY("a tiled filter's process");
        filter->process(&region, run.src.data() + producer.first, &producer.dst, node.frameState, filter->instanceData);
        producer.done = end;
    }
}

/* Runs the beginFrame of desc, which has one, for frame n of node. Returns whether beginFrame
   succeeded, which makes the node's endFrame due. error is set, to a message after the node's
   name, when it failed and also when it succeeded but changed outputInfo where it may not: the
   frame fails either way. Only a tiled node may change outputInfo, and only its format where
   vi's varies and its size where vi's does, which makes it a node making whole frames. */
bool beginFrame(const VSFusableFilter *desc, VSNode *node, int n, const VSVideoInfo *const *inputInfo, VSVideoInfo *outputInfo, const VSMap *const *inputProps,
    VSMap *outputProps, void **frameState, std::string &error, VSCore *core, const VSAPI *vsapi) {
    char message[1024] = {};
    const VSVideoInfo before = *outputInfo;
    VS_LOCK_BOUNDARY("a tiled filter's or map's beginFrame");
    if (!desc->beginFrame(n, inputInfo, outputInfo, inputProps, outputProps, frameState, desc->instanceData, message, sizeof(message), core, vsapi)) {
        message[sizeof(message) - 1] = 0;
        error = node->getName() + ": " + (message[0] ? message : "beginFrame failed");
        return false;
    }
    const VSVideoInfo &vi = node->getVideoInfo();
    const bool tiled = desc->kind == VSFusableFilter::Kind::Tiled;
    const bool formatFree = tiled && vi.format.colorFamily == cfUndefined;
    const bool sizeFree = tiled && !vi.width;
    if ((!formatFree && !vsh::isSameVideoFormat(&outputInfo->format, &before.format)) || (!sizeFree && (outputInfo->width != before.width || outputInfo->height != before.height)) ||
        outputInfo->fpsNum != before.fpsNum || outputInfo->fpsDen != before.fpsDen || outputInfo->numFrames != before.numFrames)
        error = node->getName() + ": beginFrame changed outputInfo where it may not, only a tiled filter's format and size that vary may change";
    return true;
}

/* A frame's rings, from the core's allocator so that they count against its memory limit like
   any frame, and given back as soon as the frame is done. */
class RingMemory {
    vs::MemoryUse &memory;
public:
    uint8_t *const data;

    RingMemory(vs::MemoryUse &memory, size_t bytes) : memory(memory), data(bytes ? memory.allocate(bytes) : nullptr) {
    }

    RingMemory(const RingMemory &) = delete;
    RingMemory &operator=(const RingMemory &) = delete;

    ~RingMemory() {
        if (data)
            memory.deallocate(data);
    }
};

/* Checks the frame that a node making whole frames is about to make, with the format and size of
   info, against the frames of its inputs, which are all externals. Returns what is wrong with
   it, or an empty string. These are the checks creation makes for an output and inputs of
   constant format and size, made here for each frame where they vary. */
std::string checkWholeFrame(const VSTiledFilter *filter, const VSVideoInfo &info, const std::vector<Ref> &inputs, const std::vector<const VSFrame *> &frames) {
    const VSVideoFormat &format = info.format;
    if (format.colorFamily == cfUndefined || !VSCore::isValidVideoFormat(format))
        return "the output frame's format is undefined or invalid";
    if (info.width <= 0 || info.height <= 0 || info.width % (1 << format.subSamplingW) || info.height % (1 << format.subSamplingH))
        return "the output frame's size (" + std::to_string(info.width) + "x" + std::to_string(info.height) + ") is not a positive multiple of its format's subsampling";
    for (int p = 0; p < format.numPlanes; p++) {
        if (!(filter->passthroughPlanes & (1 << p)))
            continue;
        const int input = filter->passthroughInput[p];
        const VSFrame *frame = frames[inputs[input].slot()];
        const VSVideoFormat &inputFormat = *frame->getVideoFormat();
        const std::string which = "plane " + std::to_string(p) + " can't be passed through from input " + std::to_string(input);
        if (p >= inputFormat.numPlanes || frame->getWidth(p) != (info.width >> (p ? format.subSamplingW : 0)) || frame->getHeight(p) != (info.height >> (p ? format.subSamplingH : 0)))
            return which + ", whose frame has no plane " + std::to_string(p) + " of the output plane's size";
        /* The same rule newVideoFrame2 applies to sharing a plane. */
        if (inputFormat.sampleType != format.sampleType || inputFormat.bytesPerSample != format.bytesPerSample)
            return which + ", whose frame doesn't store its samples like the output";
    }
    return {};
}

/* The getFrame of every tiled node. First plans the tree and requests its externals. Once they
   have arrived, runs every node's beginFrame, produces the planes and runs every endFrame. See
   the top of the file. */
const VSFrame *VS_CC tiledGetFrame(int n, int activationReason, void *instanceData, void **frameData, VSFrameContext *frameCtx, VSCore *core, const VSAPI *vsapi) {
    VSNode *rootNode = frameCtx->key.first;
    assert(rootNode->getFusable() == static_cast<VSFusableFilter *>(instanceData));
    const VSTiledFilter *root = as<VSTiledFilter>(static_cast<VSFusableFilter *>(instanceData));

    if (activationReason == arInitial) {
        std::unique_ptr<Plan> plan(new Plan);
        planTree(*plan, rootNode, n);
        for (VSNode *node : plan->requestedAgain)
            node->requestedAgainByTrees();
        for (const External &external : plan->externals)
            vsapi->requestFrameFilter(external.frame, external.node, frameCtx);
        *frameData = plan.release();
        return nullptr;
    }

    std::unique_ptr<Plan> plan(static_cast<Plan *>(*frameData));
    *frameData = nullptr;
    if (activationReason != arAllFramesReady)
        return nullptr;

    FrameRun made;
    made.frames.reserve(plan->externals.size());
    made.infos.reserve(plan->externals.size());
    for (const External &external : plan->externals) {
        made.frames.push_back(vsapi->getFrameFilter(external.frame, external.node, frameCtx));
        made.infos.push_back(frameInfo(external.node->getVideoInfo(), made.frames.back()));
    }
    made.nodes.resize(plan->nodes.size());

    const int rootIndex = static_cast<int>(plan->nodes.size()) - 1;

    /* Every node begins, inputs first, so that the properties and video infos flow up the tree the
       way they would through real frames. All before the frame exists: a node making whole frames
       may choose its format and size there. */
    std::string error;
    std::vector<const VSMap *> inputProps;
    std::vector<const VSVideoInfo *> inputInfo;
    for (int i = 0; i <= rootIndex && error.empty(); i++) {
        const PlanNode &node = plan->nodes[i];
        NodeRun &state = made.nodes[i];
        inputProps.clear();
        inputInfo.clear();
        for (const Ref &input : node.inputs) {
            if (input.isExternal()) {
                inputProps.push_back(&made.frames[input.slot()]->getConstProperties());
                inputInfo.push_back(&made.infos[input.slot()]);
            } else {
                inputProps.push_back(made.nodes[input.index()].result);
                inputInfo.push_back(&made.nodes[input.index()].info);
            }
        }
        /* A plane map's format and size, where they vary, are those of the input its planes come
           from, as planeMapGetFrame makes them, which needn't be input 0. */
        const VSPlaneMapFilter *planes = as<VSPlaneMapFilter>(node.desc);
        state.info = frameGeometry(node.node->getVideoInfo(), *inputInfo[planes ? planes->planeInput[0] : 0]);
        state.result = inputProps[0];
        if (node.desc->beginFrame) {
            state.props.reset(new VSMap(inputProps[0], true));
            state.result = state.props.get();
            /* A map has no per frame state, see VSFilterBeginFrame. */
            void **frameState = node.desc->kind == VSFusableFilter::Kind::Tiled ? &state.frameState : nullptr;
            state.begun = beginFrame(node.desc, node.node, node.frame, inputInfo.data(), &state.info, inputProps.data(), state.props.get(), frameState, error, core, vsapi);
        } else {
            state.begun = true;
        }
    }

    const NodeRun &top = made.nodes[rootIndex];
    const VSVideoInfo &info = top.info;
    if (error.empty() && root->wholeFrames) {
        error = checkWholeFrame(root, info, plan->nodes[rootIndex].inputs, made.frames);
        if (!error.empty())
            error = rootNode->getName() + ": " + error;
    }

    /* Kept by the thread from one frame to the next, see PlaneRun::reset. */
    thread_local PlaneRun runs[3];
    for (PlaneRun &run : runs)
        run.reset();
    VSFrame *dst = nullptr;
    if (error.empty()) {
        /* Every plane is resolved before the frame exists, so that one coming unchanged from an
           external frame can be shared with it. */
        const int numPlanes = info.format.numPlanes;
        Source sources[3] = { { Ref::entry(0), -1 }, { Ref::entry(0), -1 }, { Ref::entry(0), -1 } };
        const VSFrame *planeSrc[3] = {};
        int planeIndex[3] = { 0, 1, 2 };
        for (int p = 0; p < numPlanes; p++) {
            runs[p].frame = &made;
            sources[p] = resolvePlane(runs[p], *plan, info, p);
            if (sources[p].from.isExternal()) {
                planeSrc[p] = made.frames[sources[p].from.slot()];
                planeIndex[p] = sources[p].plane;
            }
        }
        dst = new VSFrame(info.format, info.width, info.height, planeSrc, planeIndex, nullptr, core);
        dst->getProperties() = *top.result;

        size_t ringBytes = 0;
        for (int p = 0; p < numPlanes; p++)
            if (!sources[p].from.isExternal())
                ringBytes = std::max(ringBytes, layoutPlane(runs[p], sources[p].from.index()));

        RingMemory rings(*core->memory, ringBytes);
        if (ringBytes && !rings.data) {
            error = rootNode->getName() + ": could not allocate " + std::to_string(ringBytes) + " bytes of row buffers";
        } else {
            for (int p = 0; p < numPlanes; p++) {
                if (sources[p].from.isExternal())
                    continue;
                placePlane(runs[p], sources[p].from.index(), rings.data, dst);
                produce(runs[p], sources[p].from.index(), runs[p].height);
#ifdef VS_TILED_VERIFY
                if (error.empty() && !runs[p].verifyError.empty())
                    error = rootNode->getName() + ": VS_TILED_VERIFY: " + runs[p].verifyError;
#endif
            }
        }
    }

    for (size_t i = 0; i < plan->nodes.size(); i++) {
        const VSTiledFilter *filter = as<VSTiledFilter>(plan->nodes[i].desc);
        if (made.nodes[i].begun && filter && filter->endFrame) {
            VS_LOCK_BOUNDARY("a tiled filter's endFrame");
            filter->endFrame(made.nodes[i].frameState, filter->instanceData);
        }
    }

    /* With filter timing on, the time this call takes is the root's alone: the filters computing
       rows with it share its bands, rings and caches, so there is no telling their parts of it
       apart. The root records which filters they were instead, each once whatever planes and
       frames of it they computed. Maps compute nothing, and neither do nodes only run for their
       properties, or a producer none of whose rows were read, such as one a crop leaves out. */
    if (core->getNodeTiming() && error.empty()) {
        std::vector<VSNode *> members;
        for (const PlaneRun &run : runs) {
            for (const Producer &producer : run.producers) {
                VSNode *member = plan->nodes[producer.planIndex].node;
                if (producer.planIndex != rootIndex && producer.done > producer.start && std::find(members.begin(), members.end(), member) == members.end())
                    members.push_back(member);
            }
        }
        if (!members.empty())
            rootNode->addUnitMembers(members);
    }

    if (!error.empty()) {
        if (dst)
            dst->release();
        vsapi->setFilterError(error.c_str(), frameCtx);
        return nullptr;
    }

    return dst;
}

/* The free function of every node made here: the filter's own, then the description. */
void VS_CC fusableFree(void *instanceData, VSCore *core, const VSAPI *vsapi) {
    VSFusableFilter *desc = static_cast<VSFusableFilter *>(instanceData);
    if (desc->freeFunc)
        desc->freeFunc(desc->instanceData, core, vsapi);
    delete desc;
}

/* A frame map's frame when no tiled node takes it into its tree: the input frame it maps to, or a
   copy of it with the properties beginFrame sets. */
const VSFrame *VS_CC frameMapGetFrame(int n, int activationReason, void *instanceData, void **frameData, VSFrameContext *frameCtx, VSCore *core, const VSAPI *vsapi) {
    const VSFrameMapFilter *map = as<VSFrameMapFilter>(static_cast<VSFusableFilter *>(instanceData));

    if (activationReason == arInitial) {
        int frame;
        const int input = mapFrame(map, n, frame);
        if (input < 0) {
            vsapi->setFilterError((frameCtx->key.first->getName() + ": mapFrame named an input that does not exist for frame " + std::to_string(n)).c_str(), frameCtx);
            return nullptr;
        }
        frameData[0] = map->inputs[input];
        frameData[1] = reinterpret_cast<void *>(static_cast<intptr_t>(frame));
        vsapi->requestFrameFilter(frame, map->inputs[input], frameCtx);
        return nullptr;
    }

    if (activationReason != arAllFramesReady)
        return nullptr;

    VSNode *inputNode = static_cast<VSNode *>(frameData[0]);
    const VSFrame *src = vsapi->getFrameFilter(static_cast<int>(reinterpret_cast<intptr_t>(frameData[1])), inputNode, frameCtx);
    if (!map->beginFrame)
        return src;

    VSFrame *dst = new VSFrame(*src);
    const VSMap *inputProps[] = { &src->getConstProperties() };
    const VSVideoInfo srcInfo = frameInfo(inputNode->getVideoInfo(), src);
    const VSVideoInfo *inputInfo[] = { &srcInfo };
    VSVideoInfo info = frameGeometry(frameCtx->key.first->getVideoInfo(), srcInfo);
    std::string error;
    beginFrame(map, frameCtx->key.first, n, inputInfo, &info, inputProps, &dst->getProperties(), nullptr, error, core, vsapi);
    const_cast<VSFrame *>(src)->release();
    if (!error.empty()) {
        dst->release();
        vsapi->setFilterError(error.c_str(), frameCtx);
        return nullptr;
    }
    return dst;
}

/* A plane map's frame when no tiled node takes it into its tree: the input frames' planes, shared,
   with input 0's properties or what beginFrame makes of them. A plane map whose output varies
   gives every plane of one input's frame, and takes that frame's format and size. */
const VSFrame *VS_CC planeMapGetFrame(int n, int activationReason, void *instanceData, [[maybe_unused]] void **frameData, VSFrameContext *frameCtx, VSCore *core, const VSAPI *vsapi) {
    const VSPlaneMapFilter *planes = as<VSPlaneMapFilter>(static_cast<VSFusableFilter *>(instanceData));

    if (activationReason == arInitial) {
        for (VSNode *input : planes->inputs)
            vsapi->requestFrameFilter(n, input, frameCtx);
        return nullptr;
    }

    if (activationReason != arAllFramesReady)
        return nullptr;

    const size_t numInputs = planes->inputs.size();
    std::vector<const VSFrame *> frames;
    std::vector<const VSMap *> inputProps;
    std::vector<VSVideoInfo> infos;
    std::vector<const VSVideoInfo *> inputInfo;
    frames.reserve(numInputs);
    inputProps.reserve(numInputs);
    infos.reserve(numInputs);
    for (VSNode *input : planes->inputs) {
        frames.push_back(vsapi->getFrameFilter(n, input, frameCtx));
        inputProps.push_back(&frames.back()->getConstProperties());
        infos.push_back(frameInfo(input->getVideoInfo(), frames.back()));
    }
    for (const VSVideoInfo &input : infos)
        inputInfo.push_back(&input);

    VSVideoInfo info = frameGeometry(planes->vi, infos[planes->planeInput[0]]);
    const VSFrame *planeSrc[3] = {};
    for (int p = 0; p < info.format.numPlanes; p++)
        planeSrc[p] = frames[planes->planeInput[p]];
    VSFrame *dst = new VSFrame(info.format, info.width, info.height, planeSrc, planes->planeSource, frames[0], core);

    std::string error;
    if (planes->beginFrame)
        beginFrame(planes, frameCtx->key.first, n, inputInfo.data(), &info, inputProps.data(), &dst->getProperties(), nullptr, error, core, vsapi);
    for (const VSFrame *frame : frames)
        const_cast<VSFrame *>(frame)->release();
    if (!error.empty()) {
        dst->release();
        vsapi->setFilterError(error.c_str(), frameCtx);
        return nullptr;
    }
    return dst;
}

/* What a creation function fails with: the reason, after the filter's name, in errorMessage. */
class Failure {
    const char *name;
    std::string &errorMessage;
public:
    Failure(const char *name, std::string &errorMessage) : name(name), errorMessage(errorMessage) {
    }

    VSNode *operator()(const std::string &reason) const {
        errorMessage = std::string(name) + ": " + reason;
        return nullptr;
    }
};

/* The dependencies of a node whose frame n is made from frame n of every input. An input shorter
   than the output repeats its last frame, which is no longer strictly spatial. Such an input only
   joins a tree when it is cheap, computed again (see addInput). */
std::vector<VSFilterDependency> sameFrameDependencies(VSNode *const *inputs, int numInputs, const VSVideoInfo *vi) {
    std::vector<VSFilterDependency> deps(numInputs);
    for (int i = 0; i < numInputs; i++)
        deps[i] = { inputs[i], inputs[i]->getVideoInfo().numFrames >= vi->numFrames ? rpStrictSpatial : rpFrameReuseLastOnly };
    return deps;
}

/* Makes the node of a description that passed its checks; the node owns it from then on. */
VSNode *makeNode(const char *name, const VSVideoInfo *vi, VSFilterGetFrame getFrame, const VSFilterDependency *deps, int numDeps, bool gpu, std::unique_ptr<VSFusableFilter> desc,
    VSCore *core, std::string &errorMessage) {
    try {
        VSNode *node = new VSNode(name, vi, getFrame, fusableFree, fmParallel, deps, numDeps, desc.get(), gpu, desc.get(), core);
        desc.release();
        return node;
    } catch (VSException &e) {
        errorMessage = e.what();
        return nullptr;
    }
}

} // namespace

VSMap *explainTiledPlan(VSNode *node, int n) {
    if (!as<VSTiledFilter>(node->getFusable()))
        return nullptr;
    Plan plan;
    plan.explaining = true;
    planTree(plan, node, node->clampFrameNumber(n));

    const VSAPI &api = vs_internal_vsapi;
    VSMap *out = api.createMap();
    /* Every key is there, as a list, also when it has nothing in it. */
    api.mapSetEmpty(out, "nodes", ptVideoNode);
    api.mapSetEmpty(out, "frames", ptInt);
    api.mapSetEmpty(out, "props_only", ptInt);
    api.mapSetEmpty(out, "externals", ptVideoNode);
    api.mapSetEmpty(out, "external_frames", ptInt);
    api.mapSetEmpty(out, "reasons", ptData);
    api.mapSetEmpty(out, "bands", ptInt);
    api.mapSetEmpty(out, "ring_bytes", ptInt);
    for (const PlanNode &planNode : plan.nodes) {
        api.mapSetNode(out, "nodes", planNode.node, maAppend);
        api.mapSetInt(out, "frames", planNode.frame, maAppend);
        api.mapSetInt(out, "props_only", !planNode.read, maAppend);
    }
    for (const External &external : plan.externals) {
        api.mapSetNode(out, "externals", external.node, maAppend);
        api.mapSetInt(out, "external_frames", external.frame, maAppend);
        api.mapSetData(out, "reasons", external.reason, -1, dtUtf8, maAppend);
    }
    /* What tiledGetFrame lays out for each plane, which needs no frames: a plane passed through
       from an external frame has no band, and a band is never taller than the plane. A node whose
       format varies only learns its planes from a frame, and one whose size varies makes each of
       its planes whole, in one call at the size of each frame, which -1 says. */
    const VSVideoInfo &vi = node->getVideoInfo();
    for (int p = 0; p < vi.format.numPlanes; p++) {
        PlaneRun run;
        const Source source = resolvePlane(run, plan, vi, p);
        const size_t ringBytes = source.from.isExternal() ? 0 : layoutPlane(run, source.from.index());
        const int band = source.from.isExternal() ? 0 : !vi.width ? -1 : std::min(run.band, run.height);
        api.mapSetInt(out, "bands", band, maAppend);
        api.mapSetInt(out, "ring_bytes", static_cast<int64_t>(ringBytes), maAppend);
    }
    return out;
}

VSNode *createFusableFilterNode(const char *name, const VSTiledFilterDesc *desc, VSCore *core, std::string &errorMessage) {
    const Failure fail(name, errorMessage);

    const VSVideoInfo *vi = desc->vi;
    if (!vi || !VSCore::isValidVideoInfo(*vi))
        return fail("the output's VSVideoInfo is invalid");
    /* internalReadsNext is about input 1, so only a filter with two inputs can set it. */
    const int knownFlags = tfWholeFrames | internalCheapRows | (desc->numInputs == 2 ? internalReadsNext : 0);
    if (desc->flags & ~knownFlags)
        return fail("flags has bits no VSTiledFilterFlags value has");

    /* An output whose format or size varies only has them once a frame exists, which a node making
       whole frames waits for; until then it may have three planes. */
    const bool variableFormat = vi->format.colorFamily == cfUndefined;
    const bool wholeFrames = variableFormat || !vi->width || (desc->flags & tfWholeFrames);
    const int numPlanes = variableFormat ? 3 : vi->format.numPlanes;
    const int allPlanes = (1 << numPlanes) - 1;
    if (desc->passthroughPlanes & ~allPlanes)
        return fail("passthroughPlanes names a plane the output format does not have");
    if (!desc->process && desc->passthroughPlanes != allPlanes)
        return fail("process can only be NULL when every plane is passed through");
    if (desc->numInputs < 1 || !desc->inputs)
        return fail("a tiled filter needs at least one input");
    for (int p = 0; p < numPlanes; p++)
        if ((desc->passthroughPlanes & (1 << p)) && (desc->passthroughInput[p] < 0 || desc->passthroughInput[p] >= desc->numInputs))
            return fail("passthroughInput names an input that does not exist for plane " + std::to_string(p));

    for (int i = 0; i < desc->numInputs; i++) {
        VSNode *input = desc->inputs[i].node;
        const std::string which = "input " + std::to_string(i);
        if (!input || input->getNodeType() != mtVideo)
            return fail(which + " is not a video node");
        if (input->isGPUOutput())
            return fail(which + " is GPU resident, tiled filters run on the CPU");
        for (int p = 0; p < numPlanes; p++) {
            if (desc->passthroughPlanes & (1 << p))
                continue;
            const VSTileWindow &window = desc->inputs[i].windows[p];
            const std::string whose = "the window of " + which + " for plane " + std::to_string(p);
            if (window.plane < -1 || window.plane > 3)
                return fail(whose + " names no plane");
            if (window.rateNum < 0 || window.rateDen < 0 || !window.rateNum != !window.rateDen)
                return fail(whose + " has a rate that is not two positive numbers or two zeroes");
            if (window.haloTop < 0 || window.haloBottom < 0)
                return fail(whose + " has a negative halo");
        }
        /* Whole frames come in any format and size, so of a node making them only the planes passed
           through must fit the output's, which every frame is checked for (checkWholeFrame) and
           which can only be checked now when both clips are constant. */
        const VSVideoInfo &ivi = input->getVideoInfo();
        const bool constant = ivi.format.colorFamily != cfUndefined && ivi.width;
        if (wholeFrames && (!constant || variableFormat || !vi->width))
            continue;
        if (!wholeFrames && !constant)
            return fail(which + " must have a constant format and size");
        /* The planes read from this input are the ones its windows name and those passed through
           from it, which must also have the output plane's size. */
        for (int p = 0; p < numPlanes; p++) {
            const bool passed = (desc->passthroughPlanes & (1 << p)) != 0;
            if (!passed && !wholeFrames) {
                const int named = desc->inputs[i].windows[p].plane;
                const int q = named ? named - 1 : p;
                if (named >= 0 && q >= ivi.format.numPlanes)
                    return fail(which + " has no plane " + std::to_string(q) + ", which writing plane " + std::to_string(p) + " reads");
            }
            if (!passed || desc->passthroughInput[p] != i)
                continue;
            if (p >= ivi.format.numPlanes || (ivi.width >> (p ? ivi.format.subSamplingW : 0)) != (vi->width >> (p ? vi->format.subSamplingW : 0)) ||
                (ivi.height >> (p ? ivi.format.subSamplingH : 0)) != (vi->height >> (p ? vi->format.subSamplingH : 0)))
                return fail(which + " has no plane " + std::to_string(p) + " of the output plane's size, which the filter passes through from it");
            /* The same rule newVideoFrame2 applies to sharing a plane. */
            if (ivi.format.sampleType != vi->format.sampleType || ivi.format.bytesPerSample != vi->format.bytesPerSample)
                return fail("plane " + std::to_string(p) + " can only be passed through from " + which + " when it stores its samples like the output");
        }
    }

    std::unique_ptr<VSTiledFilter> filter(new VSTiledFilter);
    filter->vi = *vi;
    filter->inputs.reserve(desc->numInputs);
    for (int i = 0; i < desc->numInputs; i++)
        filter->inputs.push_back(desc->inputs[i].node);
    filter->windows.resize(desc->numInputs);
    filter->readsWhole.assign(desc->numInputs, wholeFrames);
    filter->readsInput.assign(desc->numInputs, 0);
    filter->requested.assign(desc->numInputs, nullptr);
    for (int i = 0; i < desc->numInputs; i++) {
        const VSVideoInfo &ivi = filter->inputs[i]->getVideoInfo();
        for (int p = 0; p < numPlanes; p++) {
            const VSTileWindow &given = desc->inputs[i].windows[p];
            if ((desc->passthroughPlanes & (1 << p)) || given.plane < 0)
                continue;
            TileWindow &window = filter->windows[i][p];
            window.plane = given.plane ? given.plane - 1 : p;
            filter->readsInput[i] = 1;
            /* A node making whole frames is handed every input whole, so of its windows only the
               planes are used. */
            if (wholeFrames)
                continue;
            window.offset = given.offset;
            if (given.rateNum) {
                const int divisor = std::gcd(given.rateNum, given.rateDen);
                window.rateNum = given.rateNum / divisor;
                window.rateDen = given.rateDen / divisor;
            }
            /* A halo reaching past the plane reads the whole plane, so clamping it to the height
               changes nothing but keeps the band and ring arithmetic far from overflowing. */
            const int height = ivi.height >> (window.plane ? ivi.format.subSamplingH : 0);
            window.haloTop = std::min(given.haloTop, height);
            window.haloBottom = std::min(given.haloBottom, height);
            if (!filter->requested[i] && window.plane != p)
                filter->requested[i] = "other_plane";
            const int64_t reach = ceilDiv(static_cast<int64_t>(bandFloor(window.haloTop + window.haloBottom)) * window.rateNum, window.rateDen);
            if (ringRows(static_cast<int>(std::min<int64_t>(reach, height)), window.haloTop, window.haloBottom, height) >= height)
                filter->readsWhole[i] = 1;
        }
    }
    filter->takesFrames.assign(desc->numInputs, 0);
    for (int i = 0; i < desc->numInputs; i++)
        filter->takesFrames[i] = wholeFrames || (filter->readsInput[i] && (filter->readsWhole[i] || filter->requested[i]));
    filter->passthroughPlanes = desc->passthroughPlanes;
    filter->wholeFrames = wholeFrames;
    filter->cheap = (desc->flags & internalCheapRows) != 0;
    filter->readsNext = (desc->flags & internalReadsNext) != 0;
    for (int p = 0; p < numPlanes; p++) {
        if (desc->passthroughPlanes & (1 << p)) {
            filter->passthroughInput[p] = desc->passthroughInput[p];
            filter->readsInput[desc->passthroughInput[p]] = 1;
        }
    }
    filter->beginFrame = desc->beginFrame;
    filter->process = desc->process;
    filter->endFrame = desc->endFrame;
    filter->freeFunc = desc->free;
    filter->instanceData = desc->instanceData;

    const std::vector<VSFilterDependency> deps = sameFrameDependencies(filter->inputs.data(), desc->numInputs, vi);
    return makeNode(name, vi, tiledGetFrame, deps.data(), desc->numInputs, false, std::move(filter), core, errorMessage);
}

VSNode *createFusableFilterNode(const char *name, const VSFrameMapFilterDesc *desc, VSCore *core, std::string &errorMessage) {
    const Failure fail(name, errorMessage);

    const VSVideoInfo *vi = desc->vi;
    if (!vi || !VSCore::isValidVideoInfo(*vi))
        return fail("the output's VSVideoInfo is invalid");
    if (desc->numInputs < 1 || !desc->inputs)
        return fail("a frame map needs at least one input");

    /* The output frames are the input frames, so the node is resident where they are, and a
       constant format or size it declares must be theirs. */
    bool gpu = false;
    for (int i = 0; i < desc->numInputs; i++) {
        VSNode *input = desc->inputs[i].source;
        const std::string which = "input " + std::to_string(i);
        if (!input || input->getNodeType() != mtVideo)
            return fail(which + " is not a video node");
        if (i == 0)
            gpu = input->isGPUOutput();
        else if (input->isGPUOutput() != gpu)
            return fail(which + " is not resident where input 0 is, all inputs must be on the CPU or all on the GPU");
        const VSVideoInfo &ivi = input->getVideoInfo();
        if (vi->format.colorFamily != cfUndefined && !vsh::isSameVideoFormat(&vi->format, &ivi.format))
            return fail(which + " does not have the output's format");
        if (vi->width && (ivi.width != vi->width || ivi.height != vi->height))
            return fail(which + " does not have the output's size");
    }

    std::unique_ptr<VSFrameMapFilter> map(new VSFrameMapFilter);
    map->inputs.reserve(desc->numInputs);
    std::vector<VSFilterDependency> deps(desc->inputs, desc->inputs + desc->numInputs);
    map->framesApart = desc->numInputs == 1 && (deps[0].requestPattern & internalFramesApart);
    for (VSFilterDependency &dep : deps) {
        dep.requestPattern &= ~internalFramesApart;
        map->inputs.push_back(dep.source);
    }
    map->mapFrame = desc->mapFrame;
    map->beginFrame = desc->beginFrame;
    map->freeFunc = desc->free;
    map->instanceData = desc->instanceData;

    return makeNode(name, vi, frameMapGetFrame, deps.data(), desc->numInputs, gpu, std::move(map), core, errorMessage);
}

VSNode *createFusableFilterNode(const char *name, const VSPlaneMapFilterDesc *desc, VSCore *core, std::string &errorMessage) {
    const Failure fail(name, errorMessage);

    const VSVideoInfo *vi = desc->vi;
    if (!vi || !VSCore::isValidVideoInfo(*vi))
        return fail("the output's VSVideoInfo is invalid");
    if (desc->numInputs < 1 || !desc->inputs)
        return fail("a plane map needs at least one input");

    /* An output whose format or size varies has those of each frame of the input giving its planes,
       which can only work when that one input gives all of them, each as itself. */
    const bool variable = vi->format.colorFamily == cfUndefined || !vi->width;
    const int numPlanes = vi->format.colorFamily == cfUndefined ? 3 : vi->format.numPlanes;
    if (variable)
        for (int p = 0; p < numPlanes; p++)
            if (desc->planeInput[p] != desc->planeInput[0] || desc->planeSource[p] != p)
                return fail("an output whose format or size varies must be every plane of one input, each as itself");
    std::vector<char> givesPlanes(desc->numInputs, 0);
    for (int p = 0; p < numPlanes; p++) {
        if (desc->planeInput[p] < 0 || desc->planeInput[p] >= desc->numInputs)
            return fail("planeInput names an input that does not exist for plane " + std::to_string(p));
        givesPlanes[desc->planeInput[p]] = 1;
    }

    for (int i = 0; i < desc->numInputs; i++) {
        VSNode *input = desc->inputs[i];
        const std::string which = "input " + std::to_string(i);
        if (!input || input->getNodeType() != mtVideo)
            return fail(which + " is not a video node");
        for (int j = 0; j < i; j++)
            if (desc->inputs[j] == input)
                return fail(which + " is input " + std::to_string(j) + " again, each node must be given once");
        const VSVideoInfo &ivi = input->getVideoInfo();
        if (givesPlanes[i] && !variable && !vsh::isConstantVideoFormat(&ivi))
            return fail(which + " gives planes, so it must have a constant format and size");
        /* Where the output doesn't vary, its frames must still be what it says. */
        if (givesPlanes[i] && variable && vi->format.colorFamily != cfUndefined && !vsh::isSameVideoFormat(&ivi.format, &vi->format))
            return fail(which + " gives the planes, so it must have the output's format");
        if (givesPlanes[i] && variable && vi->width && (ivi.width != vi->width || ivi.height != vi->height))
            return fail(which + " gives the planes, so it must have the output's size");
    }

    /* The output frames are made of the planes of the inputs that give planes, so the node is
       resident where they are; an input only giving properties can be anywhere. */
    int residencyInput = -1;
    for (int i = 0; i < desc->numInputs; i++) {
        if (!givesPlanes[i])
            continue;
        if (residencyInput < 0)
            residencyInput = i;
        else if (desc->inputs[i]->isGPUOutput() != desc->inputs[residencyInput]->isGPUOutput())
            return fail("input " + std::to_string(i) + " is not resident where input " + std::to_string(residencyInput) + " is, all inputs giving planes must be on the CPU or all on the GPU");
    }

    for (int p = 0; p < numPlanes && !variable; p++) {
        const VSVideoInfo &ivi = desc->inputs[desc->planeInput[p]]->getVideoInfo();
        const int q = desc->planeSource[p];
        const std::string which = "plane " + std::to_string(p) + " (plane " + std::to_string(q) + " of input " + std::to_string(desc->planeInput[p]) + ")";
        if (q < 0 || q >= ivi.format.numPlanes)
            return fail(which + " does not exist");
        if ((ivi.width >> (q ? ivi.format.subSamplingW : 0)) != (vi->width >> (p ? vi->format.subSamplingW : 0)) ||
            (ivi.height >> (q ? ivi.format.subSamplingH : 0)) != (vi->height >> (p ? vi->format.subSamplingH : 0)))
            return fail(which + " does not have the output plane's size");
        /* The same rule newVideoFrame2 applies to sharing a plane. */
        if (ivi.format.sampleType != vi->format.sampleType || ivi.format.bytesPerSample != vi->format.bytesPerSample)
            return fail(which + " does not store its samples like the output");
    }

    std::unique_ptr<VSPlaneMapFilter> planes(new VSPlaneMapFilter);
    planes->vi = *vi;
    planes->inputs.assign(desc->inputs, desc->inputs + desc->numInputs);
    planes->readsInput = givesPlanes;
    for (int p = 0; p < 3; p++) {
        planes->planeInput[p] = p < numPlanes ? desc->planeInput[p] : 0;
        planes->planeSource[p] = p < numPlanes ? desc->planeSource[p] : 0;
    }
    planes->beginFrame = desc->beginFrame;
    planes->freeFunc = desc->free;
    planes->instanceData = desc->instanceData;

    const std::vector<VSFilterDependency> deps = sameFrameDependencies(desc->inputs, desc->numInputs, vi);
    const bool gpu = residencyInput >= 0 && desc->inputs[residencyInput]->isGPUOutput();
    return makeNode(name, vi, planeMapGetFrame, deps.data(), desc->numInputs, gpu, std::move(planes), core, errorMessage);
}
