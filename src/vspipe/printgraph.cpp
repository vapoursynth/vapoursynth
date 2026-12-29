/*
* Copyright (c) 2021 Fredrik Mellbin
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

#include "printgraph.h"
#include <set>
#include <vector>
#include <map>
#include <list>
#include <algorithm>
#include <cstring>
#include <climits>

static std::string extendStringRight(const std::string &s, size_t length) {
    if (s.length() >= length)
        return s;
    else
        return s + std::string(length - s.length(), ' ');
}

static std::string extendStringLeft(const std::string &s, size_t length) {
    if (s.length() >= length)
        return s;
    else
        return std::string(length - s.length(), ' ') + s;
}

static std::string printWithTwoDecimals(double d) {
    char buffer[32];
    snprintf(buffer, sizeof(buffer), "%.2f", d);
    return buffer;
}

static std::string filterModeToString(int fm) {
    if (fm == fmParallel)
        return "parallel";
    else if (fm == fmParallelRequests)
        return "parreq";
    else if (fm == fmUnordered)
        return "unordered";
    else if (fm == fmFrameState)
        return "fstate";
    else
        return "unordered";
}

static std::string replaceAll(const std::string &s, const std::string &from, const std::string &to) {
    std::string r(s);
    size_t found_pos;
    size_t last_pos = 0;
    while ((found_pos = r.find(from, last_pos)) != std::string::npos) {
        r.replace(found_pos, from.length(), to);
        last_pos = found_pos + to.length();
    }

    return r;
}

static std::string escapeDotString(const std::string &s) {
    return replaceAll(replaceAll(replaceAll(replaceAll(replaceAll(s, "\\", "\\\\"), "\"", "\\\""), "\r\n", "\\n"), "\r", "\\n"), "\n", "\\n");
}

static std::string mangleNode(VSNode *node, const VSAPI *vsapi) {
    return "n" + std::to_string(reinterpret_cast<uintptr_t>(node));
}

static std::string mangleFrame(VSNode *node, int level, const VSAPI *vsapi) {
    return "s" + std::to_string(reinterpret_cast<uintptr_t>(vsapi->getNodeCreationFunctionArguments(node, level)));
}

static int getMaxLevel(VSNode *node, const VSAPI *vsapi) {
    for (int i = 0; i < INT_MAX; i++) {
        if (!vsapi->getNodeCreationFunctionArguments(node, i))
            return i - 1;
    }
    return 0;
}

/* Every node node reads from, node included, each once, in the order the printers walk them. */
static std::vector<VSNode *> listNodes(VSNode *node, const VSAPI *vsapi) {
    std::vector<VSNode *> result;
    std::set<VSNode *> visited;
    std::vector<VSNode *> stack = { node };
    while (!stack.empty()) {
        VSNode *n = stack.back();
        stack.pop_back();
        if (!visited.insert(n).second)
            continue;
        result.push_back(n);
        int numDeps = vsapi->getNumNodeDependencies(n);
        for (int i = 0; i < numDeps; i++)
            stack.push_back(vsapi->getNodeDependency(n, i)->source);
    }
    return result;
}

/* For each tiled filter among nodes that had other filters' rows computed together with its own,
   its unit: those filters, whose time is counted as the tiled filter's, each with the number of
   its frames it took part in (getNodeUnitMembers). That is a graph function, which needs the core
   to have exactly the API vspipe was built for: with another there are no units. The members
   live as long as the graph, so no references are kept. */
typedef std::map<VSNode *, std::vector<std::pair<VSNode *, int64_t>>> Units;

static Units findUnits(const std::vector<VSNode *> &nodes, const VSAPI *vsapi) {
    Units units;
    if (vsapi->getAPIVersion() != VAPOURSYNTH_API_VERSION)
        return units;
    for (VSNode *n : nodes) {
        VSMap *map = vsapi->getNodeUnitMembers(n);
        int numMembers = vsapi->mapNumElements(map, "nodes");
        for (int i = 0; i < numMembers; i++) {
            VSNode *member = vsapi->mapGetNode(map, "nodes", i, nullptr);
            units[n].emplace_back(member, vsapi->mapGetInt(map, "frames", i, nullptr));
            vsapi->freeNode(member);
        }
        vsapi->freeMap(map);
    }
    return units;
}

/* A filter's name, followed for one with a unit by how many members the unit has, as in
   MaskedMerge+11. */
static std::string unitName(VSNode *node, const Units &units, const VSAPI *vsapi) {
    auto unit = units.find(node);
    std::string name = vsapi->getNodeName(node);
    return unit == units.end() ? name : name + "+" + std::to_string(unit->second.size());
}

/* The members of a unit counted by name, the most frequent name first, and after four names only
   how many more members there were. */
static std::string unitSummary(const std::vector<std::pair<VSNode *, int64_t>> &members, const VSAPI *vsapi) {
    std::map<std::string, int> counts;
    for (const auto &member : members)
        counts[vsapi->getNodeName(member.first)]++;
    std::vector<std::pair<int, std::string>> byCount;
    for (const auto &count : counts)
        byCount.emplace_back(-count.second, count.first);
    std::sort(byCount.begin(), byCount.end());
    std::string s;
    int more = 0;
    for (size_t i = 0; i < byCount.size(); i++) {
        if (i < 4)
            s += (i ? ", " : "") + byCount[i].second + " " + std::to_string(-byCount[i].first);
        else
            more -= byCount[i].first;
    }
    if (more)
        s += ", " + std::to_string(more) + " more";
    return s;
}

static std::string printVSMap(const VSMap *args, int maxPrintLength, const VSAPI *vsapi) {
    int numKeys = vsapi->mapNumKeys(args);
    std::string setArgsStr;
    for (int i = 0; i < numKeys; i++) {
        const char *key = vsapi->mapGetKey(args, i);
        int numElems = vsapi->mapNumElements(args, key);

        setArgsStr += "\\n";
        setArgsStr += key;
        setArgsStr += "=";

        switch (vsapi->mapGetType(args, key)) {
            case ptInt:
                for (int j = 0; j < std::min(maxPrintLength, numElems); j++)
                    setArgsStr += (j ? ", " : "") + std::to_string(vsapi->mapGetInt(args, key, j, nullptr));
                if (numElems > maxPrintLength)
                    setArgsStr += ", <" + std::to_string(numElems - maxPrintLength) + ">";
                break;
            case ptFloat:
                for (int j = 0; j < std::min(maxPrintLength, numElems); j++)
                    setArgsStr += (j ? ", " : "") + std::to_string(vsapi->mapGetFloat(args, key, j, nullptr));
                if (numElems > maxPrintLength)
                    setArgsStr += ", <" + std::to_string(numElems - maxPrintLength) + ">";
                break;
            case ptData:
                for (int j = 0; j < std::min(maxPrintLength, numElems); j++)
                    setArgsStr += std::string(j ? ", " : "") + (vsapi->mapGetDataTypeHint(args, key, j, nullptr) == dtUtf8 ? escapeDotString(vsapi->mapGetData(args, key, j, nullptr)) : ("[binary data " + std::to_string(vsapi->mapGetDataSize(args, key, j, nullptr)) + " bytes]"));
                if (numElems > maxPrintLength)
                    setArgsStr += ", <" + std::to_string(numElems - maxPrintLength) + ">";
                break;
            case ptVideoNode:
                for (int j = 0; j < std::min(maxPrintLength, numElems); j++) {
                    VSNode *ref = vsapi->mapGetNode(args, key, j, nullptr);
                    const VSVideoInfo *vi = vsapi->getVideoInfo(ref);
                    char formatName[32];
                    vsapi->getVideoFormatName(&vi->format, formatName);
                    setArgsStr += (j ? ", [" : "[") + std::string(formatName) + ":" + std::to_string(vi->width) + "x" + std::to_string(vi->height) + "]";
                    vsapi->freeNode(ref);
                }
                if (numElems > maxPrintLength)
                    setArgsStr += ", <" + std::to_string(numElems - maxPrintLength) + ">";
                break;
            case ptAudioNode:
                for (int j = 0; j < std::min(maxPrintLength, numElems); j++) {
                    VSNode *ref = vsapi->mapGetNode(args, key, j, nullptr);
                    const VSAudioInfo *ai = vsapi->getAudioInfo(ref);
                    char formatName[32];
                    vsapi->getAudioFormatName(&ai->format, formatName);
                    setArgsStr += (j ? ", [" : "[") + std::string(formatName) + ":" + std::to_string(ai->sampleRate) + ":" + std::to_string(ai->format.channelLayout) + "]";
                    vsapi->freeNode(ref);
                }
                if (numElems > maxPrintLength)
                    setArgsStr += ", <" + std::to_string(numElems - maxPrintLength) + ">";
                break;
            default:
                setArgsStr += "<" + std::to_string(numElems) + ">";
        }
    }
    return setArgsStr;
}

/* How a filter is drawn with times. One with a unit is drawn under its unit name, in the colour
   of its unit and with a thicker outline, and the unit's members in that colour too. A member of
   several units gets the colour of the one it took part in for the most frames. */
struct NodeStyle {
    std::string name;
    std::string attributes;
};

static std::map<VSNode *, NodeStyle> unitStyles(VSNode *node, const VSAPI *vsapi) {
    static const char *const colours[] = { "#8dd3c7", "#ffffb3", "#bebada", "#fb8072", "#80b1d3", "#fdb462", "#b3de69", "#fccde5", "#d9d9d9", "#bc80bd", "#ccebc5", "#ffed6f" };
    const std::vector<VSNode *> nodes = listNodes(node, vsapi);
    const Units units = findUnits(nodes, vsapi);
    std::map<VSNode *, NodeStyle> styles;
    std::map<VSNode *, int64_t> mostFrames;
    size_t next = 0;
    for (VSNode *n : nodes) {
        auto unit = units.find(n);
        if (unit == units.end())
            continue;
        const std::string colour = colours[next++ % (sizeof(colours) / sizeof(colours[0]))];
        styles[n] = { unitName(n, units, vsapi), ", style=filled, fillcolor=\"" + colour + "\", penwidth=2" };
        for (const auto &member : unit->second) {
            if (units.count(member.first) || (mostFrames.count(member.first) && mostFrames[member.first] >= member.second))
                continue;
            mostFrames[member.first] = member.second;
            styles[member.first] = { vsapi->getNodeName(member.first), ", style=filled, fillcolor=\"" + colour + "\"" };
        }
    }
    return styles;
}

static void printNodeGraphHelper(NodePrintMode mode, std::set<std::string> &lines, std::map<std::string, std::set<std::string>> &nodes, std::set<VSNode *> &visited, double processingTime, const std::map<VSNode *, NodeStyle> &styles, VSNode *node, const VSAPI *vsapi) {
    std::vector<VSNode *> stack = { node };

    while (!stack.empty()) {
        VSNode *n = stack.back();
        stack.pop_back();

        if (!visited.insert(n).second)
            continue;

        int maxLevel = getMaxLevel(n, vsapi);
        // how to detect groups of dependencies now? go through the graph and lump them all in by the same vsapi->getNodeCreationFunctionArguments(node, 0) pointer?

        std::string thisNode = mangleNode(n, vsapi);
        std::string thisFrame = mangleFrame(n, 0, vsapi);
        std::string baseFrame = mangleFrame(n, maxLevel, vsapi);

        bool simple = (mode == NodePrintMode::Simple);

        // the call that made the node, or in the simple graph the outermost one around it
        const int level = simple ? maxLevel : 0;
        nodes[simple ? baseFrame : thisFrame].insert("label=\"" + std::string(vsapi->getNodeCreationPluginNS(n, level)) + "." + std::string(vsapi->getNodeCreationFunctionName(n, level)) + printVSMap(vsapi->getNodeCreationFunctionArguments(n, level), 5, vsapi) + "\"");
        if (mode == NodePrintMode::FullWithTimes) {
            auto style = styles.find(n);
            nodes[simple ? baseFrame : thisFrame].insert(thisNode + " [label=\"" + (style == styles.end() ? std::string(vsapi->getNodeName(n)) : style->second.name) + "\\nMode: " + filterModeToString(vsapi->getNodeFilterMode(n)) + "\\nTime (%): " + printWithTwoDecimals((vsapi->getNodeProcessingTime(n, 0)) / (processingTime * 10000000)) + "\\nTime (s): " + printWithTwoDecimals(vsapi->getNodeProcessingTime(n, 0) / 1000000000.) + "\", shape=oval" + (style == styles.end() ? std::string() : style->second.attributes) + "]");
        } else
            nodes[simple ? baseFrame : thisFrame].insert(thisNode + " [label=\"" + std::string(vsapi->getNodeName(n)) + "\", shape=oval]");

        int numDeps = vsapi->getNumNodeDependencies(n);

        for (int i = 0; i < numDeps; i++) {
            VSNode *source = vsapi->getNodeDependency(n, i)->source;
            lines.insert(mangleNode(source, vsapi) + " -> " + thisNode);
            stack.push_back(source);
        }
    }
}

std::string printNodeGraph(NodePrintMode mode, VSNode *node, double processingTime, const VSAPI *vsapi) {
    std::map<std::string, std::set<std::string>> nodes;
    std::set<std::string> lines;
    std::set<VSNode *> visited;
    std::string s = "digraph {\n";
    printNodeGraphHelper(mode, lines, nodes, visited, processingTime, mode == NodePrintMode::FullWithTimes ? unitStyles(node, vsapi) : std::map<VSNode *, NodeStyle>(), node, vsapi);
    for (const auto &iter : nodes) {
        if (iter.second.size() > 1) {
            s += "  subgraph cluster_" + iter.first  + " {\n";
            for (const auto &iter2 : iter.second)
                s += "    " + iter2 + "\n";
            s += "  }\n";
        } else if (iter.second.size() <= 1) {
            for (const auto &iter2 : iter.second)
                s += "  " + iter2 + "\n";
        }
    }

    for (const auto &iter : lines)
        s += "  " + iter + "\n";
    s += "}";
    return s;
}

struct NodeTimeRecord {
    VSNode *node;
    std::string filterName;
    int filterMode;
    int64_t nanoSeconds;

    bool operator<(const NodeTimeRecord &other) const noexcept {
        return nanoSeconds > other.nanoSeconds;
    }
};

std::string printNodeTimes(VSNode *node, double processingTime, int64_t freedTime, const VSAPI *vsapi) {
    std::list<NodeTimeRecord> lines;
    std::string s;

    /* A filter that only computed rows together with another is timed as part of that one, and
       listed with it below the table. */
    const std::vector<VSNode *> nodes = listNodes(node, vsapi);
    const Units units = findUnits(nodes, vsapi);
    std::set<VSNode *> members;
    for (const auto &unit : units)
        for (const auto &member : unit.second)
            members.insert(member.first);
    for (VSNode *n : nodes) {
        int64_t nanoSeconds = vsapi->getNodeProcessingTime(n, 0);
        if (!nanoSeconds && members.count(n))
            continue;
        lines.push_back(NodeTimeRecord{ n, unitName(n, units, vsapi), vsapi->getNodeFilterMode(n), nanoSeconds });
    }

    lines.sort();

    s += extendStringRight("Filtername", 20) + " " + extendStringRight("Filter mode", 10) + " " + extendStringLeft("Time (%)", 10) + " " + extendStringLeft("Time (s)", 10) + "\n";

    for (const auto & it : lines)
        s += extendStringRight(it.filterName, 20) + " " + extendStringRight(filterModeToString(it.filterMode), 10) + " " + extendStringLeft(printWithTwoDecimals((it.nanoSeconds) / (processingTime * 10000000)), 10) + " " + extendStringLeft(printWithTwoDecimals(it.nanoSeconds / 1000000000.), 10) + "\n";

    s += extendStringRight("<Destroyed>", 20) + " " + extendStringRight("<unknown>", 10) + " " + extendStringLeft(printWithTwoDecimals((freedTime) / (processingTime * 10000000)), 10) + " " + extendStringLeft(printWithTwoDecimals(freedTime / 1000000000.), 10) + "\n";

    if (!units.empty()) {
        s += "\nFilters timed together with them:\n";
        for (const auto &it : lines) {
            auto unit = units.find(it.node);
            if (unit != units.end())
                s += it.filterName + ": " + unitSummary(unit->second, vsapi) + "\n";
        }
    }

    return s;
}