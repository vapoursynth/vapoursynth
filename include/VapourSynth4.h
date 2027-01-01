/*
* Copyright (c) 2012-2026 Fredrik Mellbin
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

#ifndef VAPOURSYNTH4_H
#define VAPOURSYNTH4_H

#include <stdint.h>
#include <stddef.h>

#define VS_MAKE_VERSION(major, minor) (((major) << 16) | (minor))
#define VAPOURSYNTH_API_MAJOR 4
/* The newest minor version this header describes. */
#define VAPOURSYNTH_API_LATEST_MINOR 4

/* The minor version of the API to build against, which is also what a plugin requires of the core:
   define VS_USE_API_MINOR to it before including this header, 3 for API 4.3, or VS_USE_LATEST_API
   for the newest. Without either it is 0. VS_USE_API_41 to VS_USE_API_43 are the older way to say
   1 to 3; later versions have no such macro. */
#if defined(VS_USE_API_MINOR)
#if defined(VS_USE_LATEST_API) || defined(VS_USE_API_41) || defined(VS_USE_API_42) || defined(VS_USE_API_43)
#error "Define VS_USE_API_MINOR or one of VS_USE_LATEST_API and VS_USE_API_41 to VS_USE_API_43, not both"
#endif
#define VAPOURSYNTH_API_MINOR VS_USE_API_MINOR
#elif defined(VS_USE_LATEST_API)
#define VAPOURSYNTH_API_MINOR VAPOURSYNTH_API_LATEST_MINOR
#elif defined(VS_USE_API_43)
#define VAPOURSYNTH_API_MINOR 3
#elif defined(VS_USE_API_42)
#define VAPOURSYNTH_API_MINOR 2
#elif defined(VS_USE_API_41)
#define VAPOURSYNTH_API_MINOR 1
#else
#define VAPOURSYNTH_API_MINOR 0
#endif

#if VAPOURSYNTH_API_MINOR < 0 || VAPOURSYNTH_API_MINOR > VAPOURSYNTH_API_LATEST_MINOR
#error "VS_USE_API_MINOR is the minor version alone, 3 for API 4.3, and at most VAPOURSYNTH_API_LATEST_MINOR"
#endif

/* The graph functions follow the functions of the version built against in VSAPI, so they only line
   up with a core of exactly that version; with this header that is taken to be the newest. */
#if defined(VS_GRAPH_API) && VAPOURSYNTH_API_MINOR >= 2 && VAPOURSYNTH_API_MINOR != VAPOURSYNTH_API_LATEST_MINOR
#error "VS_GRAPH_API needs the newest API version, VS_USE_LATEST_API"
#endif

#define VAPOURSYNTH_API_VERSION VS_MAKE_VERSION(VAPOURSYNTH_API_MAJOR, VAPOURSYNTH_API_MINOR)

#define VS_AUDIO_FRAME_SAMPLES 3072

/* Convenience for C++ users. */
#ifdef __cplusplus
#    define VS_EXTERN_C extern "C"
#    if __cplusplus >= 201103L || (defined(_MSVC_LANG) && _MSVC_LANG >= 201103L)
#        define VS_NOEXCEPT noexcept
#    else
#        define VS_NOEXCEPT
#    endif
#else
#    define VS_EXTERN_C
#    define VS_NOEXCEPT
#endif

#if defined(_WIN32) && !defined(_WIN64)
#    define VS_CC __stdcall
#else
#    define VS_CC
#endif

/* And now for some symbol hide-and-seek... */
#if defined(_WIN32) /* Windows being special */
#    define VS_EXTERNAL_API(ret) VS_EXTERN_C __declspec(dllexport) ret VS_CC
#elif defined(__GNUC__) && __GNUC__ >= 4
#    define VS_EXTERNAL_API(ret) VS_EXTERN_C __attribute__((visibility("default"))) ret VS_CC
#else
#    define VS_EXTERNAL_API(ret) VS_EXTERN_C ret VS_CC
#endif

#if !defined(VS_CORE_EXPORTS) && defined(_WIN32)
#    define VS_API(ret) VS_EXTERN_C __declspec(dllimport) ret VS_CC
#else
#    define VS_API(ret) VS_EXTERNAL_API(ret)
#endif

typedef struct VSFrame VSFrame;
typedef struct VSNode VSNode;
typedef struct VSCore VSCore;
typedef struct VSPlugin VSPlugin;
typedef struct VSPluginFunction VSPluginFunction;
typedef struct VSFunction VSFunction;
typedef struct VSMap VSMap;
typedef struct VSLogHandle VSLogHandle;
typedef struct VSFrameContext VSFrameContext;
typedef struct VSPLUGINAPI VSPLUGINAPI;
typedef struct VSAPI VSAPI;
typedef struct VSVULKANAPI VSVULKANAPI;

typedef enum VSColorFamily {
    cfUndefined = 0,
    cfGray      = 1,
    cfRGB       = 2,
    cfYUV       = 3
} VSColorFamily;

typedef enum VSSampleType {
    stInteger = 0,
    stFloat = 1
} VSSampleType;

#define VS_MAKE_VIDEO_ID(colorFamily, sampleType, bitsPerSample, subSamplingW, subSamplingH) (((colorFamily) << 28) | ((sampleType) << 24) | ((bitsPerSample) << 16) | ((subSamplingW) << 8) | ((subSamplingH) << 0))

typedef enum VSPresetVideoFormat {
    pfNone = 0,

    pfGray8 = VS_MAKE_VIDEO_ID(cfGray, stInteger, 8, 0, 0),
    pfGray9 = VS_MAKE_VIDEO_ID(cfGray, stInteger, 9, 0, 0),
    pfGray10 = VS_MAKE_VIDEO_ID(cfGray, stInteger, 10, 0, 0),
    pfGray12 = VS_MAKE_VIDEO_ID(cfGray, stInteger, 12, 0, 0),
    pfGray14 = VS_MAKE_VIDEO_ID(cfGray, stInteger, 14, 0, 0),
    pfGray16 = VS_MAKE_VIDEO_ID(cfGray, stInteger, 16, 0, 0),
    pfGray32 = VS_MAKE_VIDEO_ID(cfGray, stInteger, 32, 0, 0),

    pfGrayH = VS_MAKE_VIDEO_ID(cfGray, stFloat, 16, 0, 0),
    pfGrayS = VS_MAKE_VIDEO_ID(cfGray, stFloat, 32, 0, 0),

    pfYUV410P8 = VS_MAKE_VIDEO_ID(cfYUV, stInteger, 8, 2, 2),
    pfYUV411P8 = VS_MAKE_VIDEO_ID(cfYUV, stInteger, 8, 2, 0),
    pfYUV440P8 = VS_MAKE_VIDEO_ID(cfYUV, stInteger, 8, 0, 1),

    pfYUV420P8 = VS_MAKE_VIDEO_ID(cfYUV, stInteger, 8, 1, 1),
    pfYUV422P8 = VS_MAKE_VIDEO_ID(cfYUV, stInteger, 8, 1, 0),
    pfYUV444P8 = VS_MAKE_VIDEO_ID(cfYUV, stInteger, 8, 0, 0),

    pfYUV420P9 = VS_MAKE_VIDEO_ID(cfYUV, stInteger, 9, 1, 1),
    pfYUV422P9 = VS_MAKE_VIDEO_ID(cfYUV, stInteger, 9, 1, 0),
    pfYUV444P9 = VS_MAKE_VIDEO_ID(cfYUV, stInteger, 9, 0, 0),

    pfYUV420P10 = VS_MAKE_VIDEO_ID(cfYUV, stInteger, 10, 1, 1),
    pfYUV422P10 = VS_MAKE_VIDEO_ID(cfYUV, stInteger, 10, 1, 0),
    pfYUV444P10 = VS_MAKE_VIDEO_ID(cfYUV, stInteger, 10, 0, 0),

    pfYUV420P12 = VS_MAKE_VIDEO_ID(cfYUV, stInteger, 12, 1, 1),
    pfYUV422P12 = VS_MAKE_VIDEO_ID(cfYUV, stInteger, 12, 1, 0),
    pfYUV444P12 = VS_MAKE_VIDEO_ID(cfYUV, stInteger, 12, 0, 0),

    pfYUV420P14 = VS_MAKE_VIDEO_ID(cfYUV, stInteger, 14, 1, 1),
    pfYUV422P14 = VS_MAKE_VIDEO_ID(cfYUV, stInteger, 14, 1, 0),
    pfYUV444P14 = VS_MAKE_VIDEO_ID(cfYUV, stInteger, 14, 0, 0),

    pfYUV410P16 = VS_MAKE_VIDEO_ID(cfYUV, stInteger, 16, 2, 2),
    pfYUV411P16 = VS_MAKE_VIDEO_ID(cfYUV, stInteger, 16, 2, 0),
    pfYUV440P16 = VS_MAKE_VIDEO_ID(cfYUV, stInteger, 16, 0, 1),

    pfYUV420P16 = VS_MAKE_VIDEO_ID(cfYUV, stInteger, 16, 1, 1),
    pfYUV422P16 = VS_MAKE_VIDEO_ID(cfYUV, stInteger, 16, 1, 0),
    pfYUV444P16 = VS_MAKE_VIDEO_ID(cfYUV, stInteger, 16, 0, 0),

    pfYUV410PH = VS_MAKE_VIDEO_ID(cfYUV, stFloat, 16, 2, 2),
    pfYUV410PS = VS_MAKE_VIDEO_ID(cfYUV, stFloat, 32, 2, 2),
    pfYUV411PH = VS_MAKE_VIDEO_ID(cfYUV, stFloat, 16, 2, 0),
    pfYUV411PS = VS_MAKE_VIDEO_ID(cfYUV, stFloat, 32, 2, 0),
    pfYUV440PH = VS_MAKE_VIDEO_ID(cfYUV, stFloat, 16, 0, 1),
    pfYUV440PS = VS_MAKE_VIDEO_ID(cfYUV, stFloat, 32, 0, 1),

    pfYUV420PH = VS_MAKE_VIDEO_ID(cfYUV, stFloat, 16, 1, 1),
    pfYUV420PS = VS_MAKE_VIDEO_ID(cfYUV, stFloat, 32, 1, 1),
    pfYUV422PH = VS_MAKE_VIDEO_ID(cfYUV, stFloat, 16, 1, 0),
    pfYUV422PS = VS_MAKE_VIDEO_ID(cfYUV, stFloat, 32, 1, 0),
    pfYUV444PH = VS_MAKE_VIDEO_ID(cfYUV, stFloat, 16, 0, 0),
    pfYUV444PS = VS_MAKE_VIDEO_ID(cfYUV, stFloat, 32, 0, 0),

    pfRGB24 = VS_MAKE_VIDEO_ID(cfRGB, stInteger, 8, 0, 0),
    pfRGB27 = VS_MAKE_VIDEO_ID(cfRGB, stInteger, 9, 0, 0),
    pfRGB30 = VS_MAKE_VIDEO_ID(cfRGB, stInteger, 10, 0, 0),
    pfRGB36 = VS_MAKE_VIDEO_ID(cfRGB, stInteger, 12, 0, 0),
    pfRGB42 = VS_MAKE_VIDEO_ID(cfRGB, stInteger, 14, 0, 0),
    pfRGB48 = VS_MAKE_VIDEO_ID(cfRGB, stInteger, 16, 0, 0),

    pfRGBH = VS_MAKE_VIDEO_ID(cfRGB, stFloat, 16, 0, 0),
    pfRGBS = VS_MAKE_VIDEO_ID(cfRGB, stFloat, 32, 0, 0),
} VSPresetVideoFormat;

#undef VS_MAKE_VIDEO_ID


typedef enum VSFilterMode {
    fmParallel = 0, /* completely parallel execution */
    fmParallelRequests = 1, /* for filters that are single-threaded in nature but can request one or more frames they need in advance */
    fmUnordered = 2, /* for filters that modify their internal state every request like source filters that read a file */
    fmFrameState = 3 /* DO NOT USE UNLESS ABSOLUTELY NECESSARY, for compatibility with external code that can only keep the processing state of a single frame at a time */
} VSFilterMode;

/* Passed to createVideoFilterEx */
typedef enum VSFilterFlags {
    ffGPUOutput = 1 /* the filter returns GPU resident frames */
} VSFilterFlags;

typedef enum VSNodeResidency {
    nrCPU = 0,
    nrGPU = 1
} VSNodeResidency;

typedef enum VSMediaType {
    mtVideo = 1,
    mtAudio = 2
} VSMediaType;

typedef struct VSVideoFormat {
    int colorFamily; /* see VSColorFamily */
    int sampleType; /* see VSSampleType */
    int bitsPerSample; /* number of significant bits */
    int bytesPerSample; /* actual storage is always in a power of 2 and the smallest possible that can fit the number of bits used per sample */

    int subSamplingW; /* log2 subsampling factor, applied to second and third plane */
    int subSamplingH; /* log2 subsampling factor, applied to second and third plane */

    int numPlanes; /* implicit from colorFamily */
} VSVideoFormat;

typedef enum VSAudioChannels {
    acFrontLeft           = 0,
    acFrontRight          = 1,
    acFrontCenter         = 2,
    acLowFrequency        = 3,
    acBackLeft            = 4,
    acBackRight           = 5,
    acFrontLeftOFCenter   = 6,
    acFrontRightOFCenter  = 7,
    acBackCenter          = 8,
    acSideLeft            = 9,
    acSideRight           = 10,
    acTopCenter           = 11,
    acTopFrontLeft        = 12,
    acTopFrontCenter      = 13,
    acTopFrontRight       = 14,
    acTopBackLeft         = 15,
    acTopBackCenter       = 16,
    acTopBackRight        = 17,
    acStereoLeft          = 29,
    acStereoRight         = 30,
    acWideLeft            = 31,
    acWideRight           = 32,
    acSurroundDirectLeft  = 33,
    acSurroundDirectRight = 34,
    acLowFrequency2       = 35
} VSAudioChannels;

typedef struct VSAudioFormat {
    int sampleType;
    int bitsPerSample;
    int bytesPerSample; /* implicit from bitsPerSample */
    int numChannels; /* implicit from channelLayout */
    uint64_t channelLayout;
} VSAudioFormat;

typedef enum VSPropertyType {
    ptUnset = 0,
    ptInt = 1,
    ptFloat = 2,
    ptData = 3,
    ptFunction = 4,
    ptVideoNode = 5,
    ptAudioNode = 6,
    ptVideoFrame = 7,
    ptAudioFrame = 8
} VSPropertyType;

typedef enum VSMapPropertyError {
    peSuccess = 0,
    peUnset   = 1, /* no key exists */
    peType    = 2, /* key exists but not of a compatible type */
    peIndex   = 4, /* index out of bounds */
    peError   = 3  /* map has error state set */
} VSMapPropertyError;

typedef enum VSMapAppendMode {
    maReplace = 0,
    maAppend  = 1
} VSMapAppendMode;

typedef struct VSCoreInfo {
    const char *versionString;
    int core;
    int api;
    int numThreads;
    int64_t maxFramebufferSize;
    int64_t usedFramebufferSize;
} VSCoreInfo;

typedef struct VSCoreInfo2 {
    const char *versionString;
    int coreVersion;
    int apiVersion;
    int creationFlags;
    int numThreads;
    int64_t maxFramebufferSize;
    int64_t usedFramebufferSize;
} VSCoreInfo2;

typedef struct VSVideoInfo {
    VSVideoFormat format;
    int64_t fpsNum;
    int64_t fpsDen;
    int width;
    int height;
    int numFrames;
} VSVideoInfo;

typedef struct VSAudioInfo {
    VSAudioFormat format;
    int sampleRate;
    int64_t numSamples;
    int numFrames; /* the total number of audio frames needed to hold numSamples, implicit from numSamples when calling createAudioFilter */
} VSAudioInfo;

typedef enum VSActivationReason {
    arInitial = 0,
    arAllFramesReady = 1,
    arError = -1
} VSActivationReason;

typedef enum VSMessageType {
    mtDebug = 0,
    mtInformation = 1, 
    mtWarning = 2,
    mtCritical = 3,
    mtFatal = 4 /* also terminates the process, should generally not be used by normal filters */
} VSMessageType;

typedef enum VSCoreCreationFlags {
    ccfEnableGraphInspection = 1,
    ccfDisableAutoLoading = 2,
    ccfDisableLibraryUnloading = 4,
    ccfEnableFrameRefDebug = 8
} VSCoreCreationFlags;

typedef enum VSPluginConfigFlags {
    pcModifiable = 1
} VSPluginConfigFlags;

typedef enum VSDataTypeHint {
    dtUnknown = -1,
    dtBinary = 0,
    dtUtf8 = 1
} VSDataTypeHint;

typedef enum VSRequestPattern {
    rpGeneral = 0, /* General pattern */
    rpNoFrameReuse = 1, /* When requesting all output frames from the filter no frame will be requested more than once from this input clip, never requests frames beyond the end of the clip */
    rpStrictSpatial = 2 /* Always (and only) requests frame n from the input clip when generating output frame n, never requests frames beyond the end of the clip */
#if VAPOURSYNTH_API_MINOR >= 1   
    ,
    rpFrameReuseLastOnly = 3 /* Added in API 4.1, This mode is basically identical to rpNoFrameReuse except that it hints the last frame may be requested multiple times */
#endif
} VSRequestPattern;

typedef enum VSCacheMode {
    cmAuto = -1,
    cmForceDisable = 0,
    cmForceEnable = 1
} VSCacheMode;

/* Core entry point */
typedef const VSAPI *(VS_CC *VSGetVapourSynthAPI)(int version);

/* Plugin, function and filter related */
typedef void (VS_CC *VSPublicFunction)(const VSMap *in, VSMap *out, void *userData, VSCore *core, const VSAPI *vsapi);
typedef void (VS_CC *VSInitPlugin)(VSPlugin *plugin, const VSPLUGINAPI *vspapi);
typedef void (VS_CC *VSFreeFunctionData)(void *userData);
typedef const VSFrame *(VS_CC *VSFilterGetFrame)(int n, int activationReason, void *instanceData, void **frameData, VSFrameContext *frameCtx, VSCore *core, const VSAPI *vsapi);
typedef void (VS_CC *VSFilterFree)(void *instanceData, VSCore *core, const VSAPI *vsapi);

/* Other */
typedef void (VS_CC *VSFrameDoneCallback)(void *userData, const VSFrame *f, int n, VSNode *node, const char *errorMsg);
typedef void (VS_CC *VSLogHandler)(int msgType, const char *msg, void *userData);
typedef void (VS_CC *VSLogHandlerFree)(void *userData);

typedef struct VSPLUGINAPI {
    int (VS_CC *getAPIVersion)(void) VS_NOEXCEPT; /* returns VAPOURSYNTH_API_VERSION of the library */
    int (VS_CC *configPlugin)(const char *identifier, const char *pluginNamespace, const char *name, int pluginVersion, int apiVersion, int flags, VSPlugin *plugin) VS_NOEXCEPT; /* use the VS_MAKE_VERSION macro for pluginVersion */
    int (VS_CC *registerFunction)(const char *name, const char *args, const char *returnType, VSPublicFunction argsFunc, void *functionData, VSPlugin *plugin) VS_NOEXCEPT; /* non-zero return value on success  */
} VSPLUGINAPI;

typedef struct VSFilterDependency {
    VSNode *source;
    int requestPattern; /* VSRequestPattern */
} VSFilterDependency;

#if VAPOURSYNTH_API_MINOR >= 4
/* Tiled filters, frame maps and plane maps, added in API 4.4: see createTiledVideoFilter,
 * createFrameMapVideoFilter and createPlaneMapVideoFilter.
 *
 * A tiled filter computes output rows from rows of its inputs and declares which rows those are.
 * The core then decides how much of each frame exists at once. When a tiled filter's only consumer
 * is another tiled filter and nothing caches its frames, the two can run together in bands of rows
 * that stay in the CPU cache, and the frame between them is never allocated. A tiled filter that
 * several tiled filters read runs together with them in the same way, provided all of them run
 * together for the same frame; its rows are then computed once for all of them. Otherwise the
 * filter produces whole frames, which is the same work a filter made with createVideoFilter does.
 *
 * For every output plane, each input declares a window (VSTileWindow): which of the input's planes
 * is read when rows of that output plane are written, and which rows of it, given as a rate and an
 * offset from the output rows plus the rows read around them. A window that is all zero is the
 * plane of the same number, row for row, which is what most filters read. Inputs may differ from
 * the output in size and format, so a crop, borders and a stack are described the same way, and so
 * is a mask the size of the luma plane that serves subsampled chroma planes. Output frame n is
 * computed from frame n of each input only; frame maps pick other frames. An input whose window
 * names another plane than the one being written can't run together with the filter: it is
 * requested as a frame instead, and the window then only says which of its rows are read.
 *
 * A filter whose output format or size varies, or that asks for it with tfWholeFrames, makes its
 * frames whole instead and never runs together with other filters. Its inputs come as frames of
 * any format and size, process is called once per plane over the whole plane, and each frame's
 * format and size reach beginFrame, which may choose the output's where it varies. That is also
 * the quickest way to port a filter whose kernels expect whole planes (see VSTileBuffer).
 *
 * A filter that reads several planes of a clip to write one gives the clip as an input once for
 * each of them. A filter that needs other frames uses createVideoFilter.
 *
 * A frame map outputs frames of its inputs unchanged except for their properties: output frame n
 * is one frame of one input, chosen by a function of n. Trim, Splice, SelectEvery and the other
 * filters that only reorder frames are frame maps, and so are the ones that only change frame
 * properties. A tiled filter reading a frame map sees through it, so whatever produces the chosen
 * frame can still run together with the tiled filter.
 *
 * A plane map makes each output plane a plane of one of its inputs, unchanged, all at the same
 * frame: ShufflePlanes, SplitPlanes and CopyFrameProps are plane maps. Tiled filters see through
 * them as well, and an input that a plane map only takes properties from costs no pixels when the
 * tiled filter producing it runs together with them.
 *
 * The callbacks of one filter can be called on several threads at the same time, for different
 * frames and also for the same frame, which more than one of its consumers may be computing. So
 * they may read instanceData, but must guard whatever they change in it. What belongs to one frame
 * goes in frameState: every beginFrame call sets its own, and the calls that receive it are never
 * made at the same time. */

/* Some or all rows of one plane. Row r, counted from the top of the plane, starts at
   ptr + (r & mask) * stride, which vsh::tileRow computes. Only the rows a call may read or write
   are guaranteed to be present, and the others alias them, so nothing outside those rows may be
   touched. Within a row the padding up to stride may be read and written as in a frame, and every
   row is aligned like a frame's, to at least 32 bytes. A filter making whole frames always gets a
   mask of all ones: its buffers are planes laid out like a frame's, so kernels written for frames
   can take ptr and stride as they are. */
typedef struct VSTileBuffer {
    uint8_t *ptr;
    ptrdiff_t stride;
    unsigned mask;
} VSTileBuffer;

/* The rows one process call writes. */
typedef struct VSTileRegion {
    int plane;
    int width; /* of the plane, in pixels */
    int height; /* of the plane, in rows */
    int rowStart; /* the first row to write */
    int rowEnd; /* one past the last row to write */
    const VSVideoFormat *format; /* of the frame being written, which varies from frame to frame where the output's format does */
} VSTileRegion;

typedef enum VSTiledFilterFlags {
    tfWholeFrames = 1 /* make every frame whole and never run together with other filters, as a filter whose output format or size varies always does; the inputs then come as frames of any format and size */
} VSTiledFilterFlags;

/* Sets the properties of output frame n before any of its pixels exist. Tiled filters, frame maps
   and plane maps share it.

   n            The filter's own frame number. This is not always the requested one: when the core
                runs filters together through a frame map, each filter gets the number of the
                frame of its own that is being made.
   inputInfo,   The format, size and properties of the frames the output frame is made from. For a
   inputProps   tiled filter or a plane map that is frame n of each input, in order. For a frame
                map it is the one frame mapFrame chose.
   outputInfo   Starts as the output's video info with the format and size of the frame being
                made. Where the output's format or size varies they are those of inputInfo[0] (for
                a plane map, of the input giving the planes), and a tiled filter may change them to
                choose its frame's. Nothing else in it may be changed.
   outputProps  Starts as a copy of inputProps[0].
   frameState   Where a tiled filter leaves its per frame state, which every process call of the
                frame and endFrame receive. NULL for a frame map or a plane map, which have
                neither.

   Must give the same result for the same n, inputInfo and inputProps: when the core runs filters
   together it is called inside another filter's frame request, once for every request of a frame
   that nothing caches, which can be on several threads at the same time for the same n. Returns
   non-zero on success. On failure it writes a message to errorMessage (errorMessageSize bytes) and
   the frame fails with it. */
typedef int (VS_CC *VSFilterBeginFrame)(int n, const VSVideoInfo *const *inputInfo, VSVideoInfo *outputInfo, const VSMap *const *inputProps, VSMap *outputProps, void **frameState, void *instanceData, char *errorMessage, int errorMessageSize, VSCore *core, const VSAPI *vsapi);
/* Writes rows [region->rowStart, region->rowEnd) of plane region->plane to dst.

   src has one buffer per input, holding the plane that input's window for this output plane names,
   with its rows numbered in that plane; its ptr is NULL when the window names none. Only the rows
   the window maps rowStart to rowEnd to may be read, and of those only the ones inside the plane:
   rows past its top or bottom never exist. A filter wanting a row past an edge clamps the row
   number to the plane, which lands on a row it may read whenever it may read any. Mirroring the
   row number does so only when the halo on the other side reaches the mirrored row.

   The calls for one frame may come in any order and never write a row twice. They are made one at
   a time, so they may write to frameState. When the core runs filters together it skips what
   nothing reads, both whole planes of a filter and rows of a plane, so not every row of every
   plane is necessarily written.

   A filter making whole frames gets each plane in one call and may read any row of its input
   planes; ptr is NULL for a plane an input doesn't have.

   Must not fail and must not call the API: it runs inside other filters' frame requests when the
   core runs filters together. What can fail, such as allocating scratch memory, belongs in
   beginFrame, which knows each frame's format and size. */
typedef void (VS_CC *VSTiledFilterProcess)(const VSTileRegion *region, const VSTileBuffer *src, const VSTileBuffer *dst, void *frameState, void *instanceData);
/* Releases what beginFrame put in *frameState. Called once after every successful beginFrame,
   also when the frame fails later. */
typedef void (VS_CC *VSTiledFilterEndFrame)(void *frameState, void *instanceData);

/* The rows of one input that are read when rows of one output plane are written. Writing rows
   [a, b) reads rows
   [floor(a * rateNum / rateDen) + offset - haloTop, ceil(b * rateNum / rateDen) + offset + haloBottom)
   of one of the input's planes, as far as that plane has them, which may be none. A window that
   is all zero is the plane of the same number, row for row. */
typedef struct VSTileWindow {
    /* Which plane of the input to read while writing this output plane:
        0: the one with the same number (Y for Y, U for U, V for V)
        1: always the first (Y, R or gray)
        2: always the second (U or G)
        3: always the third (V or B)
       -1: none, src[i].ptr is NULL */
    int plane;
    int offset; /* in the input plane's rows, may be negative */
    int rateNum; /* input rows per output row, rateNum / rateDen with both positive; 0 and 0 mean 1 */
    int rateDen;
    int haloTop; /* rows read above the mapped ones; more than the input plane's height means all of it */
    int haloBottom; /* the same below */
} VSTileWindow;

/* An input of a tiled filter and what writing each output plane reads of it. */
typedef struct VSTileInput {
    VSNode *node; /* a CPU resident video node */
    VSTileWindow windows[3]; /* per output plane; ignored for a plane that is passed through */
} VSTileInput;

typedef struct VSTiledFilterDesc {
    const VSVideoInfo *vi; /* the output; when its format or size varies the filter makes whole frames, as with tfWholeFrames */
    /* At least one. Each has a constant format and size and every plane its windows name. A filter
       making whole frames takes inputs of any format and size instead: only the planes passed
       through must then match the output's, which is checked frame by frame. */
    const VSTileInput *inputs;
    int numInputs;
    /* Bit p set: output plane p is plane p of an input, unchanged, and is never processed. That
       input's plane p must have the output plane's size and store its samples like the output
       (same sample type and bytes per sample, as for newVideoFrame2). */
    int passthroughPlanes;
    int passthroughInput[3]; /* per plane passed through, the index of the input it comes from */
    int flags; /* VSTiledFilterFlags */
    VSFilterBeginFrame beginFrame; /* NULL: the output properties are the first input's */
    VSTiledFilterProcess process; /* may only be NULL when every plane is passed through */
    VSTiledFilterEndFrame endFrame; /* may be NULL */
    VSFilterFree free; /* may be NULL, called like for createVideoFilter, not called when creation fails */
    void *instanceData;
} VSTiledFilterDesc;

/* Says which input frame output frame n of a frame map is; n is always one of the output's frames.
   Sets *input to the index of the input the frame comes from, which is 0 on entry, and returns
   the frame's number in that input. A number past either end of the input is clamped to it, as
   requestFrameFilter does. Must not fail, must not call the API and must give the same answer
   every time it is asked about the same n, also on several threads at the same time. */
typedef int (VS_CC *VSFilterMapFrame)(int n, int *input, void *instanceData);

typedef struct VSFrameMapFilterDesc {
    const VSVideoInfo *vi; /* the output; where its format or size is constant, every input must have that format or size */
    const VSFilterDependency *inputs; /* at least one; video nodes, all CPU resident or all GPU resident, each with the request pattern mapFrame follows */
    int numInputs;
    VSFilterMapFrame mapFrame; /* NULL: output frame n is frame n of the first input */
    VSFilterBeginFrame beginFrame; /* NULL: the output properties are those of the frame mapFrame chose */
    VSFilterFree free; /* may be NULL, called like for createVideoFilter, not called when creation fails */
    void *instanceData;
} VSFrameMapFilterDesc;

typedef struct VSPlaneMapFilterDesc {
    /* The output. Its format and size may only vary when one input gives every plane, each as its
       plane of the same number; every frame then has the format and size of that input's frame. */
    const VSVideoInfo *vi;
    VSNode *const *inputs; /* at least one; distinct video nodes. Output frame n is made from frame n of each, and input 0's frame gives the properties */
    int numInputs;
    /* Per output plane, the index of the input it comes from. The inputs that give planes have a
       constant format and size, unless the output varies, and are all CPU resident or all GPU
       resident; the node is resident where they are. */
    int planeInput[3];
    /* Per output plane, which plane of that input it is. That plane must have the output plane's
       size and store its samples like the output. */
    int planeSource[3];
    VSFilterBeginFrame beginFrame; /* NULL: the output properties are input 0's */
    VSFilterFree free; /* may be NULL, called like for createVideoFilter, not called when creation fails */
    void *instanceData;
} VSPlaneMapFilterDesc;
#endif

struct VSAPI {
    /* Audio and video filter related including nodes */
    void (VS_CC *createVideoFilter)(VSMap *out, const char *name, const VSVideoInfo *vi, VSFilterGetFrame getFrame, VSFilterFree free, int filterMode, const VSFilterDependency *dependencies, int numDeps, void *instanceData, VSCore *core) VS_NOEXCEPT; /* output nodes are appended to the clip key in the out map */
    VSNode *(VS_CC *createVideoFilter2)(const char *name, const VSVideoInfo *vi, VSFilterGetFrame getFrame, VSFilterFree free, int filterMode, const VSFilterDependency *dependencies, int numDeps, void *instanceData, VSCore *core) VS_NOEXCEPT; /* same as createVideoFilter but returns a pointer to the VSNode directly or NULL on failure */
    void (VS_CC *createAudioFilter)(VSMap *out, const char *name, const VSAudioInfo *ai, VSFilterGetFrame getFrame, VSFilterFree free, int filterMode, const VSFilterDependency *dependencies, int numDeps, void *instanceData, VSCore *core) VS_NOEXCEPT; /* output nodes are appended to the clip key in the out map */
    VSNode *(VS_CC *createAudioFilter2)(const char *name, const VSAudioInfo *ai, VSFilterGetFrame getFrame, VSFilterFree free, int filterMode, const VSFilterDependency *dependencies, int numDeps, void *instanceData, VSCore *core) VS_NOEXCEPT; /* same as createAudioFilter but returns a pointer to the VSNode directly or NULL on failure */
    int (VS_CC *setLinearFilter)(VSNode *node) VS_NOEXCEPT; /* Use right after create*Filter*, sets the correct cache mode for using the cacheFrame API and returns the recommended upper number of additional frames to cache per request */
    void (VS_CC *setCacheMode)(VSNode *node, int mode) VS_NOEXCEPT; /* VSCacheMode, changing the cache mode also resets all options to their default */
    void (VS_CC *setCacheOptions)(VSNode *node, int fixedSize, int maxSize, int maxHistorySize) VS_NOEXCEPT; /* passing -1 means no change */

    void (VS_CC *freeNode)(VSNode *node) VS_NOEXCEPT;
    VSNode *(VS_CC *addNodeRef)(VSNode *node) VS_NOEXCEPT;
    int (VS_CC *getNodeType)(VSNode *node) VS_NOEXCEPT; /* returns VSMediaType */
    const VSVideoInfo *(VS_CC *getVideoInfo)(VSNode *node) VS_NOEXCEPT;
    const VSAudioInfo *(VS_CC *getAudioInfo)(VSNode *node) VS_NOEXCEPT;

    /* Frame related functions */
    VSFrame *(VS_CC *newVideoFrame)(const VSVideoFormat *format, int width, int height, const VSFrame *propSrc, VSCore *core) VS_NOEXCEPT;
    VSFrame *(VS_CC *newVideoFrame2)(const VSVideoFormat *format, int width, int height, const VSFrame **planeSrc, const int *planes, const VSFrame *propSrc, VSCore *core) VS_NOEXCEPT; /* same as newVideoFrame but allows the specified planes to be effectively copied from the source frames, can also be used with GPU frames, returns NULL when the non-NULL planeSrc entries do not all have the same residency */
    VSFrame *(VS_CC *newAudioFrame)(const VSAudioFormat *format, int numSamples, const VSFrame *propSrc, VSCore *core) VS_NOEXCEPT;
    VSFrame *(VS_CC *newAudioFrame2)(const VSAudioFormat *format, int numSamples, const VSFrame **channelSrc, const int *channels, const VSFrame *propSrc, VSCore *core) VS_NOEXCEPT; /* same as newAudioFrame but allows the specified channels to be effectively copied from the source frames */
    void (VS_CC *freeFrame)(const VSFrame *f) VS_NOEXCEPT;
    const VSFrame *(VS_CC *addFrameRef)(const VSFrame *f) VS_NOEXCEPT;
    VSFrame *(VS_CC *copyFrame)(const VSFrame *f, VSCore *core) VS_NOEXCEPT; /* Create a copy of a frame with COW semantics for the planes and property set independently, if used on a GPU frame the planes remain read-only */
    const VSMap *(VS_CC *getFramePropertiesRO)(const VSFrame *f) VS_NOEXCEPT;
    VSMap *(VS_CC *getFramePropertiesRW)(VSFrame *f) VS_NOEXCEPT; /* nodes and functions cannot be stored in frame properties: the map setters fail on this map */

    ptrdiff_t (VS_CC *getStride)(const VSFrame *f, int plane) VS_NOEXCEPT;
    const uint8_t *(VS_CC *getReadPtr)(const VSFrame *f, int plane) VS_NOEXCEPT; /* Always NULL on GPU frames */
    uint8_t *(VS_CC *getWritePtr)(VSFrame *f, int plane) VS_NOEXCEPT; /* Calling this function invalidates previously gotten read pointers to the same frame, always NULL on GPU frames */

    const VSVideoFormat *(VS_CC *getVideoFrameFormat)(const VSFrame *f) VS_NOEXCEPT;
    const VSAudioFormat *(VS_CC *getAudioFrameFormat)(const VSFrame *f) VS_NOEXCEPT;
    int (VS_CC *getFrameType)(const VSFrame *f) VS_NOEXCEPT; /* returns VSMediaType */
    int (VS_CC *getFrameWidth)(const VSFrame *f, int plane) VS_NOEXCEPT;
    int (VS_CC *getFrameHeight)(const VSFrame *f, int plane) VS_NOEXCEPT;
    int (VS_CC *getFrameLength)(const VSFrame *f) VS_NOEXCEPT; /* returns the number of samples for audio frames */

    /* General format functions  */
    int (VS_CC *getVideoFormatName)(const VSVideoFormat *format, char *buffer) VS_NOEXCEPT; /* up to 32 characters including terminating null may be written to the buffer, non-zero return value on success */
    int (VS_CC *getAudioFormatName)(const VSAudioFormat *format, char *buffer) VS_NOEXCEPT; /* up to 32 characters including terminating null may be written to the buffer, non-zero return value on success */
    int (VS_CC *queryVideoFormat)(VSVideoFormat *format, int colorFamily, int sampleType, int bitsPerSample, int subSamplingW, int subSamplingH, VSCore *core) VS_NOEXCEPT; /* non-zero return value on success */
    int (VS_CC *queryAudioFormat)(VSAudioFormat *format, int sampleType, int bitsPerSample, uint64_t channelLayout, VSCore *core) VS_NOEXCEPT; /* non-zero return value on success */
    uint32_t (VS_CC *queryVideoFormatID)(int colorFamily, int sampleType, int bitsPerSample, int subSamplingW, int subSamplingH, VSCore *core) VS_NOEXCEPT; /* returns 0 on failure */
    int (VS_CC *getVideoFormatByID)(VSVideoFormat *format, uint32_t id, VSCore *core) VS_NOEXCEPT; /* non-zero return value on success */

    /* Frame request and filter getframe functions */
    const VSFrame *(VS_CC *getFrame)(int n, VSNode *node, char *errorMsg, int bufSize) VS_NOEXCEPT; /* only for external applications using the core as a library or for requesting frames in a filter constructor, do not use inside a filter's getframe function */
    void (VS_CC *getFrameAsync)(int n, VSNode *node, VSFrameDoneCallback callback, void *userData) VS_NOEXCEPT; /* only for external applications using the core as a library or for requesting frames in a filter constructor, do not use inside a filter's getframe function */
    const VSFrame *(VS_CC *getFrameFilter)(int n, VSNode *node, VSFrameContext *frameCtx) VS_NOEXCEPT; /* only use inside a filter's getframe function, n is clamped like in requestFrameFilter */
    void (VS_CC *requestFrameFilter)(int n, VSNode *node, VSFrameContext *frameCtx) VS_NOEXCEPT; /* only use inside a filter's getframe function, n is clamped to the clip so the first and last frame's neighbours can be requested without checking */
    void (VS_CC *releaseFrameEarly)(VSNode *node, int n, VSFrameContext *frameCtx) VS_NOEXCEPT; /* only use inside a filter's getframe function, unless this function is called a requested frame is kept in memory until the end of processing the current frame */
    void (VS_CC *cacheFrame)(const VSFrame *frame, int n, VSFrameContext *frameCtx) VS_NOEXCEPT; /* used to store intermediate frames in cache, useful for filters where random access is slow, must call setLinearFilter on the node before using or the result is undefined  */
    void (VS_CC *setFilterError)(const char *errorMessage, VSFrameContext *frameCtx) VS_NOEXCEPT; /* used to signal errors in the filter getframe function */

    /* External functions */
    VSFunction *(VS_CC *createFunction)(VSPublicFunction func, void *userData, VSFreeFunctionData free, VSCore *core) VS_NOEXCEPT;
    void (VS_CC *freeFunction)(VSFunction *f) VS_NOEXCEPT;
    VSFunction *(VS_CC *addFunctionRef)(VSFunction *f) VS_NOEXCEPT;
    void (VS_CC *callFunction)(VSFunction *func, const VSMap *in, VSMap *out) VS_NOEXCEPT;

    /* Map and property access functions */
    VSMap *(VS_CC *createMap)(void) VS_NOEXCEPT;
    void (VS_CC *freeMap)(VSMap *map) VS_NOEXCEPT;
    void (VS_CC *clearMap)(VSMap *map) VS_NOEXCEPT;
    void (VS_CC *copyMap)(const VSMap *src, VSMap *dst) VS_NOEXCEPT; /* copies all values in src to dst, if a key already exists in dst it's replaced; copying a node or function into a frame's property map is a fatal error */

    void (VS_CC *mapSetError)(VSMap *map, const char *errorMessage) VS_NOEXCEPT; /* used to signal errors outside filter getframe function */
    const char *(VS_CC *mapGetError)(const VSMap *map) VS_NOEXCEPT; /* used to query errors, returns 0 if no error */

    int (VS_CC *mapNumKeys)(const VSMap *map) VS_NOEXCEPT;
    const char *(VS_CC *mapGetKey)(const VSMap *map, int index) VS_NOEXCEPT;
    int (VS_CC *mapDeleteKey)(VSMap *map, const char *key) VS_NOEXCEPT;
    int (VS_CC *mapNumElements)(const VSMap *map, const char *key) VS_NOEXCEPT; /* returns -1 if a key doesn't exist */
    int (VS_CC *mapGetType)(const VSMap *map, const char *key) VS_NOEXCEPT; /* returns VSPropertyType */
    int (VS_CC *mapSetEmpty)(VSMap *map, const char *key, int type) VS_NOEXCEPT; /* fails for node and function types on a frame's property map */

    int64_t (VS_CC *mapGetInt)(const VSMap *map, const char *key, int index, int *error) VS_NOEXCEPT;
    int (VS_CC *mapGetIntSaturated)(const VSMap *map, const char *key, int index, int *error) VS_NOEXCEPT;
    const int64_t *(VS_CC *mapGetIntArray)(const VSMap *map, const char *key, int *error) VS_NOEXCEPT;
    int (VS_CC *mapSetInt)(VSMap *map, const char *key, int64_t i, int append) VS_NOEXCEPT;
    int (VS_CC *mapSetIntArray)(VSMap *map, const char *key, const int64_t *i, int size) VS_NOEXCEPT;

    double (VS_CC *mapGetFloat)(const VSMap *map, const char *key, int index, int *error) VS_NOEXCEPT;
    float (VS_CC *mapGetFloatSaturated)(const VSMap *map, const char *key, int index, int *error) VS_NOEXCEPT;
    const double *(VS_CC *mapGetFloatArray)(const VSMap *map, const char *key, int *error) VS_NOEXCEPT;
    int (VS_CC *mapSetFloat)(VSMap *map, const char *key, double d, int append) VS_NOEXCEPT;
    int (VS_CC *mapSetFloatArray)(VSMap *map, const char *key, const double *d, int size) VS_NOEXCEPT;

    const char *(VS_CC *mapGetData)(const VSMap *map, const char *key, int index, int *error) VS_NOEXCEPT;
    int (VS_CC *mapGetDataSize)(const VSMap *map, const char *key, int index, int *error) VS_NOEXCEPT;
    int (VS_CC *mapGetDataTypeHint)(const VSMap *map, const char *key, int index, int *error) VS_NOEXCEPT; /* returns VSDataTypeHint */
    int (VS_CC *mapSetData)(VSMap *map, const char *key, const char *data, int size, int type, int append) VS_NOEXCEPT;

    VSNode *(VS_CC *mapGetNode)(const VSMap *map, const char *key, int index, int *error) VS_NOEXCEPT;
    int (VS_CC *mapSetNode)(VSMap *map, const char *key, VSNode *node, int append) VS_NOEXCEPT; /* returns 0 on success; fails on a frame's property map, nodes cannot be stored in frame properties */
    int (VS_CC *mapConsumeNode)(VSMap *map, const char *key, VSNode *node, int append) VS_NOEXCEPT; /* always consumes the reference, even on error; fails on a frame's property map */

    const VSFrame *(VS_CC *mapGetFrame)(const VSMap *map, const char *key, int index, int *error) VS_NOEXCEPT;
    int (VS_CC *mapSetFrame)(VSMap *map, const char *key, const VSFrame *f, int append) VS_NOEXCEPT; /* returns 0 on success */
    int (VS_CC *mapConsumeFrame)(VSMap *map, const char *key, const VSFrame *f, int append) VS_NOEXCEPT; /* always consumes the reference, even on error */

    VSFunction *(VS_CC *mapGetFunction)(const VSMap *map, const char *key, int index, int *error) VS_NOEXCEPT;
    int (VS_CC *mapSetFunction)(VSMap *map, const char *key, VSFunction *func, int append) VS_NOEXCEPT; /* returns 0 on success; fails on a frame's property map, functions cannot be stored in frame properties */
    int (VS_CC *mapConsumeFunction)(VSMap *map, const char *key, VSFunction *func, int append) VS_NOEXCEPT; /* always consumes the reference, even on error; fails on a frame's property map */

    /* Plugin and plugin function related */
    int (VS_CC *registerFunction)(const char *name, const char *args, const char *returnType, VSPublicFunction argsFunc, void *functionData, VSPlugin *plugin) VS_NOEXCEPT; /* non-zero return value on success  */
    VSPlugin *(VS_CC *getPluginByID)(const char *identifier, VSCore *core) VS_NOEXCEPT;
    VSPlugin *(VS_CC *getPluginByNamespace)(const char *ns, VSCore *core) VS_NOEXCEPT;
    VSPlugin *(VS_CC *getNextPlugin)(VSPlugin *plugin, VSCore *core) VS_NOEXCEPT; /* pass NULL to get the first plugin  */
    const char *(VS_CC *getPluginName)(VSPlugin *plugin) VS_NOEXCEPT;
    const char *(VS_CC *getPluginID)(VSPlugin *plugin) VS_NOEXCEPT;
    const char *(VS_CC *getPluginNamespace)(VSPlugin *plugin) VS_NOEXCEPT;
    VSPluginFunction *(VS_CC *getNextPluginFunction)(VSPluginFunction *func, VSPlugin *plugin) VS_NOEXCEPT; /* pass NULL to get the first plugin function  */
    VSPluginFunction *(VS_CC *getPluginFunctionByName)(const char *name, VSPlugin *plugin) VS_NOEXCEPT;
    const char *(VS_CC *getPluginFunctionName)(VSPluginFunction *func) VS_NOEXCEPT;
    const char *(VS_CC *getPluginFunctionArguments)(VSPluginFunction *func) VS_NOEXCEPT; /* returns an argument format string */
    const char *(VS_CC *getPluginFunctionReturnType)(VSPluginFunction *func) VS_NOEXCEPT; /* returns an argument format string */
    const char *(VS_CC *getPluginPath)(const VSPlugin *plugin) VS_NOEXCEPT; /* the full path to the loaded library file containing the plugin entry point */
    int (VS_CC *getPluginVersion)(const VSPlugin *plugin) VS_NOEXCEPT;
    VSMap *(VS_CC *invoke)(VSPlugin *plugin, const char *name, const VSMap *args) VS_NOEXCEPT; /* user must free the returned VSMap */

    /* Core and information */
    VSCore *(VS_CC *createCore)(int flags) VS_NOEXCEPT; /* flags uses the VSCoreCreationFlags enum */
    void (VS_CC *freeCore)(VSCore *core) VS_NOEXCEPT; /* only call this function after all node, frame and function references belonging to the core have been freed, references that erroneously outlive the core must at least be released one at a time and not concurrently from multiple threads */
    int64_t (VS_CC *setMaxCacheSize)(int64_t bytes, VSCore *core) VS_NOEXCEPT; /* the total cache size at which vapoursynth more aggressively tries to reclaim memory, it is not a hard limit */
    int (VS_CC *setThreadCount)(int threads, VSCore *core) VS_NOEXCEPT; /* setting threads to 0 means automatic detection */
    void (VS_CC *getCoreInfo)(VSCore *core, VSCoreInfo *info) VS_NOEXCEPT;
    int (VS_CC *getAPIVersion)(void) VS_NOEXCEPT;

    /* Message handler */
    void (VS_CC *logMessage)(int msgType, const char *msg, VSCore *core) VS_NOEXCEPT;
    VSLogHandle *(VS_CC *addLogHandler)(VSLogHandler handler, VSLogHandlerFree free, void *userData, VSCore *core) VS_NOEXCEPT; /* free and userData can be NULL, returns a handle for removeLogHandler; handlers run one at a time in logging order, not necessarily on the logging thread, may call logMessage and add or remove handlers (themselves included) but must never call freeCore or wait for frame requests since they may run on a worker thread */
    int (VS_CC *removeLogHandler)(VSLogHandle *handle, VSCore *core) VS_NOEXCEPT; /* returns non-zero if removed, once any call of it on another thread has returned and its free function has run; callable from inside the handler, which must then not touch userData afterwards */
    
    /* Added in API 4.1, mostly graph and node inspection, PLEASE DON'T USE INSIDE FILTERS */
#if VAPOURSYNTH_API_MINOR >= 1
    /* Additional cache management to free memory */
    void (VS_CC *clearNodeCache)(VSNode *node) VS_NOEXCEPT; /* clears the cache of the specified node */
    /* Clears all caches belonging to the specified core. On a core with GPU resident nodes
       this also reaps what the exec pools retained, drops idle transfer staging and hands
       every fully idle allocator block back to the driver, so the VRAM is returned to the
       system rather than only to the core's own free lists. */
    void (VS_CC *clearCoreCaches)(VSCore *core) VS_NOEXCEPT;

    /* Basic node information */
    const char *(VS_CC *getNodeName)(VSNode *node) VS_NOEXCEPT; /* the name passed to create*Filter */
    int (VS_CC *getNodeFilterMode)(VSNode *node) VS_NOEXCEPT; /* returns VSFilterMode */
    int (VS_CC *getNumNodeDependencies)(VSNode *node) VS_NOEXCEPT;
    const VSFilterDependency *(VS_CC *getNodeDependency)(VSNode *node, int index) VS_NOEXCEPT;

    /* Node timing functions */
    int (VS_CC *getCoreNodeTiming)(VSCore *core) VS_NOEXCEPT; /* non-zero when filter timing is enabled */
    void (VS_CC *setCoreNodeTiming)(VSCore *core, int enable) VS_NOEXCEPT; /* non-zero enables filter timing, note that disabling simply stops the counters from incrementing */
    int64_t (VS_CC *getNodeProcessingTime)(VSNode *node, int reset) VS_NOEXCEPT; /* time spent processing frames in nanoseconds, which for a tiled filter includes the filters whose rows were computed together with its own; reset sets the counter to 0 again */
    int64_t (VS_CC *getFreedNodeProcessingTime)(VSCore *core, int reset) VS_NOEXCEPT; /* time spent processing frames in nanoseconds in all destroyed nodes, reset sets the counter to 0 again */
#endif

    /* Added in API 4.2 */
#if VAPOURSYNTH_API_MINOR >= 2
    void (VS_CC *getCoreInfo2)(VSCore *core, VSCoreInfo2 *info) VS_NOEXCEPT;
#endif

    /* Added in API 4.3 */
#if VAPOURSYNTH_API_MINOR >= 3
    void (VS_CC *createVideoFilterEx)(VSMap *out, const char *name, const VSVideoInfo *vi, VSFilterGetFrame getFrame, VSFilterFree free, int filterMode, int flags, const VSFilterDependency *dependencies, int numDeps, void *instanceData, VSCore *core) VS_NOEXCEPT; /* same as createVideoFilter plus VSFilterFlags; unknown flags are an error */
    VSNode *(VS_CC *createVideoFilterEx2)(const char *name, const VSVideoInfo *vi, VSFilterGetFrame getFrame, VSFilterFree free, int filterMode, int flags, const VSFilterDependency *dependencies, int numDeps, void *instanceData, VSCore *core) VS_NOEXCEPT; /* same as createVideoFilter2 plus VSFilterFlags; unknown flags return NULL */
    const VSVULKANAPI *(VS_CC *getVulkanAPI)(void) VS_NOEXCEPT; /* see VSVulkan4.h; never NULL, it is versioned by the core API and getAPIVersion answers which one you got */
    int (VS_CC *getNodeResidency)(VSNode *node) VS_NOEXCEPT; /* returns VSNodeResidency; nrGPU when the node was created with ffGPUOutput */
    int (VS_CC *getFrameResidency)(const VSFrame *frame) VS_NOEXCEPT; /* returns VSNodeResidency */
#endif

    /* Added in API 4.4 */
#if VAPOURSYNTH_API_MINOR >= 4
    void (VS_CC *createTiledVideoFilter)(VSMap *out, const char *name, const VSTiledFilterDesc *desc, VSCore *core) VS_NOEXCEPT; /* see VSTiledFilterDesc; the node is appended to the clip key in out, errors are set on out */
    VSNode *(VS_CC *createTiledVideoFilter2)(const char *name, const VSTiledFilterDesc *desc, VSCore *core) VS_NOEXCEPT; /* same as createTiledVideoFilter but returns the node, or NULL on failure */
    void (VS_CC *createFrameMapVideoFilter)(VSMap *out, const char *name, const VSFrameMapFilterDesc *desc, VSCore *core) VS_NOEXCEPT; /* see VSFrameMapFilterDesc; the node has the residency of its inputs and is appended to the clip key in out, errors are set on out */
    VSNode *(VS_CC *createFrameMapVideoFilter2)(const char *name, const VSFrameMapFilterDesc *desc, VSCore *core) VS_NOEXCEPT; /* same as createFrameMapVideoFilter but returns the node, or NULL on failure */
    void (VS_CC *createPlaneMapVideoFilter)(VSMap *out, const char *name, const VSPlaneMapFilterDesc *desc, VSCore *core) VS_NOEXCEPT; /* see VSPlaneMapFilterDesc; the node is appended to the clip key in out, errors are set on out */
    VSNode *(VS_CC *createPlaneMapVideoFilter2)(const char *name, const VSPlaneMapFilterDesc *desc, VSCore *core) VS_NOEXCEPT; /* same as createPlaneMapVideoFilter but returns the node, or NULL on failure */

#if defined(VS_GRAPH_API)
    /* !!! Experimental/expensive graph information, these function require both the major and minor version to match exactly when using them !!!
     * 
     * These functions only exist to retrieve internal details for debug purposes and graph visualization
     * They will only only work properly when used on a core created with ccfEnableGraphInspection and are
     * not safe to use concurrently with frame requests or other API functions. Because of this they are
     * unsuitable for use in plugins and filters.
     */

    const char *(VS_CC *getNodeCreationFunctionName)(VSNode *node, int level) VS_NOEXCEPT; /* level=0 returns the name of the function that created the filter, specifying a higher level will retrieve the function above that invoked it or NULL if a non-existent level is requested */
    const char *(VS_CC *getNodeCreationPluginID)(VSNode *node, int level) VS_NOEXCEPT; /* the identifier of the plugin the function at the same level belongs to, NULL if a non-existent level is requested */
    const char *(VS_CC *getNodeCreationPluginNS)(VSNode *node, int level) VS_NOEXCEPT; /* the namespace of the plugin the function at the same level belongs to, NULL if a non-existent level is requested */
    const VSMap *(VS_CC *getNodeCreationFunctionArguments)(VSNode *node, int level) VS_NOEXCEPT; /* level=0 returns a copy of the arguments passed to the function that created the filter, owned by the node and not to be freed, returns NULL if a non-existent level is requested */
    VSMap *(VS_CC *getTiledPlan)(VSNode *node, int n) VS_NOEXCEPT; /* describes how frame n of a tiled filter's node would be made: which filters would be computed together with it, and why each of the others would not. Requests and computes nothing and needs no ccfEnableGraphInspection. Returns a new map for the caller to free, see the documentation for its keys, or NULL when node is not a tiled filter's */
    VSMap *(VS_CC *getNodeUnitMembers)(VSNode *node) VS_NOEXCEPT; /* the filters whose rows were computed together with a tiled filter's node while filter timing was on, and whose time getNodeProcessingTime therefore counts as that node's. Returns a new map for the caller to free with two lists: "nodes", in the order they first took part, and "frames", the number of the node's frames each took part in. Both are empty for any other node, and are reset along with the node's processing time */
#endif
#endif
};

VS_API(const VSAPI *) getVapourSynthAPI(int version) VS_NOEXCEPT;

#endif /* VAPOURSYNTH4_H */
