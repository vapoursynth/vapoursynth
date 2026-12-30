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

#include "cpucache.h"
#include <algorithm>
#include <bitset>
#include <cstdint>
#include <fstream>
#include <map>
#include <string>
#include <thread>
#include <vector>

#ifdef VS_TARGET_OS_WINDOWS
#include <windows.h>
#elif defined(VS_TARGET_OS_DARWIN)
#include <sys/sysctl.h>
#elif defined(HAVE_SCHED_GETAFFINITY)
#include <sched.h>
#endif

// Not all cpus of a computer need to have the same L3: one half of a 7950X3D shares 96 MiB and the
// other 32 MiB. So this looks at every L3 the cpus the process may use have, not only at the one of
// the cpu it happens to run on. A process restricted to one of the halves gets what that half has.
L3PerThread getL3PerThread() {
    struct Cache {
        uint64_t bytes = 0;
        size_t cpus = 0;
    };
    std::map<std::string, Cache> caches; // by the cpus sharing them
    size_t nthreads = 0;
#ifdef VS_TARGET_OS_WINDOWS
    // With more than 64 cpus both of these only cover the group of this thread, which will do.
    DWORD_PTR pAff = 0;
    DWORD_PTR sAff = 0;
    if (!GetProcessAffinityMask(GetCurrentProcess(), &pAff, &sAff) || pAff == 0)
        pAff = ~static_cast<DWORD_PTR>(0);
    DWORD length = 0;
    GetLogicalProcessorInformation(nullptr, &length);
    std::vector<SYSTEM_LOGICAL_PROCESSOR_INFORMATION> info(length / sizeof(SYSTEM_LOGICAL_PROCESSOR_INFORMATION));
    if (!GetLogicalProcessorInformation(info.data(), &length))
        return {};
    for (const auto &iter : info) {
        const size_t cpus = std::bitset<sizeof(pAff) * 8>(iter.ProcessorMask & pAff).count();
        if (iter.Relationship == RelationProcessorCore)
            nthreads += cpus;
        else if (iter.Relationship == RelationCache && iter.Cache.Level == 3)
            caches[std::to_string(iter.ProcessorMask)] = { iter.Cache.Size, cpus };
    }
#elif defined(VS_TARGET_OS_DARWIN)
    // Only Intel Macs have an L3, and a single one.
    uint64_t bytes = 0;
    size_t length = sizeof(bytes);
    nthreads = std::thread::hardware_concurrency();
    if (sysctlbyname("hw.l3cachesize", &bytes, &length, nullptr, 0) == 0)
        caches["all"] = { bytes, nthreads };
#elif defined(HAVE_SCHED_GETAFFINITY)
    // Linux lists the caches of every cpu, the L3 after two L1 and an L2. Its size ends in a K.
    cpu_set_t affinity;
    if (sched_getaffinity(0, sizeof(cpu_set_t), &affinity) != 0)
        return {};
    for (int cpu = 0; cpu < CPU_SETSIZE; cpu++) {
        if (!CPU_ISSET(cpu, &affinity))
            continue;
        nthreads++;
        const std::string path = "/sys/devices/system/cpu/cpu" + std::to_string(cpu) + "/cache/index3/";
        int level = 0;
        uint64_t kib = 0;
        std::string cpus;
        std::ifstream(path + "level") >> level;
        std::ifstream(path + "size") >> kib;
        std::ifstream(path + "shared_cpu_list") >> cpus;
        if (level == 3) {
            Cache &cache = caches[cpus];
            cache.bytes = kib * 1024;
            cache.cpus++;
        }
    }
#endif
    L3PerThread result;
    Cache all;
    for (const auto &[cpus, cache] : caches) {
        if (!cache.bytes || !cache.cpus)
            continue;
        all.bytes += cache.bytes;
        all.cpus += cache.cpus;
        const size_t each = static_cast<size_t>(cache.bytes / cache.cpus);
        result.least = result.least ? std::min(result.least, each) : each;
    }
    if (all.cpus) {
        result.average = static_cast<size_t>(all.bytes / all.cpus);
        result.everywhere = all.cpus == nthreads;
    }
    return result;
}
