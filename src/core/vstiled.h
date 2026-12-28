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

#ifndef VSTILED_H
#define VSTILED_H

#include "VapourSynth4.h"
#include <string>
#include <vector>

/* The part of the description of a tiled filter, a frame map or a plane map that the three have
   in common, as the core keeps it; vstiled.cpp has the rest of each. Only a node made from one
   (VSNode::getFusable) can become part of a tiled node's tree instead of having its frames
   requested. The description is the node's instanceData as well. Once the node exists it never
   changes, since every thread planning a tree reads it with no lock, and VSNode hands it out as
   const (I39 in vsvulkanexec_protocol.md). */
struct VSFusableFilter {
    enum class Kind { Tiled, FrameMap, PlaneMap };

    const Kind kind;
    std::vector<VSNode *> inputs; /* the references are the node's dependencies */
    /* For a tiled node, per input: whether the node requests that input's frames whole whatever
       tree it is part of. That holds for every input of a node making whole frames, and for an
       input the node reads whole or through another plane. Empty for a map, which requests its
       inputs' frames only when its own are requested (see VSNode::framesTaken). */
    std::vector<char> takesFrames;
    VSFilterBeginFrame beginFrame = nullptr;
    VSFilterFree freeFunc = nullptr;
    void *instanceData = nullptr;

    explicit VSFusableFilter(Kind kind) : kind(kind) {
    }

    virtual ~VSFusableFilter() = default;
};

/* A VSTiledFilterDesc::flags bit that the std filters set and the API doesn't describe. It says
   that the filter's rows are cheap: computing them again in every tree that reads them, even
   where other frames or other consumers read them too, beats requesting its frames from a cache
   (see the recompute rules in vstiled.cpp). Copies, point operations and 3x3 kernels set it. */
constexpr int internalCheapRows = 1 << 30;

/* createTiledVideoFilter, createFrameMapVideoFilter and createPlaneMapVideoFilter: validates the
   description and makes the node, whose getFrame is the core's own. On failure returns null with
   the reason in errorMessage, and frees nothing of the description. */
VSNode *createFusableFilterNode(const char *name, const VSTiledFilterDesc *desc, VSCore *core, std::string &errorMessage);
VSNode *createFusableFilterNode(const char *name, const VSFrameMapFilterDesc *desc, VSCore *core, std::string &errorMessage);
VSNode *createFusableFilterNode(const char *name, const VSPlaneMapFilterDesc *desc, VSCore *core, std::string &errorMessage);

/* getTiledPlan: how frame n of node would be made, planned the way tiledGetFrame plans it but
   without requesting or computing anything. Returns a new map that the caller frees, see the
   documentation for its keys, or null when node is not a tiled filter's. */
VSMap *explainTiledPlan(VSNode *node, int n);

#endif // VSTILED_H
