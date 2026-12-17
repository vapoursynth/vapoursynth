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

#ifndef RESIZESHARED_H
#define RESIZESHARED_H

/* Everything the scalar zimg wrapper and the GPU compute path share: the argument
   vocabulary below, what a frame's formats resolve to, and the one entry point
   vsresize.cpp calls to try the GPU first.

   The string spellings the resize entry points accept are shared so the two cannot drift
   apart -- a name added to one and not the other would make the same script mean different
   things depending on where the clip lives. The format resolution is shared for the same
   reason, one level up: which colorspace, range and siting each end of a frame has, and
   whether zimg accepts that pair, is decided by the scalar path's own code for both.

   Values are the H.273 codes the frame properties use, which are numerically identical
   to zimg's own enums for every table here, range included: VSRange under the current
   API numbers full 1 and limited 0 exactly as zimg does. vsresize.cpp asserts that
   identity entry by entry at compile time before casting across the two domains.

   Deliberately absent: the cpu, dither and resample filter tables, which are statements
   about the scalar implementation rather than shared vocabulary. */

#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <zimg.h>
#include "VSConstants4.h"
#include "VapourSynth4.h"

/* Builds a GPU resize node into out and returns true. Returns false two ways: with the
   decline reason set and out untouched, meaning the arguments name something the compute
   path does not model, or with the final message already in out, meaning the path failed
   at something it does implement or the arguments are wrong for any path. Check out for
   an error before phrasing the decline. */
bool createGPUResize(const VSMap *in, VSMap *out, const char *kernelName,
    zimg_resample_filter_e filter, bool deinterlace, VSCore *core, const VSAPI *vsapi,
    std::string &decline);

/* One end's colour arguments: matrix, transfer, primaries, range and chromaloc, or their
   _in forms. Unset means the frame's own value, or the format's default, stands. */
struct ResizeColourParams {
    std::optional<int> matrix, transfer, primaries, range, chromaloc;
};

struct ResizeColourArgs {
    ResizeColourParams out;  /* what the output is */
    ResizeColourParams in;   /* what an untagged source is */
};

/* Reads both sets the way the scalar path always has: the integer spelling wins, any
   integer is taken as given for zimg to judge per frame, and a name outside the tables
   throws std::runtime_error("bad value: <key>"). */
void readResizeColourArgs(const VSMap *in, ResizeColourArgs *args, const VSAPI *vsapi);

/* zimg's graph parameters, from the arguments the way the scalar path sets them. Throws
   std::runtime_error for a dither, cpu or chroma filter name outside zimg's tables. */
void readResizeGraphParams(const VSMap *in, zimg_resample_filter_e filter,
    zimg_graph_builder_params *params, const VSAPI *vsapi);

/* The scalar path's creation-time checks: both formats must have a zimg pixel type and
   colour family, and RGB to YUV or GRAY needs an output matrix. Throws std::runtime_error. */
void checkResizeConversion(const VSVideoFormat &src, const VSVideoFormat &dst,
    const ResizeColourArgs &args, const VSAPI *vsapi);

/* What one frame's two ends resolve to: format defaults, then the _in arguments, then the
   frame's properties, then what the output inherits from the source, then the output
   arguments -- the scalar path's order, decided by its code. */
struct ResizeFrameFormats {
    zimg_image_format src{}, dst{};
    /* _FieldBased names a field order: the frame holds two fields, which zimg resamples
       as two images of half the height. src's active region is already halved. */
    bool interlaced = false;
    /* The two ends are the same image: the scalar path copies the frame, rewrites only
       its colour properties, and asks zimg nothing. */
    bool passthrough = false;
};

/* window is src_left, src_top, src_width and src_height, NaN where not given. For Bob
   the output is made a progressive frame of twice the source's height; whether the
   source is a single field, as Bob needs, is left to the caller. Throws std::exception
   for a property no path accepts, such as a bad _Range, and for an interleaved frame
   that is not copied, whose height on either side does not split into two fields whole
   on every plane. */
void resolveResizeFrameFormats(const VSVideoFormat &srcFmt, unsigned srcW, unsigned srcH,
    const VSVideoFormat &dstFmt, unsigned dstW, unsigned dstH, const double window[4],
    const ResizeColourArgs &args, const VSMap *props, bool deinterlace,
    ResizeFrameFormats *out, const VSAPI *vsapi);

/* The colour properties the scalar path writes for an output format: _Matrix, _Transfer,
   _Primaries, _Range and _ChromaLocation. */
void exportResizeFrameProps(const zimg_image_format &dst, VSMap *props, const VSAPI *vsapi);

/* zimg's verdict on a frame's formats, for a path that does not run zimg's graph: it
   builds the graphs the scalar path would, so the same frames fail with the same words.
   Accepted pairs are remembered per field parity, as the scalar path caches its graphs,
   so a clip whose properties do not change builds once, and a refused pair leaves the
   last accepted one in place. */
class ResizeFormatCheck {
    struct Accepted {
        bool valid = false;
        zimg_image_format src, dst;
    };
    std::mutex mutex;
    zimg_graph_builder_params params;
    Accepted accepted[3];   /* progressive, top field, bottom field */
public:
    explicit ResizeFormatCheck(const zimg_graph_builder_params &params) : params(params) {}
    /* Empty when the scalar path would resize this frame, else its error message. */
    std::string check(const ResizeFrameFormats &formats);
};

struct ResizeEnumEntry {
    std::string_view name;
    int value;
};

template<size_t N>
const int *findResizeEnum(const ResizeEnumEntry (&table)[N], std::string_view name) {
    for (const ResizeEnumEntry &entry : table) {
        if (entry.name == name)
            return &entry.value;
    }
    return nullptr;
}

constexpr ResizeEnumEntry resizeRangeTable[] = {
    { "limited", VSC_RANGE_LIMITED },
    { "full",    VSC_RANGE_FULL },
};

constexpr ResizeEnumEntry resizeChromaLocTable[] = {
    { "left",        VSC_CHROMA_LEFT },
    { "center",      VSC_CHROMA_CENTER },
    { "top_left",    VSC_CHROMA_TOP_LEFT },
    { "top",         VSC_CHROMA_TOP },
    { "bottom_left", VSC_CHROMA_BOTTOM_LEFT },
    { "bottom",      VSC_CHROMA_BOTTOM },
};

constexpr ResizeEnumEntry resizeMatrixTable[] = {
    { "rgb",       VSC_MATRIX_RGB },
    { "709",       VSC_MATRIX_BT709 },
    { "unspec",    VSC_MATRIX_UNSPECIFIED },
    { "170m",      VSC_MATRIX_ST170_M },
    { "240m",      VSC_MATRIX_ST240_M },
    { "470bg",     VSC_MATRIX_BT470_BG },
    { "fcc",       VSC_MATRIX_FCC },
    { "ycgco",     VSC_MATRIX_YCGCO },
    { "2020ncl",   VSC_MATRIX_BT2020_NCL },
    { "2020cl",    VSC_MATRIX_BT2020_CL },
    { "chromacl",  VSC_MATRIX_CHROMATICITY_DERIVED_CL },
    { "chromancl", VSC_MATRIX_CHROMATICITY_DERIVED_NCL },
    { "ictcp",     VSC_MATRIX_ICTCP },
};

constexpr ResizeEnumEntry resizeTransferTable[] = {
    { "709",     VSC_TRANSFER_BT709 },
    { "unspec",  VSC_TRANSFER_UNSPECIFIED },
    { "601",     VSC_TRANSFER_BT601 },
    { "linear",  VSC_TRANSFER_LINEAR },
    { "2020_10", VSC_TRANSFER_BT2020_10 },
    { "2020_12", VSC_TRANSFER_BT2020_12 },
    { "240m",    VSC_TRANSFER_ST240_M },
    { "470m",    VSC_TRANSFER_BT470_M },
    { "470bg",   VSC_TRANSFER_BT470_BG },
    { "log100",  VSC_TRANSFER_LOG_100 },
    { "log316",  VSC_TRANSFER_LOG_316 },
    { "st2084",  VSC_TRANSFER_ST2084 },
    { "std-b67", VSC_TRANSFER_ARIB_B67 },
    { "st428",   VSC_TRANSFER_ST428 },
    { "srgb",    VSC_TRANSFER_IEC_61966_2_1 },
    { "xvycc",   VSC_TRANSFER_IEC_61966_2_4 },
};

constexpr ResizeEnumEntry resizePrimariesTable[] = {
    { "709",       VSC_PRIMARIES_BT709 },
    { "unspec",    VSC_PRIMARIES_UNSPECIFIED },
    { "170m",      VSC_PRIMARIES_ST170_M },
    { "240m",      VSC_PRIMARIES_ST240_M },
    { "470m",      VSC_PRIMARIES_BT470_M },
    { "470bg",     VSC_PRIMARIES_BT470_BG },
    { "film",      VSC_PRIMARIES_FILM },
    { "2020",      VSC_PRIMARIES_BT2020 },
    { "st428",     VSC_PRIMARIES_ST428 },
    /* zimg's own table spells the XYZ primaries both ways. */
    { "xyz",       VSC_PRIMARIES_ST428 },
    { "st431-2",   VSC_PRIMARIES_ST431_2 },
    { "st432-1",   VSC_PRIMARIES_ST432_1 },
    { "ebu3213-e", VSC_PRIMARIES_EBU3213_E },
};

#endif // RESIZESHARED_H
