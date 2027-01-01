VapourSynth4.h
==============

Table of contents
#################

Introduction_


Macros_
   VS_CC_

   VS_EXTERNAL_API_

   VAPOURSYNTH_API_MAJOR_

   VAPOURSYNTH_API_MINOR_

   VAPOURSYNTH_API_LATEST_MINOR_

   VAPOURSYNTH_API_VERSION_

   VS_USE_API_MINOR_

   VS_AUDIO_FRAME_SAMPLES_

   VS_MAKE_VERSION_


Enums_
   VSColorFamily_

   VSSampleType_

   VSPresetVideoFormat_

   VSFilterMode_

   VSFilterFlags_

   VSNodeResidency_

   VSMediaType_

   VSAudioChannels_

   VSPropertyType_

   VSMapPropertyError_

   VSMapAppendMode_

   VSActivationReason_

   VSMessageType_

   VSCoreCreationFlags_

   VSPluginConfigFlags_

   VSDataTypeHint_

   VSRequestPattern_

   VSCacheMode_

   VSTiledFilterFlags_


Structs_
   VSFrame_

   VSNode_

   VSCore_

   VSPlugin_

   VSPluginFunction_

   VSFunction_

   VSMap_

   VSLogHandle_

   VSFrameContext_

   VSVideoFormat_

   VSVideoInfo_

   VSAudioFormat_

   VSAudioInfo_

   VSCoreInfo_

   VSCoreInfo2_

   VSFilterDependency_

   VSTileBuffer_

   VSTileRegion_

   VSTileWindow_

   VSTileInput_

   VSTiledFilterDesc_

   VSFrameMapFilterDesc_

   VSPlaneMapFilterDesc_

   VSPLUGINAPI_

   VSAPI_

      * Functions that deal with the core:

        * createCore_

        * freeCore_

        * setMaxCacheSize_

        * setThreadCount_

        * clearCoreCaches_

        * getCoreInfo_

        * getCoreInfo2_

        * getAPIVersion_

        * getVulkanAPI_

        * getNodeResidency_

        * getFrameResidency_

      * Functions that deal with logging:

        * addLogHandler_

        * removeLogHandler_

        * logMessage_

      * Functions that deal with frames:

        * newVideoFrame_

        * newVideoFrame2_

        * newAudioFrame_

        * newAudioFrame2_

        * freeFrame_

        * addFrameRef_

        * copyFrame_

        * getFramePropertiesRO_

        * getFramePropertiesRW_

        * getStride_

        * getReadPtr_

        * getWritePtr_

        * getVideoFrameFormat_

        * getAudioFrameFormat_

        * getFrameType_

        * getFrameWidth_

        * getFrameHeight_

        * getFrameLength_

      * Functions that deal with filters and nodes:

        * createVideoFilter_

        * createVideoFilter2_

        * createVideoFilterEx_

        * createVideoFilterEx2_

        * createTiledVideoFilter_

        * createTiledVideoFilter2_

        * createFrameMapVideoFilter_

        * createFrameMapVideoFilter2_

        * createPlaneMapVideoFilter_

        * createPlaneMapVideoFilter2_

        * createAudioFilter_

        * createAudioFilter2_

        * setLinearFilter_

        * setCacheMode_

        * setCacheOptions_

        * clearNodeCache_

        * freeNode_

        * addNodeRef_

        * getNodeType_

        * getVideoInfo_

        * getAudioInfo_

      * Functions that deal with formats:

        * getVideoFormatName_

        * getAudioFormatName_

        * queryVideoFormat_

        * queryAudioFormat_

        * queryVideoFormatID_

        * getVideoFormatByID_

      * Functions that deal with maps:

        * createMap_

        * freeMap_

        * clearMap_

        * copyMap_

        * mapGetError_

        * mapSetError_

        * mapNumKeys_

        * mapGetKey_

        * mapDeleteKey_

        * mapNumElements_

        * mapGetType_

        * mapSetEmpty_

        * mapGetInt_

        * mapGetIntSaturated_

        * mapGetIntArray_

        * mapSetInt_

        * mapSetIntArray_

        * mapGetFloat_

        * mapGetFloatSaturated_

        * mapGetFloatArray_

        * mapSetFloat_

        * mapSetFloatArray_

        * mapGetData_

        * mapGetDataSize_

        * mapGetDataTypeHint_

        * mapSetData_

        * mapGetNode_

        * mapSetNode_

        * mapConsumeNode_

        * mapGetFrame_

        * mapSetFrame_

        * mapConsumeFrame_

        * mapGetFunction_

        * mapSetFunction_

        * mapConsumeFunction_

      * Functions that deal with plugins and plugin functions:

        * registerFunction_

        * getPluginByID_

        * getPluginByNamespace_

        * getNextPlugin_

        * getPluginName_

        * getPluginID_

        * getPluginNamespace_

        * getNextPluginFunction_

        * getPluginFunctionByName_

        * getPluginFunctionName_

        * getPluginFunctionArguments_

        * getPluginFunctionReturnType_

        * getPluginPath_

        * getPluginVersion_

        * invoke_

      * Functions that deal with wrapped external functions:

        * createFunction_

        * freeFunction_

        * addFunctionRef_

        * callFunction_

      * Functions that are used to fetch frames and inside filters:

        * getFrame_

        * getFrameAsync_

        * getFrameFilter_

        * requestFrameFilter_

        * releaseFrameEarly_

        * cacheFrame_

        * setFilterError_

      * Functions that inspect nodes:

        * getNodeName_

        * getNodeFilterMode_

        * getNumNodeDependencies_

        * getNodeDependency_

        * getNodeCreationFunctionName_

        * getNodeCreationPluginID_

        * getNodeCreationPluginNS_

        * getNodeCreationFunctionArguments_

        * getTiledPlan_

        * getNodeUnitMembers_

      * Functions that measure the time spent in filters:

        * getCoreNodeTiming_

        * setCoreNodeTiming_

        * getNodeProcessingTime_

        * getFreedNodeProcessingTime_


Functions_
   getVapourSynthAPI_


`Writing plugins`_
   VSInitPlugin_

   VSFilterGetFrame_

   VSFilterFree_

   `Tiled filters`_

   VSFilterBeginFrame_

   VSTiledFilterProcess_

   VSTiledFilterEndFrame_

   `Frame maps`_

   VSFilterMapFrame_

   `Plane maps`_


Introduction
############

This is VapourSynth's main header file. Plugins and applications that use
the library must include it.

VapourSynth's public API is all C.


Macros
######

VapourSynth4.h defines some preprocessor macros that make the programmer's life
easier. The relevant ones are described below.

VS_CC
-----

The ``VS_CC`` macro expands to the calling convention used by VapourSynth.
All functions meant to be called by VapourSynth must use this macro (a
filter's "init", "getframe", "free" functions, etc).

Example:

.. code-block:: c

   static void VS_CC fooInit(...) { ... }


VS_EXTERNAL_API
---------------

The ``VS_EXTERNAL_API`` macro expands to the platform-specific magic required
for functions exported by shared libraries. It also takes care of adding
``extern "C"`` when needed, and ``VS_CC``.

This macro must be used for a plugin's entry point, like so:

.. code-block:: c

   VS_EXTERNAL_API(void) VapourSynthPluginInit2(...) { ... }


VAPOURSYNTH_API_MAJOR
---------------------

Major API version.


VAPOURSYNTH_API_MINOR
---------------------

The minor API version built against, which VS_USE_API_MINOR_ selects: 0
unless something else is. What later versions add is left out of the header,
and a plugin passing VAPOURSYNTH_API_VERSION_ to configPlugin requires a core
with at least this version.


VAPOURSYNTH_API_LATEST_MINOR
----------------------------

The newest minor API version the header describes. It is bumped when new
functions are added to VSAPI_ or core behavior is noticeably changed.


VAPOURSYNTH_API_VERSION
-----------------------

API version. The high 16 bits are VAPOURSYNTH_API_MAJOR_, the low 16
bits are VAPOURSYNTH_API_MINOR_.


VS_USE_API_MINOR
----------------

Defined before including the header, selects the minor API version to build
against and require of the core, 3 for API 4.3::

   #define VS_USE_API_MINOR 3
   #include <VapourSynth4.h>

Defining VS_USE_LATEST_API instead selects VAPOURSYNTH_API_LATEST_MINOR_,
which makes the plugin require the newest core the header knows about.
VS_USE_API_41, VS_USE_API_42 and VS_USE_API_43 are the older way to select 1 to
3 and keep working; later versions have no such macro. A version the header
does not describe, VS_USE_API_MINOR together with one of the other macros, and
VS_GRAPH_API with an API version from 4.2 on that isn't the newest are compile
errors. Before API 4.2 VS_GRAPH_API declares nothing.


VS_AUDIO_FRAME_SAMPLES
----------------------

The number of audio samples in an audio frame. It is a static number to make it possible to calculate which audio frames are needed to retrieve specific samples.


VS_MAKE_VERSION
---------------

Used to create version numbers. The first argument is the major version and second is the minor.


Enums
#####

.. _VSColorFamily:

enum VSColorFamily
------------------

   * cfUndefined

   * cfGray

   * cfRGB

   * cfYUV


.. _VSSampleType:

enum VSSampleType
-----------------

   * stInteger

   * stFloat


.. _VSPresetVideoFormat:

enum VSPresetVideoFormat
------------------------

   The presets suffixed with H and S have floating point sample type.
   The H and S suffixes stand for half precision and single precision,
   respectively. All formats are planar. See the header for all currently
   defined video format presets.

   * pf\*


.. _VSFilterMode:

enum VSFilterMode
-----------------

   Controls how a filter will be multithreaded, if at all.

   * fmParallel

     Completely parallel execution.
     Multiple threads will call a filter's "getframe" function, to fetch several
     frames in parallel.

   * fmParallelRequests

     For filters that are single-threaded in nature but can request in advance one or
     more frames they need.
     A filter's "getframe" function will be called from multiple threads at a
     time with activation reason arInitial, but only one thread will call it
     with activation reason arAllFramesReady at a time. Calls with arAllFramesReady are not
     guaranteed to be serial, meaning that frame 2 may be requested before frame 1, etc.

   * fmUnordered

     Only one thread can call the filter's "getframe" function at a time.
     Useful for filters that modify or examine their internal state to
     determine which frames to request.

     While the "getframe" function will only run in one thread at a
     time, the calls can happen in any order. For example, it can be
     called with reason arInitial for frame 0, then again with reason
     arInitial for frame 1, then with reason arAllFramesReady for
     frame 0.

   * fmFrameState

     For compatibility with other filtering architectures. DO NOT USE IN NEW FILTERS.
     The filter's "getframe" function only ever gets called from one thread at a
     time. Unlike fmUnordered, only one frame is processed at a time.


.. _VSFilterFlags:

enum VSFilterFlags
------------------

   Flags passed to createVideoFilterEx_. Unknown flags are rejected, so a
   filter never runs on a core that does not understand its declaration.
   Added in API 4.3.

   * ffGPUOutput

     The filter's output frames are GPU resident. Must agree with the
     residency modifier of the return type in the registered signature: a
     ``vnode:gpu`` return requires the flag, a plain ``vnode`` return forbids
     it, and a ``vnode:all`` return allows either, letting the same function
     declare its residency per instance. The core verifies both, and that
     delivered frames match, treating any mismatch as a fatal error. See
     :doc:`../gpufilters`.


.. _VSNodeResidency:

enum VSNodeResidency
--------------------

   Where a node's or frame's pixel data lives, returned by getNodeResidency_
   and getFrameResidency_. Deliberately not folded into VSMediaType_: a GPU
   clip is still video in every way the media type cares about — residency is
   an orthogonal storage property, mirroring how the signature grammar treats
   it as a modifier on ``vnode`` rather than a separate type. Added in API
   4.3.

   * nrCPU

   * nrGPU


.. _VSMediaType:

enum VSMediaType
----------------

   Used to indicate the type of a `VSFrame` or `VSNode` object.

   * mtVideo

   * mtAudio


.. _VSAudioChannels:

enum VSAudioChannels
--------------------

   Audio channel positions as an enum. Mirrors the FFmpeg audio channel constants in older api versions. See the header for all available values.

   * ac\*


.. _VSPropertyType:

enum VSPropertyType
-------------------

   Types of properties that can be stored in a VSMap.

   * ptUnset

   * ptInt

   * ptFloat

   * ptData

   * ptFunction

   * ptVideoNode

   * ptAudioNode

   * ptVideoFrame

   * ptAudioFrame


.. _VSMapPropertyError:

enum VSMapPropertyError
-----------------------

   When a mapGet* function fails, it returns one of these in the *err*
   parameter.

   All errors are non-zero.

   * peSuccess

   * peUnset

     The requested key was not found in the map.

   * peType

     The wrong function was used to retrieve the property. E.g.
     mapGetInt_\ () was used on a property of type ptFloat.

   * peIndex

     The requested index was out of bounds.

   * peError

     The map has the error state set.


.. _VSMapAppendMode:

enum VSMapAppendMode
---------------------

   Controls the behaviour of mapSetInt_\ () and friends.

   * maReplace

     All existing values associated with the key will be replaced with
     the new value.

   * maAppend

     The new value will be appended to the list of existing values
     associated with the key.


.. _VSActivationReason:

enum VSActivationReason
-----------------------

   See VSFilterGetFrame_.

   * arInitial

   * arAllFramesReady

   * arError


.. _VSMessageType:

enum VSMessageType
------------------

   See addLogHandler_\ ().

   * mtDebug

   * mtInformation

   * mtWarning

   * mtCritical

   * mtFatal


.. _VSCoreCreationFlags:

enum VSCoreCreationFlags
------------------------

   Options when creating a core.

   * ccfEnableGraphInspection

      Required to use the graph inspection api functions. Increases memory usage due to the extra information stored.

   * ccfDisableAutoLoading

      Don't autoload any user plugins. Core plugins are always loaded.

   * ccfDisableLibraryUnloading

      Don't unload plugin libraries when the core is destroyed. Due to a small amount of memory leaking every load
      and unload (windows feature, not my fault) of a library this may help in applications with extreme amount of script reloading.

   * ccfEnableFrameRefDebug

      Logs information when frames are allocated and freed and by which filter (if any). The messages are information level.
      Useful to help debug frame reference leaks.

.. _VSPluginConfigFlags:

enum VSPluginConfigFlags
------------------------

   Options when loading a plugin.

   * pcModifiable

      Allow functions to be added to the plugin object after the plugin loading phase. Mostly useful for
      Avisynth compatibility and other foreign plugin loaders.


.. _VSDataTypeHint:

enum VSDataTypeHint
-------------------

   Since the data type can contain both pure binary data and printable strings the type also contains a hint
   for whether or not it is human readable. Generally the unknown type should be very rare: it is only stored
   when a plugin passes it to mapSetData_ explicitly, and mapGetDataTypeHint_ returns it on error.

   * dtUnknown

   * dtBinary

   * dtUtf8


.. _VSRequestPattern:

enum VSRequestPattern
---------------------

   Describes the upstream frame request pattern of a filter.

   * rpGeneral

      Anything goes. Note that filters that may be requesting beyond the end of a VSNode length in frames (repeating the last frame) should use *rpGeneral* and not any of the other modes.

   * rpNoFrameReuse

     Will only request an input frame at most once if all output frames are requested exactly one time. This includes filters such as Trim, Reverse, SelectEvery.

   * rpStrictSpatial

     Only requests frame N to output frame N. The main difference to *rpNoFrameReuse* is that the requested frame is always fixed and known ahead of time. Filter examples Lut, Expr (conditionally, see *rpGeneral* note) and similar.

   * rpFrameReuseLastOnly

     Similar to *rpNoFrameReuse* but the last frame is cached in case it's requested multiple times.


.. _VSCacheMode:

enum VSCacheMode
----------------

   Describes how the output of a node is cached.

   * cmAuto

      Cache is enabled or disabled based on the reported request patterns and number of consumers.

   * cmForceDisable

      Never cache anything.

   * cmForceEnable

      * Always use the cache.


Structs
#######

Most structs are opaque and their contents can only be accessed using functions in the API.


.. _VSFrame:

struct VSFrame
-----------------

   A frame that can hold audio or video data.

   Each row of pixels in a frame is guaranteed to have an alignment of at least 32
   bytes. Two frames with the same width and bytes per sample are guaranteed to have the same stride.

   Audio data is also guaranteed to be at least 32 byte aligned.

   Any data can be attached to a frame, using a VSMap_.


.. _VSNode:

struct VSNode
----------------

   A reference to a node in the constructed filter graph. Its primary use
   is as an argument to other filter or to request frames from.


.. _VSCore:

struct VSCore
-------------

   The core represents one instance of VapourSynth. Every core individually
   loads plugins and keeps track of memory.


.. _VSPlugin:

struct VSPlugin
---------------

   A VapourSynth plugin. There are a few of these built into the core,
   and therefore available at all times: the basic filters (identifier
   ``com.vapoursynth.std``, namespace ``std``), the resizers (identifier
   ``com.vapoursynth.resize``, namespace ``resize``), and the Avisynth
   compatibility module, if running in Windows (identifier
   ``com.vapoursynth.avisynth``, namespace ``avs``).

   The Function Reference describes how to load VapourSynth and Avisynth
   plugins.

   A VSPlugin instance is constructed by the core when loading a plugin
   (.so / .dylib / .dll), and the pointer is passed to the plugin's
   VapourSynthPluginInit2() function.

   A VapourSynth plugin can export any number of filters.

   Plugins have a few attributes:

      - An identifier, which must be unique among all VapourSynth plugins in
        existence, because this is what the core uses to make sure a plugin
        only gets loaded once.

      - A namespace, also unique. The filters exported by a plugin end up in
        the plugin's namespace.

      - A full name, which is used by the core in a few error messages.

      - The version of the plugin.

      - The VapourSynth API version the plugin requires.

      - A file name.

   Things you can do with a VSPlugin:

      - Enumerate all the filters it exports, using getNextPluginFunction_\ ().

      - Invoke one of its filters, using invoke_\ ().

      - Get its location in the file system, using getPluginPath_\ ().

   All loaded plugins (including built-in) can be enumerated with
   getNextPlugin_\ ().

   Once loaded, a plugin only gets unloaded when the VapourSynth core is freed.


.. _VSPluginFunction:

struct VSPluginFunction
-----------------------

   A function belonging to a Vapoursynth plugin. This object primarily exists so
   a plugin's name, argument list and return type can be queried by editors.

   One peculiarity is that plugin functions cannot be invoked using a `VSPluginFunction`
   pointer but is instead done using invoke_\ () which takes a `VSPlugin` and
   the function name as a string.


.. _VSFunction:

struct VSFunction
-----------------

   Holds a reference to a function that may be called. This type primarily exists
   so functions can be shared between the scripting layer and plugins in the core.


.. _VSMap:

struct VSMap
------------

   VSMap is a container that stores (key,value) pairs. The keys are strings
   and the values can be (arrays of) integers, floating point numbers,
   arrays of bytes, VSNode_, VSFrame_, or VSFunction_.

   The pairs in a VSMap are sorted by key.

   In VapourSynth, VSMaps have several uses:

   - storing filters' arguments and return values
   - storing user-defined functions' arguments and return values
   - storing the properties attached to frames

   Only alphanumeric characters and the underscore may be used in keys.

   Creating and destroying a map can be done with createMap_\ () and
   freeMap_\ (), respectively.

   A map's contents can be retrieved and modified using a number of functions,
   all prefixed with "map".

   A map's contents can be erased with clearMap_\ ().


.. _VSLogHandle:

struct VSLogHandle
------------------

   Opaque type representing a registered logger.


.. _VSFrameContext:

struct VSFrameContext
---------------------

   Opaque type representing the current frame request in a filter.


.. _VSVideoFormat:

struct VSVideoFormat
--------------------

   Describes the format of a clip.

   Use queryVideoFormat_\ () to fill it in with proper error checking. Manually filling out the struct is allowed but discouraged
   since illegal combinations of values will cause undefined behavior.

   .. c:member:: int colorFamily

      See VSColorFamily_.

   .. c:member:: int sampleType

      See VSSampleType_.

   .. c:member:: int bitsPerSample

      Number of significant bits.

   .. c:member:: int bytesPerSample

      Number of bytes needed for a sample. This is always a power of 2 and the
      smallest possible that can fit the number of bits used per sample.

   .. c:member:: int subSamplingW
   .. c:member:: int subSamplingH

      log2 subsampling factor, applied to second and third plane.
      Convenient numbers that can be used like so:

      .. code-block:: c

         uv_width = y_width >> subSamplingW;

   .. c:member:: int numPlanes

      Number of planes.


.. _VSVideoInfo:

struct VSVideoInfo
------------------

   Contains information about a clip.

   .. c:member:: VSVideoFormat format

      Format of the clip. Will have *colorFamily* set to *cfUndefined* if the format can vary.

   .. c:member:: int64_t fpsNum

      Numerator part of the clip's frame rate. It will be 0 if the frame
      rate can vary. Should always be a reduced fraction.

   .. c:member:: int64_t fpsDen

      Denominator part of the clip's frame rate. It will be 0 if the frame
      rate can vary. Should always be a reduced fraction.

   .. c:member:: int width

      Width of the clip. Both width and height will be 0 if the clip's dimensions can vary.
      Otherwise it must be a multiple of the horizontal subsampling of *format*.

   .. c:member:: int height

      Height of the clip. Both width and height will be 0 if the clip's dimensions can vary.
      Otherwise it must be a multiple of the vertical subsampling of *format*.

   .. c:member:: int numFrames

      Length of the clip.


.. _VSAudioFormat:

struct VSAudioFormat
--------------------

   Describes the format of a clip.

   Use queryAudioFormat_\ () to fill it in with proper error checking. Manually filling out the struct is allowed but discouraged
   since illegal combinations of values will cause undefined behavior.

   .. c:member:: int sampleType

      See VSSampleType_.

   .. c:member:: int bitsPerSample

      Number of significant bits.

   .. c:member:: int bytesPerSample

      Number of bytes needed for a sample. This is always a power of 2 and the
      smallest possible that can fit the number of bits used per sample.

   .. c:member:: int numChannels

      Number of audio channels.

   .. c:member:: uint64_t channelLayout

      A bitmask representing the channels present using the constants in 1 left shifted by the constants in VSAudioChannels_.


.. _VSAudioInfo:

struct VSAudioInfo
------------------

   Contains information about a clip.

   .. c:member:: VSAudioFormat format

      Format of the clip. Unlike video the audio format can never change.

   .. c:member:: int sampleRate

      Sample rate.

   .. c:member:: int64_t numSamples

      Length of the clip in audio samples.

   .. c:member:: int numFrames

      Length of the clip in audio frames.


.. _VSCoreInfo:

struct VSCoreInfo
-----------------

   Contains information about a VSCore_ instance.

   .. c:member:: const char* versionString

      Printable string containing the name of the library, copyright notice,
      core and API versions.

   .. c:member:: int core

      Version of the core.

   .. c:member:: int api

      Version of the API.

   .. c:member:: int numThreads

      Number of worker threads.

   .. c:member:: int64_t maxFramebufferSize

      The framebuffer cache will be allowed to grow up to this size (bytes) before memory is aggressively reclaimed.

   .. c:member:: int64_t usedFramebufferSize

      Host memory in use by frames, in bytes, plus what the Vulkan driver placed in
      system RAM on the core's behalf (transfer staging on a discrete card).


.. _VSCoreInfo2:

struct VSCoreInfo2
------------------

   Contains information about a VSCore_ instance.

   .. c:member:: const char* versionString

      Printable string containing the name of the library, copyright notice,
      core and API versions.

   .. c:member:: int coreVersion

      Version of the core.

   .. c:member:: int apiVersion

      Version of the API.

   .. c:member:: int creationFlags

      The flags that were passed when creation the core.

   .. c:member:: int numThreads

      Number of worker threads.

   .. c:member:: int64_t maxFramebufferSize

      The framebuffer cache will be allowed to grow up to this size (bytes) before memory is aggressively reclaimed.

   .. c:member:: int64_t usedFramebufferSize

      Host memory in use by frames, in bytes, plus what the Vulkan driver placed in
      system RAM on the core's behalf (transfer staging on a discrete card).

.. _VSFilterDependency:

struct VSFilterDependency
-------------------------

   Contains information about a filter's dependencies, used to determine the cache behavior when creating a filter.

   .. c:member:: VSNode *source

      The node frames are requested from.

   .. c:member:: int requestPattern

      A value from VSRequestPattern_.


.. _VSTileBuffer:

struct VSTileBuffer
-------------------

   Some or all rows of one plane, as a tiled filter sees its inputs and output.
   See `Tiled filters`_. Added in API 4.4.

   Rows are addressed by their number in the plane, counted from the top: row
   *r* starts at ``ptr + (r & mask) * stride``, which is what vsh::tileRow
   computes. Only the rows the current call may read or write are guaranteed to
   be present, so nothing outside those rows may be touched. The buffer is
   often a ring of a power of two rows, where the others alias them, and even
   with a *mask* of all ones, which gives every row of the plane its own place,
   the others may not have been written yet. Within a row the padding up to
   *stride* may be read and written exactly as in a frame.

   Every row is aligned like a frame's, to at least 32 bytes. A filter making
   whole frames (see `Tiled filters`_) always gets a *mask* of all ones: its
   buffers are planes laid out like a frame's, so kernels written for frames
   can take *ptr* and *stride* as they are. That is the quickest way to port
   such a filter; once its kernels find their rows with vsh::tileRow instead,
   it can drop tfWholeFrames and run together with other filters.

   .. c:member:: uint8_t *ptr

   .. c:member:: ptrdiff_t stride

   .. c:member:: unsigned mask


.. _VSTileRegion:

struct VSTileRegion
-------------------

   The rows one VSTiledFilterProcess_ call writes. Added in API 4.4.

   .. c:member:: int plane

   .. c:member:: int width

      Width of the plane in pixels.

   .. c:member:: int height

      Height of the plane in rows.

   .. c:member:: int rowStart

      The first row to write.

   .. c:member:: int rowEnd

      One past the last row to write.

   .. c:member:: const VSVideoFormat *format

      The format of the frame being written. For a filter whose output format
      varies it is the format of each frame, as VSFilterBeginFrame_ left it.


.. _VSTiledFilterFlags:

enum VSTiledFilterFlags
-----------------------

   Flags for VSTiledFilterDesc_. Added in API 4.4.

   * tfWholeFrames

      The filter makes every frame whole and never runs together with other
      filters, which a filter whose output format or size varies always does:
      its inputs come as frames of any format and size, and *process* is
      called once per plane over the whole plane. For filters that can't work
      on bands of rows, such as one whose kernels assume a whole plane.


.. _VSTileWindow:

struct VSTileWindow
-------------------

   The rows of one input that are read when rows of one output plane are
   written. VSTileInput_ has one for every output plane. See `Tiled filters`_.
   Added in API 4.4.

   Writing rows *a* to *b* - 1 of the output plane reads rows
   ``floor(a * rateNum / rateDen) + offset - haloTop`` to
   ``ceil(b * rateNum / rateDen) + offset + haloBottom`` - 1 of one plane of
   the input, as far as that plane has them, which may be none. A zero
   initialised window is the plane of the same number, row for row, which is
   what most filters read.

   .. c:member:: int plane

      Which plane of the input to read while writing this output plane:

      * 0: the one with the same number (Y for Y, U for U, V for V)

      * 1: always the first (Y, R or gray)

      * 2: always the second (U or G)

      * 3: always the third (V or B)

      * -1: none, the input's buffer passed to VSTiledFilterProcess_ has a NULL
        *ptr*

      The first plane is 1 rather than 0 so that a zero initialised window means
      the plane of the same number. For example, a filter that makes a gray clip
      from an RGB clip takes that clip as an input three times, with 1, 2 and 3
      here. A filter that reads a gray clip only while writing Y uses 0 for Y
      and -1 for U and V, since that clip has no such planes.

   .. c:member:: int offset

      Added to the input row, counted in the input plane's rows. May be
      negative.

   .. c:member:: int rateNum

   .. c:member:: int rateDen

      Input rows per output row, *rateNum* / *rateDen*, both positive. Both 0
      means 1.

   .. c:member:: int haloTop

      The number of rows above the mapped ones that are read as well. More
      than the input plane's height means the whole plane.

   .. c:member:: int haloBottom

      The same below.


.. _VSTileInput:

struct VSTileInput
------------------

   An input of a tiled filter. Added in API 4.4.

   .. c:member:: VSNode *node

      A CPU resident video node.

   .. c:member:: VSTileWindow windows[3]

      Per output plane, what is read of this input when that plane is written;
      see VSTileWindow_. Ignored for a plane passed through.


.. _VSTiledFilterDesc:

struct VSTiledFilterDesc
------------------------

   Describes a tiled filter to createTiledVideoFilter_. See `Tiled filters`_.
   Added in API 4.4.

   .. c:member:: const VSVideoInfo *vi

      The output. A format or size that varies makes the filter make whole
      frames, as with tfWholeFrames. Where the output's format or size varies,
      each frame has that of input 0's frame, or what VSFilterBeginFrame_
      chooses. Where the format varies the description covers three planes, of
      which each frame uses the ones it has.

   .. c:member:: const VSTileInput *inputs

      The inputs, each a node and its windows (VSTileInput_). Every input has a
      constant format and size and the planes its windows name. Its size, sample
      type and bit depth may differ from the output's, and it may lack the
      planes no window names. Output frame *n* is computed from frame *n* of
      each input; an input shorter than the output repeats its last frame. The
      core takes its own references, as with the dependencies of
      createVideoFilter_.

      A filter making whole frames (see VSTiledFilterFlags_) takes inputs of
      any format and size, and of its windows only the planes are used. Only a
      plane passed through must have the output plane's size and storage. Where
      a clip varies that is checked for every frame, and a frame that doesn't
      match fails.

   .. c:member:: int numInputs

      At least 1.

   .. c:member:: int passthroughPlanes

      A bitmask: with bit *p* set, output plane *p* is plane *p* of one of the
      inputs, unchanged, and *process* is never called for it. That input's
      plane *p* must have the output plane's size and store its samples like
      the output, the same rule newVideoFrame2_ applies to sharing a plane.

   .. c:member:: int passthroughInput[3]

      Per plane passed through, the index of the input it comes from. Ignored
      for planes that are processed.

   .. c:member:: int flags

      VSTiledFilterFlags_; other bits fail creation.

   .. c:member:: VSFilterBeginFrame beginFrame

      Called once per output frame before any rows. May be NULL, which leaves
      the output properties a copy of the first input's.

   .. c:member:: VSTiledFilterProcess process

      Computes rows. May only be NULL when every plane is passed through, which
      makes a filter that only changes frame properties.

   .. c:member:: VSTiledFilterEndFrame endFrame

      Releases per frame state. May be NULL.

   .. c:member:: VSFilterFree free

      The filter's "free" function, called with *instanceData* when the node is
      destroyed. May be NULL. It is not called when creation fails.

   .. c:member:: void *instanceData

      Passed to every callback.


.. _VSFrameMapFilterDesc:

struct VSFrameMapFilterDesc
---------------------------

   Describes a frame map to createFrameMapVideoFilter_. See `Frame maps`_.
   Added in API 4.4.

   .. c:member:: const VSVideoInfo *vi

      The output. Where its format or size is constant, every input must have
      that format or size, so where the inputs differ it is variable. The frame
      rate and the number of frames are free.

   .. c:member:: const VSFilterDependency *inputs

      The input video nodes, all CPU resident or all GPU resident, each with
      the request pattern *mapFrame* follows, as for the dependencies of
      createVideoFilter_. The node is resident where its inputs are. The core
      takes its own references.

   .. c:member:: int numInputs

      At least 1.

   .. c:member:: VSFilterMapFrame mapFrame

      Picks the input frame. May be NULL, which makes output frame *n* frame
      *n* of the first input.

   .. c:member:: VSFilterBeginFrame beginFrame

      Sets the output frame's properties. May be NULL, which hands the input
      frame on unchanged.

   .. c:member:: VSFilterFree free

      The filter's "free" function, called with *instanceData* when the node is
      destroyed. May be NULL. It is not called when creation fails.

   .. c:member:: void *instanceData

      Passed to every callback.


.. _VSPlaneMapFilterDesc:

struct VSPlaneMapFilterDesc
---------------------------

   Describes a plane map to createPlaneMapVideoFilter_. See `Plane maps`_.
   Added in API 4.4.

   .. c:member:: const VSVideoInfo *vi

      The output. Its format and size may only vary when one input gives every
      output plane, each as its plane of the same number. That input's frame
      then gives each output frame its format and size, and the input must
      agree with the output where the output doesn't vary.

   .. c:member:: VSNode *const *inputs

      The input video nodes, each given once. Output frame *n* is made from
      frame *n* of each input; an input shorter than the output repeats its
      last frame. The properties of input 0's frame are the output frame's,
      whether or not any plane comes from it. The core takes its own
      references.

   .. c:member:: int numInputs

      At least 1.

   .. c:member:: int planeInput[3]

      Per output plane, the index of the input it comes from. The inputs giving
      planes must have a constant format and size, unless the output varies,
      and must be all CPU resident or all GPU resident; the node is resident
      where they are. An input giving no plane only gives properties and can be
      any clip.

   .. c:member:: int planeSource[3]

      Per output plane, which plane of that input it is. That plane must have
      the size of the output plane and store its samples like the output, the
      same rule newVideoFrame2_ applies to sharing a plane.

   .. c:member:: VSFilterBeginFrame beginFrame

      Sets the output frame's properties from the inputs' frames. May be NULL,
      which leaves them input 0's.

   .. c:member:: VSFilterFree free

      The filter's "free" function, called with *instanceData* when the node is
      destroyed. May be NULL. It is not called when creation fails.

   .. c:member:: void *instanceData

      Passed to every callback.


.. _VSPLUGINAPI:

struct VSPLUGINAPI
------------------

   This struct is used to access VapourSynth's API when a plugin is initially loaded.

----------

   int getAPIVersion()

      See getAPIVersion_\ () in the struct VSAPI_.

----------

   .. _configPlugin:

   int configPlugin(const char \*identifier, const char \*pluginNamespace, const char \*name, int pluginVersion, int apiVersion, int flags, VSPlugin \*plugin)

      Used to provide information about a plugin when loaded. Must be called exactly once from the *VapourSynthPluginInit2* entry point.
      It is recommended to use the VS_MAKE_VERSION_ macro when providing the *pluginVersion*. If you don't know the specific *apiVersion* you actually require simply
      pass VAPOURSYNTH_API_VERSION_ to match the header version you're compiling against. The *flags* consist of values from VSPluginConfigFlags_ ORed together
      but should for most plugins typically be 0.

      Returns non-zero on success.

----------

   int registerFunction(const char \*name, const char \*args, const char \*returnType, VSPublicFunction argsFunc, void \*functionData, VSPlugin \*plugin)

      See registerFunction_\ () in the struct VSAPI_.


.. _VSAPI:

struct VSAPI
------------

   This giant struct is the way to access VapourSynth's public API.

----------

   .. _createCore:

   VSCore_ \*createCore(int flags)

      Creates the VapourSynth processing core and returns a pointer to it. It is
      possible to create multiple cores but in most cases it shouldn't be needed.

      *flags*
         `VSCoreCreationFlags` ORed together if desired. Pass 0 for sane defaults
         that should suit most uses.

----------

   .. _freeCore:

   void freeCore(VSCore_ \*core)

      Frees a core. Should only be done after all frame requests have completed
      and all objects belonging to the core have been released. References that
      erroneously outlive the core must at least be released one at a time, i.e.
      not concurrently from multiple threads.

----------

   .. _setMaxCacheSize:

   int64_t setMaxCacheSize(int64_t bytes, VSCore_ \*core)

      Sets the maximum size of the framebuffer cache. Returns the new maximum
      size. This covers host memory only; GPU resident frames are cached
      against a separate VRAM limit, set with setMaxVRAMUse in
      :doc:`vsvulkan4.h`.

----------

   .. _setThreadCount:

   int setThreadCount(int threads, VSCore_ \*core)

      Sets the number of threads used for processing. Pass 0 to automatically detect.
      Returns the number of threads that will be used for processing.

----------

   .. _clearCoreCaches:

   void clearCoreCaches(VSCore_ \*core)

      Clears the caches of all nodes belonging to the core, freeing the frames
      they hold. When the core uses a GPU this also hands the video memory that
      is no longer in use back to the driver, rather than only to the core's own
      free lists. Added in API 4.1.

----------

   .. _getCoreInfo:

   void getCoreInfo(VSCore_ \*core, VSCoreInfo_ \*info)

      Returns information about the VapourSynth core.

----------

   .. _getCoreInfo2:

   void getCoreInfo2(VSCore_ \*core, VSCoreInfo2_ \*info)

      Returns information about the VapourSynth core.

----------

   .. _getAPIVersion:

   int getAPIVersion()

      Returns the highest VAPOURSYNTH_API_VERSION_ the library support.

----------

   .. _getVulkanAPI:

   const VSVULKANAPI \*getVulkanAPI(void)

      Returns the GPU filtering API, a separate struct so that only plugins
      using it need the Vulkan headers. Never NULL: the struct has no version
      of its own and grows append-only with the core API, so it is already
      settled by the version you obtained this VSAPI for, and getAPIVersion_
      says which one that was. Whether a usable device exists is a separate
      question, answered by getVulkanHandles. See :doc:`vsvulkan4.h`. Added in
      API 4.3.

----------

   .. _getNodeResidency:

   int getNodeResidency(VSNode \*node)

      Returns where the node's frames live as a VSNodeResidency_: nrGPU when
      its filter was created with the ffGPUOutput flag (see VSFilterFlags_),
      nrCPU otherwise. Residency polymorphic filters — those declaring
      ``vnode:all`` arguments — use this to adapt to their input and pick
      their own output residency; language bindings use it to guard pixel
      access. Deliberately part of the core API rather than the Vulkan one so
      that filters which never touch Vulkan need no Vulkan headers. Added in
      API 4.3.

----------

   .. _getFrameResidency:

   int getFrameResidency(const VSFrame \*frame)

      Returns where the frame's planes live as a VSNodeResidency_. The CPU
      data accessors (getReadPtr_, getWritePtr_) return NULL on nrGPU
      frames; properties always work. Added in API 4.3.

----------

   .. _logMessage:

   void logMessage(int msgType, const char \*msg, VSCore \*core)

      Send a message through VapourSynth's logging framework. See
      addLogHandler_.

      *msgType*
         The type of message. One of VSMessageType_.

         If *msgType* is mtFatal, the message is written to stderr and
         delivered to the handlers, unless another thread is delivering
         messages at the time, and then VapourSynth calls abort().

      *msg*
         The message.

----------

   .. _addLogHandler:

   VSLogHandle \*addLogHandler(VSLogHandler handler, VSLogHandlerFree free, void \*userData, VSCore_ \*core)

      Installs a custom handler for the various error messages VapourSynth
      emits. The message handler is per VSCore_ instance. Returns a unique handle.

      If no log handler is installed up to 64 KiB of messages are kept and
      delivered as soon as a log handler is attached. This behavior exists
      mostly so that warnings when auto-loading plugins (default behavior) won't disappear.

      Handlers are called one at a time, in the order the messages were logged,
      but not always on the thread that logged them: when another thread is
      already delivering messages, logMessage_ queues the message for that
      thread and returns, so logging never waits for a handler another thread
      is running. Should more than 16 MiB of messages be waiting, further ones
      are discarded, and a warning saying how many follows once the queue has
      drained.

      A handler may call logMessage_, whose message is then delivered after
      the handler returns, and may add or remove log handlers, itself
      included. It must not call freeCore_ and, since it may be running on
      one of the core's worker threads, must not wait for frame requests to
      complete or for anything another thread will only do once the handler
      has returned.

      *handler*
         typedef void (VS_CC \*VSLogHandler)(int msgType, const char \*msg, void \*userdata)

         Custom message handler. Must not be NULL, a handler is uninstalled
         with removeLogHandler_.

         *msgType*
            The type of message. One of VSMessageType_.

            If *msgType* is mtFatal, VapourSynth will call abort() after the
            message handler returns.

         *msg*
            The message.

      *free*
         typedef void (VS_CC \*VSLogHandlerFree)(void \*userData)

         Called when a handler is removed.

      *userData*
         Pointer that gets passed to the message handler.

----------

   .. _removeLogHandler:

   int removeLogHandler(VSLogHandle \*handle, VSCore \*core)

      Removes a custom handler. Return non-zero on success and zero if
      the handle is invalid.

      Returns once the handler has run for the last time and its free
      function has been called: a call of it in progress on another thread
      is waited for. May be called from inside the handler itself, which
      must then not touch its *userData* afterwards.

      *handle*
         Handle obtained from addLogHandler_\ ().

----------

   .. _newVideoFrame:

   VSFrame_ \*newVideoFrame(const VSVideoFormat_ \*format, int width, int height, const VSFrame_ \*propSrc, VSCore_ \*core)

      Creates a new video frame, optionally copying the properties attached to another
      frame. It is a fatal error to pass invalid arguments to this function.

      The new frame contains uninitialised memory.

      *format*
         The desired colorspace format. Must not be NULL.

      *width*

      *height*
         The desired dimensions of the frame, in pixels. Must be greater than 0 and have a suitable multiple for the subsampling in format.

      *propSrc*
         A frame from which properties will be copied. Can be NULL.

      Returns a pointer to the created frame. Ownership of the new frame is
      transferred to the caller.

      See also newVideoFrame2_\ ().

----------

   .. _newVideoFrame2:

   VSFrame_ \*newVideoFrame2(const VSVideoFormat_ \*format, int width, int height, const VSFrame_ \**planeSrc, const int \*planes, const VSFrame_ \*propSrc, VSCore_ \*core)

      Creates a new video frame from the planes of existing frames, optionally copying
      the properties attached to another frame. It is a fatal error to pass invalid arguments to this function.

      Works with GPU resident frames as well, but not with a mixture: returns
      NULL when the non-NULL *planeSrc* entries do not all have the same
      residency, since a frame cannot borrow planes living in two memories.

      *format*
         The desired colorspace format. Must not be NULL.

      *width*

      *height*
         The desired dimensions of the frame, in pixels. Must be greater than 0 and have a suitable multiple for the subsampling in format.

      *planeSrc*
         Array of frames from which planes will be copied. If any elements of
         the array are NULL, the corresponding planes in the new frame will
         contain uninitialised memory.

      *planes*
         Array of plane numbers indicating which plane to copy from the
         corresponding source frame.

      *propSrc*
         A frame from which properties will be copied. Can be NULL.

      Returns a pointer to the created frame. Ownership of the new frame is
      transferred to the caller.

      Residency comes from the source planes: the new frame is GPU resident
      when the frames in *planeSrc* are, and shared planes carry their producer
      pairs across untouched, so this is how a GPU filter passes planes it does
      not process through without copying them. Any NULL slot is then allocated
      as a fresh GPU plane. With every entry NULL there is nothing to infer
      from and the frame is CPU resident; use newGPUVideoFrame
      (:doc:`vsvulkan4.h`) for a wholly new GPU frame.

      All non-NULL entries must agree. One frame cannot straddle the bus, so a
      mixed set returns **NULL** rather than being resolved with a hidden
      transfer — assemble the planes on one side first.

      Example (assume *frameA*, *frameB*, *frameC* are existing frames):

      .. code-block:: c

         const VSFrame * frames[3] = { frameA, frameB, frameC };
         const int planes[3] = { 1, 0, 2 };
         VSFrame * newFrame = vsapi->newVideoFrame2(f, w, h, frames, planes, frameB, core);

      The newFrame's first plane is now a copy of *frameA*'s second plane,
      the second plane is a copy of *frameB*'s first plane,
      the third plane is a copy of *frameC*'s third plane
      and the properties have been copied from *frameB*.

----------

   .. _newAudioFrame:

   VSFrame_ \*newAudioFrame(const VSAudioFormat \*format, int numSamples, const VSFrame \*propSrc, VSCore \*core)

      Creates a new audio frame, optionally copying the properties attached to another
      frame. It is a fatal error to pass invalid arguments to this function.

      The new frame contains uninitialised memory.

      *format*
         The desired audio format. Must not be NULL.

      *numSamples*
         The number of samples in the frame, 1 to VS_AUDIO_FRAME_SAMPLES_. All audio frames apart from the last one returned by a filter must have VS_AUDIO_FRAME_SAMPLES_.

      *propSrc*
         A frame from which properties will be copied. Can be NULL.

      Returns a pointer to the created frame. Ownership of the new frame is
      transferred to the caller.

      See also newAudioFrame2_\ ().

----------

   .. _newAudioFrame2:

   VSFrame_ \*newAudioFrame2(const VSAudioFormat_ \*format, int numSamples, const VSFrame_ \*\*channelSrc, const int \*channels, const VSFrame_ \*propSrc, VSCore \*core)

      Creates a new audio frame, optionally copying the properties attached to another
      frame. It is a fatal error to pass invalid arguments to this function.

      The new frame contains uninitialised memory.

      *format*
         The desired audio format. Must not be NULL.

      *numSamples*
         The number of samples in the frame, 1 to VS_AUDIO_FRAME_SAMPLES_. All audio frames apart from the last one returned by a filter must have VS_AUDIO_FRAME_SAMPLES_.

      *channelSrc*
         Array of frames from which channels will be copied. If any elements of
         the array are NULL, the corresponding planes in the new frame will
         contain uninitialised memory.

      *channels*
         Array of channel numbers indicating which channel to copy from the
         corresponding source frame. Note that the number refers to the nth channel
         and not a channel name constant.

      *propSrc*
         A frame from which properties will be copied. Can be NULL.

      Returns a pointer to the created frame. Ownership of the new frame is
      transferred to the caller.

      See also newVideoFrame2_\ ().

----------

   .. _freeFrame:

   void freeFrame(const VSFrame_ \*f)

      Decrements the reference count of a frame and deletes it when it reaches 0.

      It is safe to pass NULL.

----------

   .. _addFrameRef:

   const VSFrame_ \*addFrameRef(const VSFrame_ \*f)

      Increments the reference count of a frame. Returns *f* as a convenience.

----------

   .. _copyFrame:

   VSFrame_ \*copyFrame(const VSFrame_ \*f, VSCore_ \*core)

      Duplicates the frame (not just the reference). As the frame buffer is
      shared in a copy-on-write fashion, the frame content is not really
      duplicated until a write operation occurs. This is transparent for the user.

      Returns a pointer to the new frame. Ownership is transferred to the caller.

      **On a GPU resident frame the copy is of the properties only.** The planes
      are shared as always, but the copy on write that would make them
      independent cannot happen, so getWritePtr_ keeps returning NULL and the
      pixels stay read only. That is enough for the case this is usually wanted
      for — editing frame properties, as *std.ModifyFrame* does — and it is the
      whole of what is offered.

      The obstacle is structural rather than unimplemented work. Duplicating a
      GPU plane means recording a buffer copy and submitting it on a queue,
      which needs a core, a queue lock and an exec context that a copy-on-write
      path reached from getWritePtr_ does not have; the source plane's producer
      pair would have to be waited first and a new pair published for the copy,
      so the result would not be ready when the function returned, while
      getWritePtr_'s contract is a pointer that can be written immediately; and
      it would be an unbounded VRAM allocation on the write path with no way to
      report failure. A GPU plane is written the one way it can be — a filter
      records compute work against the buffer from getGPUPlane
      (:doc:`vsvulkan4.h`) and publishes a producer pair. To get a genuinely
      independent GPU frame, allocate one with newGPUVideoFrame and have a
      kernel or a ``vkCmdCopyBuffer2`` write it.

----------

   .. _getFramePropertiesRO:

   const VSMap_ \*getFramePropertiesRO(const VSFrame_ \*f)

      Returns a read-only pointer to a frame's properties. The pointer is valid
      as long as the frame lives.

----------

   .. _getFramePropertiesRW:

   VSMap_ \*getFramePropertiesRW(VSFrame_ \*f)

      Returns a read/write pointer to a frame's properties. The pointer is valid
      as long as the frame lives.

      Nodes and functions cannot be stored in frame properties: the map setters
      fail on this map, and copyMap into it with such a value is a fatal error.
      Destroying a frame therefore never destroys a node or runs a function's
      free callback, which is what lets frames be freed under core locks.

----------

   .. _getStride:

   ptrdiff_t getStride(const VSFrame_ \*f, int plane)

      Returns the distance in bytes between two consecutive lines of a plane of
      a video frame. The stride is always positive. Returns 0 if the requested
      *plane* doesn't exist or if it isn't a video frame.

----------

   .. _getReadPtr:

   const uint8_t \*getReadPtr(const VSFrame_ \*f, int plane)

      Returns a read-only pointer to a *plane* or channel of a frame.
      Returns NULL if an invalid *plane* or channel number is passed.

      .. note::
         Don't assume all three planes of a frame are allocated in one
         contiguous chunk (they're not).

      Also returns NULL for a GPU resident frame, whose planes live in a
      VkBuffer and have no host address. It is never a silent download. Use
      getFrameResidency_ to tell that case apart from an invalid plane number,
      and getGPUPlane (:doc:`vsvulkan4.h`) to reach a resident plane; a frame
      whose data really has to be on the CPU gets there through a GPUDownload
      in the graph.

----------

   .. _getWritePtr:

   uint8_t \*getWritePtr(VSFrame_ \*f, int plane)

      Returns a read-write pointer to a *plane* or channel of a frame.
      Returns NULL if an invalid *plane* or channel number is passed.

      .. note::
         Don't assume all three planes of a frame are allocated in one
         contiguous chunk (they're not).

      Also returns NULL for a GPU resident frame. Those are written by
      recording compute work against the buffer from getGPUPlane
      (:doc:`vsvulkan4.h`) and publishing a producer pair on the plane
      afterwards — there is no host pointer to write through, and the copy on
      write this function performs for shared CPU planes has no GPU equivalent
      (see copyFrame_).

----------

   .. _getVideoFrameFormat:

   const VSVideoFormat_ \*getVideoFrameFormat(const VSFrame_ \*f)

      Retrieves the format of a video frame.

----------

   .. _getAudioFrameFormat:

   const VSAudioFormat_ \*getAudioFrameFormat(const VSFrame_ \*f)

      Retrieves the format of an audio frame.

----------

   .. _getFrameType:

   int getFrameType(const VSFrame_ \*f)

      Returns a value from VSMediaType_ to distinguish audio and video frames.

----------

   .. _getFrameWidth:

   int getFrameWidth(const VSFrame_ \*f, int plane)

      Returns the width of a *plane* of a given video frame, in pixels. The width
      depends on the plane number because of the possible chroma subsampling. Returns 0
      for audio frames.

----------

   .. _getFrameHeight:

   int getFrameHeight(const VSFrame_ \*f, int plane)

      Returns the height of a *plane* of a given video frame, in pixels. The height
      depends on the plane number because of the possible chroma subsampling. Returns 0
      for audio frames.

----------

   .. _getFrameLength:

   int getFrameLength(const VSFrame_ \*f)

      Returns the number of audio samples in a frame. Always returns 1 for video frames.

----------

   .. _createVideoFilter:

   void createVideoFilter(VSMap_ \*out, const char \*name, const VSVideoInfo_ \*vi, VSFilterGetFrame_ getFrame, VSFilterFree_ free, int filterMode, const VSFilterDependency_ \*dependencies, int numDeps, void \*instanceData, VSCore_ \*core)

      Creates a new video filter node.

      *out*
         Output map for the filter node.

      *name*
         Instance name. Please make it the same as the filter's name for easy identification.

      *vi*
         The output format of the filter.

      *getFrame*
         The filter's "getframe" function. Must not be NULL.

      *free*
         The filter's "free" function. Can be NULL.

      *filterMode*
         One of VSFilterMode_. Indicates the level of parallelism
         supported by the filter.

      *dependencies*
         An array of nodes the filter requests frames from and the access pattern.
         Used to more efficiently configure caches.

      *numDeps*
         Length of the *dependencies* array.

      *instanceData*
         A pointer to the private filter data. This pointer will be passed to
         the *getFrame* and *free* functions. It should be freed by
         the *free* function.

      After this function returns, *out* will contain the new node appended to the
      "clip" property, or an error, if something went wrong.

      Under normal conditions this function never fails; the only error is an
      invalid *vi*. When it does fail the *free* function is not called and
      *instanceData* remains the caller's to free.

----------

   .. _createVideoFilter2:

   VSNode_ \*createVideoFilter2(const char \*name, const VSVideoInfo_ \*vi, VSFilterGetFrame_ getFrame, VSFilterFree_ free, int filterMode, const VSFilterDependency_ \*dependencies, int numDeps, void \*instanceData, VSCore_ \*core)

      Identical to createVideoFilter_ except that the new node is returned
      instead of appended to the *out* map. Returns NULL on error without
      reporting the reason; *instanceData* remains the caller's to free.

----------

   .. _createVideoFilterEx:

   void createVideoFilterEx(VSMap_ \*out, const char \*name, const VSVideoInfo_ \*vi, VSFilterGetFrame_ getFrame, VSFilterFree_ free, int filterMode, int flags, const VSFilterDependency_ \*dependencies, int numDeps, void \*instanceData, VSCore_ \*core)

      Identical to createVideoFilter_ with an additional *flags* argument
      taking a bitmask of VSFilterFlags_. Passing unknown flags is an error,
      so filters relying on a flag's behavior fail loudly on cores that do
      not implement it. Filters producing GPU resident frames must be created
      through this function with *ffGPUOutput* set. Added in API 4.3.

----------

   .. _createVideoFilterEx2:

   VSNode_ \*createVideoFilterEx2(const char \*name, const VSVideoInfo_ \*vi, VSFilterGetFrame_ getFrame, VSFilterFree_ free, int filterMode, int flags, const VSFilterDependency_ \*dependencies, int numDeps, void \*instanceData, VSCore_ \*core)

      Identical to createVideoFilterEx_ except that the new node is returned
      instead of appended to the *out* map. Returns NULL on error, with
      *instanceData* remaining the caller's to free as in createVideoFilter2_;
      unknown flags are also logged. Added in API 4.3.

----------

   .. _createTiledVideoFilter:

   void createTiledVideoFilter(VSMap_ \*out, const char \*name, const VSTiledFilterDesc_ \*desc, VSCore_ \*core)

      Creates a tiled video filter node, whose frames the core produces with the
      callbacks in *desc*. See `Tiled filters`_. The node is parallel, like a
      filter created with fmParallel.

      After this function returns, *out* will contain the new node appended to
      the "clip" property, or an error if *desc* is invalid. When it fails the
      *free* function is not called and *instanceData* remains the caller's to
      free. Added in API 4.4.

----------

   .. _createTiledVideoFilter2:

   VSNode_ \*createTiledVideoFilter2(const char \*name, const VSTiledFilterDesc_ \*desc, VSCore_ \*core)

      Identical to createTiledVideoFilter_ except that the new node is returned
      instead of appended to the *out* map. Returns NULL on error, which is also
      logged. Added in API 4.4.

----------

   .. _createFrameMapVideoFilter:

   void createFrameMapVideoFilter(VSMap_ \*out, const char \*name, const VSFrameMapFilterDesc_ \*desc, VSCore_ \*core)

      Creates a frame map node, whose frames are frames of its inputs. See
      `Frame maps`_. The node is parallel, like a filter created with
      fmParallel, and resident where its inputs are.

      After this function returns, *out* will contain the new node appended to
      the "clip" property, or an error if *desc* is invalid. When it fails the
      *free* function is not called and *instanceData* remains the caller's to
      free. Added in API 4.4.

----------

   .. _createFrameMapVideoFilter2:

   VSNode_ \*createFrameMapVideoFilter2(const char \*name, const VSFrameMapFilterDesc_ \*desc, VSCore_ \*core)

      Identical to createFrameMapVideoFilter_ except that the new node is
      returned instead of appended to the *out* map. Returns NULL on error,
      which is also logged. Added in API 4.4.

----------

   .. _createPlaneMapVideoFilter:

   void createPlaneMapVideoFilter(VSMap_ \*out, const char \*name, const VSPlaneMapFilterDesc_ \*desc, VSCore_ \*core)

      Creates a plane map node, whose frames are made of planes of its inputs'
      frames. See `Plane maps`_. The node is parallel, like a filter created
      with fmParallel, and resident where the inputs giving planes are.

      After this function returns, *out* will contain the new node appended to
      the "clip" property, or an error if *desc* is invalid. When it fails the
      *free* function is not called and *instanceData* remains the caller's to
      free. Added in API 4.4.

----------

   .. _createPlaneMapVideoFilter2:

   VSNode_ \*createPlaneMapVideoFilter2(const char \*name, const VSPlaneMapFilterDesc_ \*desc, VSCore_ \*core)

      Identical to createPlaneMapVideoFilter_ except that the new node is
      returned instead of appended to the *out* map. Returns NULL on error,
      which is also logged. Added in API 4.4.

----------

   .. _createAudioFilter:

   void createAudioFilter(VSMap \*out, const char \*name, const VSAudioInfo \*ai, VSFilterGetFrame getFrame, VSFilterFree free, int filterMode, const VSFilterDependency_ \*dependencies, int numDeps, void \*instanceData, VSCore \*core)

      Creates a new audio filter node.

      *out*
         Output map for the filter node.

      *name*
         Instance name. Please make it the same as the filter's name for easy identification.

      *ai*
         The output format of the filter.

      *getFrame*
         The filter's "getframe" function. Must not be NULL.

      *free*
         The filter's "free" function. Can be NULL.

      *filterMode*
         One of VSFilterMode_. Indicates the level of parallelism
         supported by the filter.

      *dependencies*
         An array of nodes the filter requests frames from and the access pattern.
         Used to more efficiently configure caches.

      *numDeps*
         Length of the *dependencies* array.

      *instanceData*
         A pointer to the private filter data. This pointer will be passed to
         the *getFrame* and *free* functions. It should be freed by
         the *free* function.

      After this function returns, *out* will contain the new node appended to the
      "clip" property, or an error, if something went wrong.

      Under normal conditions this function never fails; the only errors are an
      invalid *ai* or a sample count too large for its frames to be numbered.
      When it does fail the *free* function is not called and *instanceData*
      remains the caller's to free.

----------

   .. _createAudioFilter2:

   VSNode \*createAudioFilter2(const char \*name, const VSAudioInfo \*ai, VSFilterGetFrame getFrame, VSFilterFree free, int filterMode, const VSFilterDependency_ \*dependencies, int numDeps, void \*instanceData, VSCore \*core)

      Identical to createAudioFilter_ except that the new node is returned
      instead of appended to the *out* map. Returns NULL on error without
      reporting the reason; *instanceData* remains the caller's to free.

----------

   .. _setLinearFilter:

   int setLinearFilter(VSNode_ \*node)

      Must be called immediately after audio or video filter creation.
      Returns the upper bound of how many additional frames it is
      reasonable to pass to cacheFrame_ when trying to make a request
      more linear.

----------

   .. _setCacheMode:

   void setCacheMode(VSNode_ \*node, int mode)

      Determines the strategy for frame caching. Pass a VSCacheMode_ constant.
      Mostly useful for cache debugging since the auto mode should work well
      in just about all cases. Calls to this function may also be silently ignored.

      Resets the cache to default options when called, discarding setCacheOptions_
      changes.

----------

   .. _setCacheOptions:

   void setCacheOptions(VSNode_ \*node, int fixedSize, int maxSize, int maxHistorySize)

      Call after setCacheMode_ or the changes will be discarded. Sets internal
      details of a node's associated cache. Calls to this function may also
      be silently ignored.

      *fixedSize*
         Set to non-zero to make the cache always hold *maxSize* frames.

      *maxSize*
         The maximum number of frames to cache. Note that this value is automatically
         adjusted using an internal algorithm unless *fixedSize* is set.

      *maxHistorySize*
         How many frames that have been recently evicted from the cache to keep track off.
         Used to determine if growing or shrinking the cache is beneficial. Has no effect
         when *fixedSize* is set.

----------

   .. _clearNodeCache:

   void clearNodeCache(VSNode_ \*node)

      Clears the node's cache, freeing the frames it holds. The cache size
      settings are left as they are. Added in API 4.1.

----------

   .. _freeNode:

   void freeNode(VSNode_ \*node)

      Decreases the reference count of a node and destroys it once it reaches 0.

      It is safe to pass NULL.

----------

   .. _addNodeRef:

   VSNode_ \*addNodeRef(VSNode_ \*node)

      Increment the reference count of a node. Returns the same *node* for convenience.

----------

   .. _getNodeType:

   int getNodeType(VSNode_ \*node)

      Returns VSMediaType_. Used to determine if a node is of audio or video type.

----------

   .. _getVideoInfo:

   const VSVideoInfo_ \*getVideoInfo(VSNode_ \*node)

      Returns a pointer to the video info associated with a node. The pointer is
      valid as long as the node lives. It is undefined behavior to pass a non-video
      node.

----------

   .. _getAudioInfo:

   const VSAudioInfo_ \*getAudioInfo(VSNode_ \*node)

      Returns a pointer to the audio info associated with a node. The pointer is
      valid as long as the node lives. It is undefined behavior to pass a non-audio
      node.

----------

   .. _getVideoFormatName:

   int getVideoFormatName(const VSVideoFormat \*format, char \*buffer)

      Tries to output a fairly human-readable name of a video format.

      *format*
         The input video format.

      *buffer*
         Destination buffer. At most 32 bytes including terminating NULL
         will be written.

      Returns non-zero on success.

----------

   .. _getAudioFormatName:

   int getAudioFormatName(const VSAudioFormat \*format, char \*buffer)

      Tries to output a fairly human-readable name of an audio format.

      *format*
         The input audio format.

      *buffer*
         Destination buffer. At most 32 bytes including terminating NULL
         will be written.

      Returns non-zero on success.

----------

   .. _queryVideoFormat:

   int queryVideoFormat(VSVideoFormat_ \*format, int colorFamily, int sampleType, int bitsPerSample, int subSamplingW, int subSamplingH, VSCore_ \*core)

      Fills out a VSVideoFormat_ struct based on the provided arguments. Validates the arguments before filling out *format*.

      *format*
         The struct to fill out.

      *colorFamily*
         One of VSColorFamily_.

      *sampleType*
         One of VSSampleType_.

      *bitsPerSample*
         Number of meaningful bits for a single component. The valid range is
         8-32.

         For floating point formats only 16 or 32 bits are allowed.

      *subSamplingW*
         log2 of the horizontal chroma subsampling. 0 == no subsampling. The valid range is 0-4.

      *subSamplingH*
         log2 of the vertical chroma subsampling. 0 == no subsampling. The valid range is 0-4.

         .. note::
            RGB formats are not allowed to be subsampled in VapourSynth.

      Returns non-zero on success.

----------

   .. _queryAudioFormat:

   int queryAudioFormat(VSAudioFormat_ \*format, int sampleType, int bitsPerSample, uint64_t channelLayout, VSCore_ \*core)

      Fills out a VSAudioFormat_ struct based on the provided arguments. Validates the arguments before filling out *format*.

      *format*
         The struct to fill out.

      *sampleType*
         One of VSSampleType_.

      *bitsPerSample*
         Number of meaningful bits for a single component. The valid range is
         16-32.

         For floating point formats only 32 bits are allowed.

      *channelLayout*
         A bitmask constructed from bitshifted constants in VSAudioChannels_. For example stereo is expressed as (1 << acFrontLeft) | (1 << acFrontRight).

      Returns non-zero on success.

----------

   .. _queryVideoFormatID:

   uint32_t queryVideoFormatID(int colorFamily, int sampleType, int bitsPerSample, int subSamplingW, int subSamplingH, VSCore_ \*core)

      Get the id associated with a video format. Similar to queryVideoFormat_\ () except that it returns a format id instead
      of filling out a VSVideoFormat_ struct.

      *colorFamily*
         One of VSColorFamily_.

      *sampleType*
         One of VSSampleType_.

      *bitsPerSample*
         Number of meaningful bits for a single component. The valid range is
         8-32.

         For floating point formats, only 16 or 32 bits are allowed.

      *subSamplingW*
         log2 of the horizontal chroma subsampling. 0 == no subsampling. The valid range is 0-4.

      *subSamplingH*
         log2 of the vertical chroma subsampling. 0 == no subsampling. The valid range is 0-4.

         .. note::
            RGB formats are not allowed to be subsampled in VapourSynth.

      Returns a valid format id if the provided arguments are valid, on error
      0 is returned.

----------

   .. _getVideoFormatByID:

   int getVideoFormatByID(VSVideoFormat_ \*format, uint32_t id, VSCore_ \*core)

      Fills out the VSVideoFormat_ struct passed to *format* based

      *format*
         The struct to fill out.

      *id*
         The format identifier: one of VSPresetVideoFormat_ or a value gotten from queryVideoFormatID_.

      Returns 0 on failure and non-zero on success.

----------

   .. _createMap:

   VSMap_ \*createMap(void)

      Creates a new property map. It must be deallocated later with
      freeMap_\ ().

----------

   .. _freeMap:

   void freeMap(VSMap_ \*map)

      Frees a map and all the objects it contains.

----------

   .. _clearMap:

   void clearMap(VSMap_ \*map)

      Deletes all the keys and their associated values from the map, leaving it
      empty.

----------

   .. _copyMap:

   void copyMap(const VSMap_ \*src, VSMap_ \*dst)

      Copies all the keys and their values from *src* to *dst*. A key that
      already exists in *dst* is replaced. Nodes and functions cannot be stored
      in frame properties, so copying a map that holds either into a frame's
      property map is a fatal error.

----------

   .. _mapGetError:

   const char \*mapGetError(const VSMap_ \*map)

      Returns a pointer to the error message contained in the map,
      or NULL if there is no error set. The pointer is valid until
      the next modifying operation on the map.

----------

   .. _mapSetError:

   void mapSetError(VSMap_ \*map, const char \*errorMessage)

      Adds an error message to a map. The map is cleared first. The error
      message is copied. In this state the map may only be freed, cleared
      or queried for the error message.

      For errors encountered in a filter's "getframe" function, use
      setFilterError_.

----------

   .. _mapNumKeys:

   int mapNumKeys(const VSMap_ \*map)

      Returns the number of keys contained in a property map.

----------

   .. _mapGetKey:

   const char \*mapGetKey(const VSMap_ \*map, int index)

      Returns the nth key from a property map.

      Passing an invalid *index* will cause a fatal error.

      The pointer is valid as long as the key exists in the map.

----------

   .. _mapDeleteKey:

   int mapDeleteKey(VSMap_ \*map, const char \*key)

      Removes the property with the given key. All values associated with the
      key are lost.

      Returns 0 if the key isn't in the map. Otherwise it returns 1.

----------

   .. _mapNumElements:

   int mapNumElements(const VSMap_ \*map, const char \*key)

      Returns the number of elements associated with a key in a property map.
      Returns -1 if there is no such key in the map.

----------

   .. _mapGetType:

   int mapGetType(const VSMap_ \*map, const char \*key)

      Returns a value from VSPropertyType_ representing type
      of elements in the given key. If there is no such key in the
      map, the returned value is ptUnset. Note that also empty
      arrays created with mapSetEmpty_ are typed.

----------

   .. _mapSetEmpty:

   int mapSetEmpty(VSMap_ \*map, const char \*key, int type)

      Creates an empty array of *type* in *key*. Returns non-zero
      value on failure due to *key* already existing or having an
      invalid name, or *type* being a node or function type on a
      frame's property map.

----------

   .. _mapGetInt:

   int64_t mapGetInt(const VSMap_ \*map, const char \*key, int index, int \*error)

      Retrieves an integer from a specified *key* in a *map*.

      Returns the number on success, or 0 in case of error.

      If the map has an error set (i.e. if mapGetError_\ () returns non-NULL),
      VapourSynth will die with a fatal error.

      *index*
         Zero-based index of the element.

         Use mapNumElements_\ () to know the total number of elements
         associated with a key.

      *error*
         One of VSMapPropertyError_, peSuccess on success.

         You may pass NULL here, but then any problems encountered while
         retrieving the property will cause VapourSynth to die with a fatal
         error.

----------

   .. _mapGetIntSaturated:

   int mapGetIntSaturated(const VSMap_ \*map, const char \*key, int index, int \*error)

      Works just like mapGetInt_\ () except that the value returned is also
      converted to an integer using saturation.

----------

   .. _mapGetIntArray:

   const int64_t \*mapGetIntArray(const VSMap_ \*map, const char \*key, int \*error)

      Retrieves an array of integers from a map. Use this function if there
      are a lot of numbers associated with a key, because it is faster than
      calling mapGetInt_\ () in a loop.

      Returns a pointer to the first element of the array on success, or NULL
      in case of error. Use mapNumElements_\ () to know the total number of
      elements associated with a key.

      See mapGetInt_\ () for a complete description of the arguments and general behavior.

----------

   .. _mapSetInt:

   int mapSetInt(VSMap_ \*map, const char \*key, int64_t i, int append)

      Sets an integer to the specified key in a map.

      Multiple values can be associated with one key, but they must all be the
      same type.

      *key*
         Name of the property. Alphanumeric characters and underscore
         may be used.

      *i*
         Value to store.

      *append*
         One of VSMapAppendMode_.

      Returns 0 on success, or 1 if trying to append to a property with the
      wrong type to an existing key.

----------

   .. _mapSetIntArray:

   int mapSetIntArray(VSMap_ \*map, const char \*key, const int64_t \*i, int size)

      Adds an array of integers to a map. Use this function if there are a
      lot of numbers to add, because it is faster than calling mapSetInt_\ ()
      in a loop.

      If *map* already contains a property with this *key*, that property will
      be overwritten and all old values will be lost.

      *key*
         Name of the property. Alphanumeric characters and underscore
         may be used.

      *i*
         Pointer to the first element of the array to store.

      *size*
         Number of integers to read from the array. It can be 0, in which case
         no integers are read from the array, and the property will be created
         empty.

      Returns 0 on success, or 1 if *size* is negative.

----------

   .. _mapGetFloat:

   double mapGetFloat(const VSMap_ \*map, const char \*key, int index, int \*error)

      Retrieves a floating point number from a map.

      Returns the number on success, or 0 in case of error.

      See mapGetInt_\ () for a complete description of the arguments and general behavior.

----------

   .. _mapGetFloatSaturated:

   float mapGetFloatSaturated(const VSMap_ \*map, const char \*key, int index, int \*error)

      Works just like mapGetFloat_\ () except that the value returned is also
      converted to a float.

----------

   .. _mapGetFloatArray:

   const double \*mapGetFloatArray(const VSMap_ \*map, const char \*key, int \*error)

      Retrieves an array of floating point numbers from a map. Use this function if there
      are a lot of numbers associated with a key, because it is faster than
      calling mapGetFloat_\ () in a loop.

      Returns a pointer to the first element of the array on success, or NULL
      in case of error. Use mapNumElements_\ () to know the total number of
      elements associated with a key.

      See mapGetInt_\ () for a complete description of the arguments and general behavior.

----------

   .. _mapSetFloat:

   int mapSetFloat(VSMap_ \*map, const char \*key, double d, int append)

      Sets a float to the specified key in a map.

      See mapSetInt_\ () for a complete description of the arguments and general behavior.

----------

   .. _mapSetFloatArray:

   int mapSetFloatArray(VSMap_ \*map, const char \*key, const double \*d, int size)

      Adds an array of floating point numbers to a map. Use this function if
      there are a lot of numbers to add, because it is faster than calling
      mapSetFloat_\ () in a loop.

      If *map* already contains a property with this *key*, that property will
      be overwritten and all old values will be lost.

      *key*
         Name of the property. Alphanumeric characters and underscore
         may be used.

      *d*
         Pointer to the first element of the array to store.

      *size*
         Number of floating point numbers to read from the array. It can be 0,
         in which case no numbers are read from the array, and the property
         will be created empty.

      Returns 0 on success, or 1 if *size* is negative.

----------

   .. _mapGetData:

   const char \*mapGetData(const VSMap_ \*map, const char \*key, int index, int \*error)

      Retrieves arbitrary binary data from a map. Checking mapGetDataTypeHint_\ ()
      may provide a hint about whether or not the data is human readable.

      Returns a pointer to the data on success, or NULL in case of error.

      The array returned is guaranteed to be NULL-terminated. The NULL
      byte is not considered to be part of the array (mapGetDataSize_
      doesn't count it).

      The pointer is valid until the map is destroyed, or until the
      corresponding key is removed from the map or altered.

      See mapGetInt_\ () for a complete description of the arguments and general behavior.

----------

   .. _mapGetDataSize:

   int mapGetDataSize(const VSMap_ \*map, const char \*key, int index, int \*error)

      Returns the size in bytes of a property of type ptData (see
      VSPropertyType_), or 0 in case of error. The terminating NULL byte
      added by mapSetData_\ () is not counted.

      See mapGetInt_\ () for a complete description of the arguments and general behavior.

----------

   .. _mapGetDataTypeHint:

   int mapGetDataTypeHint(const VSMap_ \*map, const char \*key, int index, int \*error)

      Returns the data type hint of a property of type ptData (see
      VSDataTypeHint_), or dtUnknown in case of error.

      See mapGetInt_\ () for a complete description of the arguments and general behavior.

----------

   .. _mapSetData:

   int mapSetData(VSMap \*map, const char \*key, const char \*data, int size, int type, int append)

      Sets binary data to the specified key in a map.

      Multiple values can be associated with one key, but they must all be the
      same type.

      *key*
         Name of the property. Alphanumeric characters and the underscore
         may be used.

      *data*
         Value to store.

         This function copies the data, so the pointer should be freed when
         no longer needed. A terminating NULL is always added to the copied data
         but not included in the total size to make string handling easier.

      *size*
         The number of bytes to copy. If this is negative, everything up to
         the first NULL byte will be copied.

      *type*
         One of VSDataTypeHint_ to hint whether or not it is human readable data.

      *append*
         One of VSMapAppendMode_.

      Returns 0 on success, or 1 if trying to append to a property with the
      wrong type.

----------

   .. _mapGetNode:

   VSNode_ \*mapGetNode(const VSMap_ \*map, const char \*key, int index, int \*error)

      Retrieves a node from a map.

      Returns a pointer to the node on success, or NULL in case of error.

      This function increases the node's reference count, so freeNode_\ () must
      be used when the node is no longer needed.

      See mapGetInt_\ () for a complete description of the arguments and general behavior.

----------

   .. _mapSetNode:

   int mapSetNode(VSMap_ \*map, const char \*key, VSNode_ \*node, int append)

      Sets a node to the specified key in a map.

      See mapSetInt_\ () for a complete description of the arguments and general behavior.

      Fails on a frame's property map: nodes cannot be stored in frame properties.

----------

   .. _mapConsumeNode:

   int mapConsumeNode(VSMap_ \*map, const char \*key, VSNode_ \*node, int append)

      Sets a node to the specified key in a map and decreases the reference count.

      See mapSetInt_\ () for a complete description of the arguments and general behavior.

      Fails on a frame's property map: nodes cannot be stored in frame properties.
      The reference is consumed either way.

----------

   .. _mapGetFrame:

   const VSFrame_ \*mapGetFrame(const VSMap_ \*map, const char \*key, int index, int \*error)

      Retrieves a frame from a map.

      Returns a pointer to the frame on success, or NULL in case of error.

      This function increases the frame's reference count, so freeFrame_\ () must
      be used when the frame is no longer needed.

      See mapGetInt_\ () for a complete description of the arguments and general behavior.

----------

   .. _mapSetFrame:

   int mapSetFrame(VSMap_ \*map, const char \*key, const VSFrame_ \*f, int append)

      Sets a frame to the specified key in a map.

      See mapSetInt_\ () for a complete description of the arguments and general behavior.

----------

   .. _mapConsumeFrame:

   int mapConsumeFrame(VSMap_ \*map, const char \*key, const VSFrame_ \*f, int append)

      Sets a frame to the specified key in a map and decreases the reference count.

      See mapSetInt_\ () for a complete description of the arguments and general behavior.

----------

   .. _mapGetFunction:

   VSFunction \*mapGetFunction(const VSMap_ \*map, const char \*key, int index, int \*error)

      Retrieves a function from a map.

      Returns a pointer to the function on success, or NULL in case of error.

      This function increases the function's reference count, so freeFunction_\ () must
      be used when the function is no longer needed.

      See mapGetInt_\ () for a complete description of the arguments and general behavior.

----------

   .. _mapSetFunction:

   int mapSetFunction(VSMap_ \*map, const char \*key, VSFunction \*func, int append)

      Sets a function object to the specified key in a map.

      See mapSetInt_\ () for a complete description of the arguments and general behavior.

      Fails on a frame's property map: functions cannot be stored in frame properties.

----------

   .. _mapConsumeFunction:

   int mapConsumeFunction(VSMap_ \*map, const char \*key, VSFunction \*func, int append)

      Sets a function object to the specified key in a map and decreases the reference count.

      See mapSetInt_\ () for a complete description of the arguments and general behavior.

      Fails on a frame's property map: functions cannot be stored in frame properties.
      The reference is consumed either way.

----------

   .. _getPluginByID:

   VSPlugin_ \*getPluginByID(const char \*identifier, VSCore_ \*core)

      Returns a pointer to the plugin with the given identifier, or NULL
      if not found.

      *identifier*
         Reverse URL that uniquely identifies the plugin.

----------

   .. _getPluginByNamespace:

   VSPlugin_ \*getPluginByNamespace(const char \*ns, VSCore_ \*core)

      Returns a pointer to the plugin with the given namespace, or NULL
      if not found.

      getPluginByID_ is generally a better option.

      *ns*
         Namespace.

----------

   .. _getNextPlugin:

   VSPlugin_ \*getNextPlugin(VSPlugin_ \*plugin, VSCore_ \*core)

      Used to enumerate over all currently loaded plugins. The order
      is fixed but provides no other guarantees.

      *plugin*
         Current plugin. Pass NULL to get the first plugin.

      Returns a pointer to the next plugin in order or NULL if the final
      plugin has been reached.

----------

   .. _getPluginName:

   const char \*getPluginName(VSPlugin_ \*plugin)

      Returns the name of the plugin that was passed to configPlugin_.

----------

   .. _getPluginID:

   const char \*getPluginID(VSPlugin_ \*plugin)

      Returns the identifier of the plugin that was passed to configPlugin_.

----------

   .. _getPluginNamespace:

   const char \*getPluginNamespace(VSPlugin_ \*plugin)

      Returns the namespace the plugin currently is loaded in.

----------

   .. _getNextPluginFunction:

   VSPluginFunction_ \*getNextPluginFunction(VSPluginFunction_ \*func, VSPlugin \*plugin)

      Used to enumerate over all functions in a plugin. The order
      is fixed but provides no other guarantees.

      *func*
         Current function. Pass NULL to get the first function.

      *plugin*
         The plugin to enumerate functions in.

      Returns a pointer to the next function in order or NULL if the final
      function has been reached.

----------

   .. _getPluginFunctionByName:

   VSPluginFunction_ \*getPluginFunctionByName(const char \*name, VSPlugin_ \*plugin)

      Get a function belonging to a plugin by its name.

----------

   .. _getPluginFunctionName:

   const char \*getPluginFunctionName(VSPluginFunction_ \*func)

      Returns the name of the function that was passed to registerFunction_.

----------

   .. _getPluginFunctionArguments:

   const char \*getPluginFunctionArguments(VSPluginFunction_ \*func)

      Returns the argument string of the function that was passed to registerFunction_.

----------

   .. _getPluginFunctionReturnType:

   const char \*getPluginFunctionReturnType(VSPluginFunction_ \*func)

      Returns the return type string of the function that was passed to registerFunction_.

----------

   .. _getPluginPath:

   const char \*getPluginPath(const VSPlugin_ \*plugin)

      Returns the absolute path to the plugin, including the plugin's file
      name. This is the real location of the plugin, i.e. there are no
      symbolic links in the path.

      Path elements are always delimited with forward slashes.

      VapourSynth retains ownership of the returned pointer.

----------

   .. _getPluginVersion:

   int getPluginVersion(const VSPlugin_ \*plugin)

      Returns the version of the plugin. This is the same as the version number passed to configPlugin_.

----------

   .. _invoke:

   VSMap_ \*invoke(VSPlugin_ \*plugin, const char \*name, const VSMap_ \*args)

      Invokes a filter.

      invoke() checks that
      the *args* passed to the filter are consistent with the argument list
      registered by the plugin that contains the filter, calls the filter's
      "create" function, and checks that the filter returns the declared types.
      If everything goes smoothly, the filter will be ready to generate
      frames after invoke() returns.

      *plugin*
         A pointer to the plugin where the filter is located. Must not be NULL.

         See getPluginByID_\ ().

      *name*
         Name of the filter to invoke.

      *args*
         Arguments for the filter.

      Returns a map containing the filter's return value(s). The caller takes
      ownership of the map. Use mapGetError_\ () to check if the filter was invoked
      successfully.

      Most filters will either set an error, or one or more clips
      with the key "clip". The exception to this are functions, for example
      LoadPlugin, which doesn't return any clips for obvious reasons.

----------

   .. _createFunction:

   VSFunction_ \*createFunction(VSPublicFunction func, void \*userData, VSFreeFunctionData free, VSCore_ \*core)

      *func*
         typedef void (VS_CC \*VSPublicFunction)(const VSMap_ \*in, VSMap_ \*out, void \*userData, VSCore_ \*core, const VSAPI_ \*vsapi)

         User-defined function that may be called in any context.

      *userData*
         Pointer passed to *func*.

      *free*
         typedef void (VS_CC \*VSFreeFunctionData)(void \*userData)

         Callback tasked with freeing *userData*. Can be NULL.

----------

   .. _freeFunction:

   void freeFunction(VSFunction_ \*f)

      Decrements the reference count of a function and deletes it when it reaches 0.

      It is safe to pass NULL.

----------

   .. _addFunctionRef:

   VSFunction_ \*addFunctionRef(VSFunction_ \*f)

      Increments the reference count of a function. Returns *f* as a convenience.

----------

   .. _callFunction:

   void callFunction(VSFunction_ \*func, const VSMap_ \*in, VSMap_ \*out)

      Calls a function. If the call fails *out* will have an error set.

      *func*
         Function to be called.

      *in*
         Arguments passed to *func*.

      *out*
         Returned values from *func*.

----------

   .. _getFrame:

   const VSFrame_ \*getFrame(int n, VSNode_ \*node, char \*errorMsg, int bufSize)

      Fetches a frame synchronously. The frame is available when the function
      returns.

      This function is meant for external applications using the core as a
      library, or if frame requests are necessary during a filter's
      initialization.

      Thread-safe.

      *n*
         The frame number. Negative values will cause an error.

      *node*
         The node from which the frame is requested.

      *errorMsg*
         Pointer to a buffer of *bufSize* bytes to store a possible error
         message. Can be NULL if no error message is wanted.

      *bufSize*
         Maximum length for the error message, in bytes (including the
         trailing '\0'). Can be 0 if no error message is wanted.

      Returns a reference to the generated frame, or NULL in case of failure.
      The ownership of the frame is transferred to the caller.

      .. warning::
         Never use inside a filter's "getframe" function.

----------

   .. _getFrameAsync:

   void getFrameAsync(int n, VSNode_ \*node, VSFrameDoneCallback callback, void \*userData)

      Requests the generation of a frame. When the frame is ready,
      a user-provided function is called. Note that the completion
      *callback* will only be called from a single thread at a time.

      This function is meant for applications using VapourSynth as a library.

      Thread-safe.

      *n*
         Frame number. Negative values will cause an error.

      *node*
         The node from which the frame is requested.

      *callback*
         typedef void (VS_CC \*VSFrameDoneCallback)(void \*userData, const VSFrame_ \*f, int n, VSNode_ \*node, const char \*errorMsg)

         Function of the client application called by the core when a requested
         frame is ready, after a call to getFrameAsync().

         If multiple frames were requested, they can be returned in any order.
         Client applications must take care of reordering them.

         This function is only ever called from one thread at a time.

         getFrameAsync() may be called from this function to request more
         frames.

         *userData*
            Pointer to private data from the client application, as passed
            previously to getFrameAsync().

         *f*
            Contains a reference to the generated frame, or NULL in case of failure.
            The ownership of the frame is transferred to the caller.

         *n*
            The frame number.

         *node*
            Node the frame belongs to.

         *errorMsg*
            String that usually contains an error message if the frame
            generation failed. NULL if there is no error.

      *userData*
         Pointer passed to the callback.

      .. warning::
         Never use inside a filter's "getframe" function.

----------

   .. _getFrameFilter:

   const VSFrame_ \*getFrameFilter(int n, VSNode_ \*node, VSFrameContext_ \*frameCtx)

      Retrieves a frame that was previously requested with
      requestFrameFilter_\ ().

      Only use inside a filter's "getframe" function.

      A filter usually calls this function when its activation reason is
      arAllFramesReady or arFrameReady. See VSActivationReason_.

      It is safe to retrieve a frame more than once, but each reference
      needs to be freed.

      *n*
         The frame number.

      *node*
         The node from which the frame is retrieved.

      *frameCtx*
         The context passed to the filter's "getframe" function.

      Returns a pointer to the requested frame, or NULL if the requested frame
      is not available for any reason. The ownership of the frame is
      transferred to the caller.

----------

   .. _requestFrameFilter:

   void requestFrameFilter(int n, VSNode_ \*node, VSFrameContext_ \*frameCtx)

      Requests a frame from a node and returns immediately.

      Only use inside a filter's "getframe" function.

      *n* is clamped to the clip's frame range, so a filter may request the
      neighbours of the first and last frame without checking the bounds
      itself. getFrameFilter_\ () clamps the same way.

      A filter usually calls this function when its activation reason is
      arInitial. The requested frame can then be retrieved using
      getFrameFilter_\ (), when the filter's activation reason is
      arAllFramesReady. See VSActivationReason_.

      It is best to request frames in ascending order, i.e. n, n+1, n+2, etc.

      *n*
         The frame number. Negative values will cause an error.

      *node*
         The node from which the frame is requested.

      *frameCtx*
         The context passed to the filter's "getframe" function.

----------

   .. _releaseFrameEarly:

   void releaseFrameEarly(VSNode_ \*node, int n, VSFrameContext_ \*frameCtx)

      By default all requested frames are referenced until a filter's frame
      request is done. In extreme cases where a filter needs to reduce 20+
      frames into a single output frame it may be beneficial to request
      these in batches and incrementally process the data instead.

      Should rarely be needed.

      Only use inside a filter's "getframe" function.

      *node*
         The node from which the frame was requested.

      *n*
         The frame number. Invalid frame numbers (not cached or negative) will simply be ignored.

      *frameCtx*
         The context passed to the filter's "getframe" function.

----------

   .. _registerFunction:

   int registerFunction(const char \*name, const char \*args, const char \*returnType, VSPublicFunction argsFunc, void \*functionData, VSPlugin_ \*plugin)

      Function that registers a filter exported by the plugin. A plugin can
      export any number of filters. This function may only be called during the plugin
      loading phase unless the pcModifiable flag was set by configPlugin_.

      *name*
         Filter name. The characters allowed are letters, numbers, and the
         underscore. The first character must be a letter. In other words:
         ``^[a-zA-Z][a-zA-Z0-9_]*$``

         Filter names *should be* PascalCase.

      *args*
         String containing the filter's list of arguments.

         Arguments are separated by a semicolon. Each argument is made of
         several fields separated by a colon. Don't insert additional
         whitespace characters, or VapourSynth will die.

         Fields:
            The argument name.
               The same characters are allowed as for the filter's name.
               Argument names *should be* all lowercase and use only letters
               and the underscore.

            The type.
               "int": int64_t

               "float": double

               "data": const char*

               "anode": const VSNode_\ * (audio type)

               "vnode": const VSNode_\ * (video type)

               "aframe": const VSFrame_\ * (audio type)

               "vframe": const VSFrame_\ * (video type)

               "func": const VSFunction\ *

               It is possible to declare an array by appending "[]" to the type.

            "gpu"/"all"
               Residency modifiers, valid on "vnode" and "vframe" only. The
               unmarked form means CPU frames, "gpu" requires GPU resident
               ones and "all" accepts either. Node arguments with a strict
               residency get the matching transfer filter inserted
               automatically at invoke; "all" arguments are passed through
               untouched and the filter adapts. See :doc:`vsvulkan4.h` and
               :doc:`../gpufilters`.

            "opt"
               If the parameter is optional.

            "empty"
               For arrays that are allowed to be empty.

            "any"
               Can only be placed last without a semicolon after. Indicates that all remaining arguments that don't match
               should also be passed through.

         The following example declares the arguments "blah", "moo", and "asdf"::

            blah:vnode;moo:int[]:opt;asdf:float:opt;

         The following example declares the arguments "blah" and accepts all other arguments no matter the type::

            blah:vnode;any

      *returnType*
         Specifies works similarly to *args* but instead specifies which keys and what type will be returned. Typically this will be::

            clip:vnode;

         for video filters. It is important to not simply specify "any" for all filters since this information is used for better
         auto-completion in many editors.

      *argsFunc*
         typedef void (VS_CC \*VSPublicFunction)(const VSMap_ \*in, VSMap_ \*out, void \*userData, VSCore_ \*core, const VSAPI_ \*vsapi)

         User-defined function called by the core to create an instance of the
         filter. This function is often named ``fooCreate``.

         In this function, the filter's input parameters should be retrieved
         and validated, the filter's private instance data should be
         initialised, and createAudioFilter_\ () or createVideoFilter_\ () should be called. This is where
         the filter should perform any other initialisation it requires.

         If for some reason you cannot create the filter, you have to free any
         created node references using freeNode_\ (), call mapSetError_\ () on
         *out*, and return.

         *in*
            Input parameter list.

            Use mapGetInt_\ () and friends to retrieve a parameter value.

            The map is guaranteed to exist only until the filter's "init"
            function returns. In other words, pointers returned by
            mapGetData_\ () will not be usable in the filter's "getframe" and
            "free" functions.

         *out*
            Output parameter list. createAudioFilter_\ () or createVideoFilter_\ () will add the output
            node(s) with the key named "clip", or an error, if something went
            wrong.

         *userData*
            Pointer that was passed to registerFunction_\ ().

      *functionData*
         Pointer to user data that gets passed to *argsFunc* when creating a
         filter. Useful to register multiple filters using a single *argsFunc*
         function.

      *plugin*
         Pointer to the plugin object in the core, as passed to
         VapourSynthPluginInit2().

----------

   .. _cacheFrame:

   void cacheFrame(const VSFrame_ \*frame, int n, VSFrameContext_ \*frameCtx)

      Pushes a not requested frame into the cache. This is useful for (source) filters that greatly
      benefit from completely linear access and producing all output in linear order.

      This function may only be used in filters that were created with setLinearFilter_.

      Only use inside a filter's "getframe" function.

----------

   .. _setFilterError:

   void setFilterError(const char \*errorMessage, VSFrameContext_ \*frameCtx)

      Adds an error message to a frame context, replacing the existing message,
      if any.

      This is the way to report errors in a filter's "getframe" function.
      Such errors are not necessarily fatal, i.e. the caller can try to
      request the same frame again.

----------

   .. _getNodeName:

   const char \*getNodeName(VSNode_ \*node)

      Returns the name the node's filter was created with, the *name* passed
      to createVideoFilter_, createAudioFilter_ or one of their variants. The
      pointer is valid for as long as the node exists. Added in API 4.1.

----------

   .. _getNodeFilterMode:

   int getNodeFilterMode(VSNode_ \*node)

      Returns the VSFilterMode_ the node's filter was created with. Added in
      API 4.1.

----------

   .. _getNumNodeDependencies:

   int getNumNodeDependencies(VSNode_ \*node)

      Returns the number of dependencies the node's filter was created with.
      Added in API 4.1.

----------

   .. _getNodeDependency:

   const VSFilterDependency_ \*getNodeDependency(VSNode_ \*node, int index)

      Returns the dependency at *index* as it was passed when the node's filter
      was created, or NULL if *index* is out of range. The pointer is valid for
      as long as the node exists, and it holds no reference of its own to the
      *source* node: call addNodeRef_ to keep that beyond the node's lifetime.
      Added in API 4.1.

----------

   .. _getNodeCreationFunctionName:

   const char \*getNodeCreationFunctionName(VSNode_ \*node, int level)

      Returns the name of the function that created the node when *level*
      is 0. Each higher level goes one step up the call chain: level 1 is the
      function that invoked the one at level 0, and so on. Returns NULL for a
      level that doesn't exist, and on a core created without
      ccfEnableGraphInspection (see VSCoreCreationFlags_). The pointer is valid
      for as long as the node exists.

      This and the other three getNodeCreation functions are only declared
      when VS_GRAPH_API is defined. They exist to retrieve internal details for
      debugging and graph visualization, require the API version to match the
      header's exactly (the header refuses VS_GRAPH_API with an older version
      than VAPOURSYNTH_API_LATEST_MINOR_, and before API 4.2 has none of these
      functions), and aren't safe to call concurrently with frame
      requests or other API functions, which makes them unsuitable for use in
      plugins and filters. Added in API 4.2.

----------

   .. _getNodeCreationPluginID:

   const char \*getNodeCreationPluginID(VSNode_ \*node, int level)

      Returns the identifier of the plugin that the function at *level*
      belongs to. The levels, the NULL cases and the restrictions are the same
      as for getNodeCreationFunctionName_. Added in API 4.2.

----------

   .. _getNodeCreationPluginNS:

   const char \*getNodeCreationPluginNS(VSNode_ \*node, int level)

      Returns the namespace of the plugin that the function at *level* belongs
      to. The levels, the NULL cases and the restrictions are the same as for
      getNodeCreationFunctionName_. Added in API 4.2.

----------

   .. _getNodeCreationFunctionArguments:

   const VSMap_ \*getNodeCreationFunctionArguments(VSNode_ \*node, int level)

      Returns the arguments the function at *level* was invoked with. The map
      is a copy the core keeps for as long as the node exists, so it must not
      be modified or freed. The levels, the NULL cases and the restrictions are
      the same as for getNodeCreationFunctionName_. Added in API 4.2.

----------

   .. _getTiledPlan:

   VSMap_ \*getTiledPlan(VSNode_ \*node, int n)

      Plans frame *n* of *node*, a tiled filter, the way requesting it would,
      but without requesting or computing anything or changing how frames are
      made. Returns which filters the frame runs together with (see
      `Tiled filters`_) and why the frames of the others are requested instead,
      or NULL when *node* is no tiled filter. The map is the caller's to free
      with freeMap_. Every key holds a list, also when it is empty:

      * "nodes", "frames" and "props_only"

         "nodes" is the filters running together, in the order they are begun,
         *node* last. "frames" is the frame each makes, which a frame map on
         the way to it can make another than *n*. "props_only" is 1 for a
         filter that only frame properties are taken from, which is begun but
         never computed.

      * "externals", "external_frames" and "reasons"

         The frames requested instead: the node and frame number of each, and
         why it is requested, as one of the names below. A frame kept out for
         several reasons gets the first one found, and the names may change
         along with the planner.

         * not_tiled: it is no tiled filter, frame map or plane map.

         * whole_frames: it, or the filter reading it, makes whole frames
           (tfWholeFrames, or an output whose format or size varies).

         * fusion_disabled: ``VS_TILED_FUSION`` is ``0``.

         * other_readers: something outside the filters running together reads
           it as well, or they read it at another frame too, so its cache
           computes it once for all of them. That includes:

           * a filter that isn't cheap, below one that every tree reading it
             computes again;

           * a chain of cheap filters longer than a tree computes again;

           * a cheap filter that a consumer takes as a whole frame anyway, or
             that more than one consumer beside the tree reads;

           * a filter whose frames are requested from outside the graph as
             well, as an output's are, while such requests keep coming (see
             `Tiled filters`_).

         * request_pattern: a consumer requests it in another pattern than
           rpStrictSpatial or rpNoFrameReuse (see VSRequestPattern_), as for an
           input shorter than the output, which repeats its last frame. A cheap
           filter is only kept out for it when more than two frames of the
           consumer show the frame, as far as the core looks (see
           `Tiled filters`_). The clip DoubleWeave reads is kept out for it
           unless every second woven frame is picked (see there as well).

         * cache_override: SetVideoCache keeps its cache.

         * linear: it was made linear with setLinearFilter_.

         * whole_plane: a filter reading it, such as FlipVertical, reads a halo
           so large that a band would be the whole plane.

         * other_plane: a filter's window reads it through another plane than
           the one written, such as a mask the size of the luma plane read for
           subsampled chroma (see VSTileWindow_).

         * rate: the filters running together read it at different rates
           (rows of it per row of the output), whose reading would drift apart
           over the plane. Or its rate, which is that of every window on the
           way multiplied, no longer fits in 64 bits, as happens after a few
           rates like 64887 / 65536.

         * repeated_plane: plane maps make several planes of *node* from one
           plane of it, which would otherwise be computed once for each.

         * node_limit: the filters running together are as many as one
           request may have.

         * ring_limit: the rows kept around for the halos of the filters
           running together would take more of the CPU's L3 cache than one
           request may (see `Tiled filters`_), and this filter's rows took the
           most.

         * bad_map: a frame map names an input that doesn't exist for the
           frame, which fails its request.

      * "bands" and "ring_bytes"

         Per plane of *node*. "bands" is how many rows the filters running
         together work on at a time. That is the plane's height when *node*
         runs alone, -1 when its size varies, which makes the plane whole at
         the size of each frame, and 0 for a plane shared with a requested
         frame. "ring_bytes" is the bytes of the rows kept between the
         filters. Both are empty when the format of *node* varies, as its
         frames then differ in how many planes they have.

      Like the other functions declared with VS_GRAPH_API it requires the API
      version to match the header's exactly (see
      getNodeCreationFunctionName_), but it works on any core, created with
      ccfEnableGraphInspection or not. Added in API 4.4.

----------

   .. _getNodeUnitMembers:

   VSMap_ \*getNodeUnitMembers(VSNode_ \*node)

      Returns the filters whose rows were computed together with those of
      *node*, a tiled filter, while filter timing was enabled. Filters running
      together share bands, buffers and caches, so their time can't be told
      apart: all of it counts as *node*'s (getNodeProcessingTime_), and the
      others only count the frames requested from them. Frame and plane maps,
      and filters that only frame properties are taken from, compute no rows
      and are not listed.

      The map is the caller's to free with freeMap_. "nodes" lists the
      filters, in the order they first took part, and "frames" the number of
      *node*'s frames each took part in. That can be fewer than all of them
      when frames are planned differently, for example where a frame map takes
      them from another clip (see getTiledPlan_). Both lists are empty for a
      node that no other filter's rows were computed together with, and are
      reset along with the node's processing time.

      Like getTiledPlan_ it requires the API version to match the header's
      exactly and works on any core. Added in API 4.4.

----------

   .. _getCoreNodeTiming:

   int getCoreNodeTiming(VSCore_ \*core)

      Returns non-zero if filter timing is enabled for the core. Added in API
      4.1.

----------

   .. _setCoreNodeTiming:

   void setCoreNodeTiming(VSCore_ \*core, int enable)

      Enables filter timing when *enable* is non-zero. While it's enabled, the
      time spent in each filter's "getframe" function is added to its node's
      counter, see getNodeProcessingTime_. Disabling it only stops the counters
      from increasing; they keep their values. Timing is disabled by default.
      Added in API 4.1.

----------

   .. _getNodeProcessingTime:

   int64_t getNodeProcessingTime(VSNode_ \*node, int reset)

      Returns the time, in nanoseconds, spent in the node's "getframe" function
      while filter timing was enabled, summed over all threads. A non-zero
      *reset* sets the counter back to 0 after reading it. For a tiled filter
      that includes the filters whose rows were computed together with its own,
      see getNodeUnitMembers_. Added in API 4.1.

----------

   .. _getFreedNodeProcessingTime:

   int64_t getFreedNodeProcessingTime(VSCore_ \*core, int reset)

      Returns the combined processing time, in nanoseconds, of the core's
      nodes that have been freed. A node's time is added to this counter when
      it's destroyed while filter timing is enabled. A non-zero *reset* sets
      the counter back to 0 after reading it. Added in API 4.1.

Functions
#########

.. _getVapourSynthAPI:

const VSAPI_\* getVapourSynthAPI(int version)

   Returns a pointer to the global VSAPI instance.

   Returns NULL if the requested API version is not supported or if the system
   does not meet the minimum requirements to run VapourSynth. It is recommended
   to pass VAPOURSYNTH_API_VERSION_.


Writing plugins
###############


A simple VapourSynth plugin which exports one filter will contain five
functions: an entry point (called ``VapourSynthPluginInit2``), a function tasked
with creating a filter instance (often called ``fooCreate``), an "init" function
(often called ``fooInit``), a "getframe" function (often called ``fooGetframe``),
and a "free" function (often called ``fooFree``). These functions are described
below.

Another thing a filter requires is an object for storing a filter instance's
private data. This object will usually contain the filter's input nodes (if it
has any) and a VSVideoInfo_ struct describing the video the filter wants to
return.

The `sdk <https://github.com/vapoursynth/vapoursynth/tree/master/sdk>`_ folder
in the VapourSynth source contains some examples.

----------

.. _VSInitPlugin:

typedef void (VS_CC \*VSInitPlugin)(VSPlugin_ \*plugin, const VSPLUGINAPI_ \*vspapi)

   A plugin's entry point. It must be called ``VapourSynthPluginInit2``.
   This function is called after the core loads the shared library. Its purpose
   is to configure the plugin and to register the filters the plugin wants to
   export.

   *plugin*
      A pointer to the plugin object to be initialized.

   *vspapi*
      A pointer to a VSPLUGINAPI_ struct with a subset of the VapourSynth API used for initializing plugins.
      The proper way to do things is to call configPlugin_ and then registerFunction_ for each function to export.

----------

.. _VSFilterGetFrame:

typedef const VSFrame_ \*(VS_CC \*VSFilterGetFrame)(int n, int activationReason, void \*instanceData, void \**frameData, VSFrameContext_ \*frameCtx, VSCore_ \*core, const VSAPI_ \*vsapi)

   A filter's "getframe" function. It is called by the core when it needs
   the filter to generate a frame.

   It is possible to allocate local data, persistent during the multiple
   calls requesting the output frame.

   In case of error, call setFilterError_\ (), free \*frameData if required,
   and return NULL.

   Depending on the VSFilterMode_ set for the filter, multiple output frames
   could be requested concurrently.

   Filters requesting the same frame at the same time share one call for it. A
   request from outside the graph, made with getFrame_ or getFrameAsync_, always
   gets a call of its own unless the frame is cached. A filter that runs in
   parallel can therefore be called concurrently for the same frame number too,
   so anything belonging to one request has to be kept in *frameData* and not
   by frame number.

   *n*
      Requested frame number.

   *activationReason*
      One of VSActivationReason_.

      This function is first called with *activationReason* arInitial. At this
      point the function should request the input frames it needs and return
      NULL. When one or all of the requested frames are ready, this function
      is called again with arAllFramesReady.
      The function should only return a frame when called with
      *activationReason* arAllFramesReady.

      If the function is called with arError, one of the frames it requested
      could not be produced. All processing of frame *n* has to be aborted:
      free whatever *frameData* holds and return NULL. Returning a frame at
      that point is a fatal error.

   *instanceData*
      The filter's private instance data.

   *frameData*
      Optional private data associated with output frame number *n*.
      It must be deallocated before the last call for the given frame
      (arAllFramesReady or error).

      It points to a void \*[4] array of memory that may be used freely.
      See filters like Splice and Trim for examples.

   Return a reference to the output frame number *n* when it is ready, or NULL.
   The ownership of the frame is transferred to the caller.

----------

.. _VSFilterFree:

typedef void (VS_CC \*VSFilterFree)(void \*instanceData, VSCore_ \*core, const VSAPI_ \*vsapi)

   A filter's "free" function.

   This is where the filter should free everything it allocated,
   including its instance data.

   *instanceData*
      The filter's private instance data.


Tiled filters
-------------

Most filters compute each output pixel from the same pixel of their input, or
from a few rows around it, in the same plane and the same frame. Chains of such
filters are usually limited by memory bandwidth rather than by computation: each
one reads a whole frame and writes a whole frame, and at high resolutions those
frames leave the CPU caches in between. A filter created with
createTiledVideoFilter_ instead tells the core what it computes and lets the core
decide how much of a frame exists at once.

A tiled filter supplies at most three functions: VSFilterBeginFrame_,
VSTiledFilterProcess_ and VSTiledFilterEndFrame_. For every input and output
plane it also declares a window (VSTileWindow_): which plane of the input is
read when rows of that output plane are written, and which rows of it. A window
maps the rows written to input rows by a rate and an offset, and adds the rows
read around them (the halo). The core provides the "getframe" function.

When a tiled filter's only consumer is another tiled filter that requests it
strictly spatially or never twice (rpStrictSpatial or rpNoFrameReuse, see
VSRequestPattern_), and nothing caches its frames, the consumer can run it as
part of its own frame requests: both are pulled through the frame together in
bands of a few rows, and the frame between them is never allocated. Filters
that run together like this are called a tree below.

A tiled filter read by several tiled filters runs together with them in the
same way, provided that they all run together for the same frame, that each
requests it strictly spatially or never twice, and that no SetVideoCache
override keeps its cache. Its rows are then computed once, into one buffer that
holds what all of them read.

A frame or plane map between two tiled filters does not change any of this (see
`Frame maps`_ and `Plane maps`_).

Everywhere else the filter produces whole frames, the same work a non-tiled
filter would do. It still does so in bands when some of its inputs run together
with it, so only tfWholeFrames (see VSTiledFilterFlags_) makes sure that
*process* is called once per plane, over the whole plane. The filter produces
whole frames when:

* its output is cached, or consumed by a non-tiled filter;

* some consumer is outside the tree, or reads another frame of it. Its cache
  then keeps its frames for every consumer;

* its frames are requested from outside the graph as well, as an output's are,
  also when only one tiled filter reads it. A request from outside counts for
  as long as such requests keep coming: one that stops, as when a script looks
  at a frame once, no longer does once 256 of the filter's frames have been
  made without another, whatever reads them.

Some of the core's own filters are cheap enough that computing their rows again
beats reading them from a cache: the ones that only copy rows, which are
SeparateFields, DoubleWeave, StackVertical, StackHorizontal, AddBorders, the
flips and a crop that keeps at least half of the frame, as well as Invert,
InvertMask and Limiter. The core runs them together with every tree that reads
them, even where other frames or other consumers read the same rows, and so does
it with frame and plane maps, which compute nothing. DoubleWeave reads each
field for two of its frames, for instance, and the SeparateFields before it
still runs together with it.

A cheap filter is still requested as a frame, and computed once, when:

* more than two frames of its consumer show the frame, such as a still under a
  longer clip or a frame that Loop or FreezeFrames repeats;

* more than one consumer beside the tree reads it;

* a consumer takes it as a whole frame whatever happens: a filter that isn't
  tiled, also through frame and plane maps, or a tiled one reading it whole or
  through another plane. Computing it again would only repeat what that frame
  holds.

A tree computes at most 16 filters again that way, counting everything below
the one read elsewhere, and a chain longer than that is a frame of its own.
What those filters read that isn't cheap is requested as a frame, by each of
the trees, so the core keeps that filter's cache on for as long as they do.
Meanwhile a tree that computes the cheap filters only once requests it as well,
as it would otherwise compute the same frame a second time.

To find a frame shown more than twice, the core asks a frame map about the 16
frames on either side and about those one and two of its input's lengths away.
A frame shown again only farther off than that, as SelectEvery with a long
cycle can show it, is computed again for each frame showing it.

Filters on fields run together with the DoubleWeave that weaves the fields back
into frames, whatever they cost, when each field is read by only one of the
woven frames requested. For that, nothing but DoubleWeave may read the filtered
fields, and nothing but a SelectEvery that never picks two frames next to each
other may read what it returns. ``SelectEvery(clip, 2, 0)`` picks frames like
that, and so does every slice in Python with a step of two or more, in either
direction, such as ``clip[::2]`` and ``clip[1::2]``. The usual reinterlacing
chain of SeparateFields, SelectEvery, DoubleWeave and SelectEvery runs as one
tree this way, with any tiled filters in between.

Filters running together are computed one after the other on the one thread
producing the last filter's frame, which is what keeps their rows in that core's
cache; the other threads compute other frames.

Several threads can therefore call the callbacks of one filter at the same time,
for different frames and also for the same frame, when more than one tree
computes it. The callbacks may read the filter's instance data, but must guard
whatever they change in it. What belongs to one frame goes in *frameState*: every
VSFilterBeginFrame_ call sets its own, and the calls that receive it are never
made at the same time.

Two limits keep the rows a tree holds small. An input read with a halo so large
that a band would be the whole plane is always requested as a frame. And the
rows kept around for the halos of the filters running together may take two
thirds of the L3 cache there is for each of the CPU's threads, as those of every
frame being made have to fit it: beyond that, the filter whose rows take the most
is computed as a frame of its own, until the rest fits. A filter whose readers
work far apart can take more than half of that alone, such as one whose clip is
stacked on top of a filtered version of itself. Its rows that only wait for the
reader further back don't count then. Long chains of filters on large frames can
run in fewer parts on one computer than on another because of this limit.

The restrictions are what make all of this possible: constant formats and sizes,
output frame *n* from input frames *n* only, rows declared by windows, and the
per-frame work split into a fallible part (*beginFrame*, which sees and sets
frame properties) and an infallible part (*process*, which only sees rows).

Inputs may differ from the output in size. A window's offset shifts the rows
read: for a crop by the rows cropped off the top, for borders by minus the top
border, and for a stack by minus the row each input starts at. Rows that a
window maps past an input's top or bottom are simply not read. Filters running
together follow windows into the plane of the same number, at any rate and
shifted by any offset, and compute only the rows that something reads:
SeparateFields reads two rows of its frame for every one it writes and
DoubleWeave half a row. An input whose window reads another plane, such as a
mask the size of the luma plane standing in for subsampled chroma, is requested
as a frame whenever a plane is processed, and the window then only says which
of its rows are read.

A filter whose output format or size varies, or that asks for it with
tfWholeFrames (see VSTiledFilterFlags_), makes every frame whole instead, the
way a filter made with createVideoFilter_ does, and never runs together with
other filters. Its inputs come as frames of any format and size, *process* is
called once per plane over the whole plane, and VSFilterBeginFrame_ learns each
frame's format and size, choosing the output's where they vary. So one
implementation serves every clip: the std filters that are tiled filters keep
no second path for variable clips. It is also the quickest way to port a filter
whose kernels expect whole planes (see VSTileBuffer_).

A filter that reads several planes of a clip to write one gives the clip as an
input once for each of them. Filters that need other frames use
createVideoFilter_.

With filter timing enabled, the filters running together are timed as one: they
share bands, buffers and caches, so their time can't be told apart. All of it
counts as the time of the filter whose frame was requested, and
getNodeUnitMembers_ tells which filters had rows computed together with it.

Setting the environment variable ``VS_TILED_FUSION`` to ``0`` makes every tiled
filter produce whole frames, for comparing the two. getTiledPlan_ (in Python
``VideoNode.tiled_plan``) tells which filters a frame runs together with, and
why the frames of the others are requested instead.

Two more environment variables replace the cache budgets the core plans with,
for measuring them on other CPUs. Each is a number of bytes:

* ``VS_TILED_BAND_BUDGET`` is what one band of rows may take in all the buffers
  of a plane together, which sets how many rows a band has (131072 unless set).
  It has more rows where the buffers are large enough for them anyway, as those
  for fields that are woven back often are.

* ``VS_TILED_RING_MEMORY`` is what the rows kept around for the halos of the
  filters running together may take. Unless set it is two thirds of the L3 cache
  there is for each thread of the CPU, at least 524288 and at most 4194304, or
  1048576 when the size of the L3 cache isn't known. Where the cores don't all have
  the same it is two thirds of the average, but not more than the threads with the
  least have, and not more than 1048576 when some have none.

A value that isn't only digits is ignored. Like ``VS_TILED_FUSION``, they are
read once, the first time the core needs them.

----------

.. _VSFilterBeginFrame:

typedef int (VS_CC \*VSFilterBeginFrame)(int n, const VSVideoInfo_ \*const \*inputInfo, VSVideoInfo_ \*outputInfo, const VSMap_ \*const \*inputProps, VSMap_ \*outputProps, void \**frameState, void \*instanceData, char \*errorMessage, int errorMessageSize, VSCore_ \*core, const VSAPI_ \*vsapi)

   Sets the properties of an output frame before any of its pixels exist.
   Tiled filters, frame maps and plane maps share it. Filters that run
   together are begun inputs first, so their output properties are final by
   the time a consumer sees them.

   *n*
      The number of the frame being made, always the filter's own. When filters
      run together through a frame map, each gets the number of its own frame
      that the requested frame comes from, which need not be the requested one.

   *inputInfo*
      The video infos of the frames the output frame is made from, in the same
      order as *inputProps*: each input's, with the format and size of its
      frame, which vary from frame to frame where the input's do.

   *outputInfo*
      The output's video info with the format and size of the frame being made.
      Where the output's vary they start as those of the first input's frame
      (for a plane map, of the input giving the planes), and a tiled filter
      may change them to choose its frame's, which is then checked like a
      clip of that format and size at creation. Nothing else of it may change,
      or the frame fails.

   *inputProps*
      The properties of the frames the output frame is made from: for a tiled
      filter or a plane map frame *n* of each input, in the order they were
      given, and for a frame map the one frame VSFilterMapFrame_ picked.

   *outputProps*
      The output frame's properties, which start as a copy of the first of
      *inputProps*.

   *frameState*
      For a tiled filter, per frame state, for example values derived from the
      properties, which every VSTiledFilterProcess_ call of the frame and
      VSTiledFilterEndFrame_ receive. Starts as NULL. For a frame map or a
      plane map, which have neither, *frameState* is NULL.

   *errorMessage*
      On failure, a message of at most *errorMessageSize* bytes, terminator
      included.

   Return non-zero on success. On failure the frame fails with the message.

   The result must only depend on *n*, *inputInfo*, *inputProps* and the
   instance data. When filters run together it is called inside another
   filter's frame request, once for every request of a frame that nothing
   caches, which can be on several threads at the same time for the same *n*.

----------

.. _VSTiledFilterProcess:

typedef void (VS_CC \*VSTiledFilterProcess)(const VSTileRegion_ \*region, const VSTileBuffer_ \*src, const VSTileBuffer_ \*dst, void \*frameState, void \*instanceData)

   Writes rows *region->rowStart* to *region->rowEnd* - 1 of plane
   *region->plane* to *dst*.

   *src* has one buffer per input: the plane that input's window for the
   plane being written names (see VSTileWindow_), with its rows numbered in
   that plane, or a buffer with a NULL *ptr* when the window names none.
   Inputs must never be written.

   Only the rows the window maps *rowStart* to *rowEnd* to may be read, and of
   those only the ones inside the plane: rows past its top or bottom never
   exist. A filter that wants a row past an edge clamps the row number to the
   plane, which lands on a row it may read whenever it may read any. Mirroring
   the row number does so only when the halo on the other side reaches the
   mirrored row, so a filter that mirrors declares its halos accordingly.
   Reading any other row gives rows of a different part of the plane once
   filters run together.

   A filter making whole frames gets each plane in one call and may read any
   row of its inputs' planes, which can differ in size from the output's. It
   gets a buffer with a NULL *ptr* for a plane an input doesn't have.

   The calls for a frame may come in any order and in bands of any height, and
   never write a row twice. They are made one at a time, so they may write to
   *frameState*, for example to use scratch memory VSFilterBeginFrame_
   allocated. When the core runs filters together it skips what nothing reads,
   both whole planes of a filter and rows of a plane, so a filter cannot count
   on every row of every plane being written.

   This function must not fail and must not call the API, since it runs inside
   other filters' frame requests when the core runs filters together. What can
   fail, such as allocating scratch memory, belongs in VSFilterBeginFrame_,
   which knows each frame's format and size.

----------

.. _VSTiledFilterEndFrame:

typedef void (VS_CC \*VSTiledFilterEndFrame)(void \*frameState, void \*instanceData)

   Releases what VSFilterBeginFrame_ put in *frameState*. Called once
   after every successful *beginFrame*, also when the frame fails later.


Frame maps
----------

Many filters only pick frames. Trim, Splice, Interleave, SelectEvery, Reverse
and the like output frames of their inputs as they are, at most with other
properties, and so do the filters that only set properties. A filter created
with createFrameMapVideoFilter_ says exactly that: it supplies a function from
an output frame number to an input and a frame of it, VSFilterMapFrame_, and
optionally a VSFilterBeginFrame_ for the properties. The core provides the
"getframe" function, which requests the one input frame and returns it, or a
copy of it with the properties *beginFrame* set.

Since the core knows which frame each output frame is, a tiled filter reading a
frame map sees through it. When nothing caches the frame map's frames and its
only consumer is a tiled filter, or another frame map seen through, requesting
them strictly spatially or never twice, the consumer asks the frame map which
frame it picks and goes on from that frame's producer. A tiled filter producing
it still runs together with the consumer, then at the frame number the frame map
picked, and the frame map's *beginFrame* runs as part of the consumer's request.
A frame map read by several tiled filters is seen through the same way when
they all run together for the same frame, as for a tiled filter read by
several.
A frame map that is not seen through is an ordinary node that requests frames.

Frame maps take any clip a filter made with createVideoFilter_ could pass on:
variable formats and sizes, and GPU resident clips, whose frames stay on the
GPU.

----------

.. _VSFilterMapFrame:

typedef int (VS_CC \*VSFilterMapFrame)(int n, int \*input, void \*instanceData)

   Says which frame output frame *n* is: sets ``*input`` to the index of the
   input it comes from, which is 0 on entry, and returns its frame number in
   that input. A number past either end of the input is clamped to it, as
   requestFrameFilter_ does. *n* is always one of the output's frames.

   Must not fail and must not call the API, and must give the same answer every
   time it is asked about the same *n*: the core may ask more than once and on
   several threads at the same time, and when a tiled filter sees through the
   frame map it asks from inside that filter's frame request.


Plane maps
----------

Other filters only move planes. ShufflePlanes, SplitPlanes and CopyFrameProps
output frames whose planes are planes of their inputs' frames, unchanged, and at
most set other properties. A filter created with createPlaneMapVideoFilter_ says
which input and plane each output plane is, all at the frame being made, and
optionally supplies a VSFilterBeginFrame_ for the properties. The core provides
the "getframe" function, which makes the output frame by sharing the input
frames' planes.

Tiled filters see through plane maps the way they see through frame maps: a
plane coming from a tiled filter behind the plane map is computed together with
the tiled filter reading it, even when it is another plane there, so splitting a
clip into planes, processing them and joining them again does not stop the
processing from running together with what follows. An input giving the same
plane for several output planes is requested as a frame instead, so the plane is
computed once and shared. An input that gives no plane only gives properties:
when the tiled filter making it runs together with the one reading the plane
map, its *beginFrame* runs and its pixels are never computed. When its frame is
requested instead, for one of the reasons getTiledPlan_ gives, such as being
shorter than the output, it is computed like any other.

Plane maps take CPU and GPU resident clips. Inputs giving planes must have a
constant format and size, unless one input gives every plane as itself, which
then gives each frame its format and size, as CopyFrameProps does for a clip of
any format; an input only giving properties can be any clip.
