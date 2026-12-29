/*
* Copyright (c) 2020 Fredrik Mellbin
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

#ifndef PRINTGRAPH_H
#define PRINTGRAPH_H

#include <VapourSynth4.h>
#include <string>

enum class NodePrintMode {
    Simple,
    Full,
    FullWithTimes
};

// alphaNode is the clip's alpha, whose filters are included, or null
std::string printNodeGraph(NodePrintMode mode, VSNode *node, VSNode *alphaNode, double processingTime, const VSAPI *vsapi);
std::string printNodeTimes(VSNode *node, VSNode *alphaNode, double processingTime, int64_t freedTime, const VSAPI *vsapi);

#endif
