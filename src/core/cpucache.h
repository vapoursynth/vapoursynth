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

#ifndef CPUCACHE_H
#define CPUCACHE_H

#include <cstddef>

/* The L3 cache there is for each cpu the process may use, in bytes: on average, and for those with
   the least, both without cpus that have none. All 0 when the system doesn't say how large it is. */
struct L3PerThread {
    size_t average = 0;
    size_t least = 0;
    bool everywhere = false; // whether every one of those cpus has one
};

L3PerThread getL3PerThread();

#endif // CPUCACHE_H
