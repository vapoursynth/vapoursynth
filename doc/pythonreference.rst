.. _pythonreference:

Python Reference
================

VapourSynth is separated into a core library and a Python module. This section
explains how the core library is exposed through Python and some of the
special things unique to Python scripting, such as slicing and output.

.. note::

   Any script executed through the vsscript api (that means vspipe, avfs, vsvfw or
   other API users) will have __name__ set to "__vapoursynth__" unlike normal Python
   scripts where it usually is "__main__".

VapourSynth Structure
#####################

Most operations in the VapourSynth library are performed through the singleton
core object. This core may load plugins, which all end up in their own unit,
or namespace, so to say, to avoid naming conflicts in the contained functions.
For this reason you call a plugin function with *core.unit.Function()*.

All arguments to functions have names that are lowercase and all function names
are CamelCase. Unit names are also lowercase and usually short. This is good to
remember as a general rule.

Grammar
#######

Slicing and Other Syntactic Sugar
*********************************

The VideoNode and AudioNode class (always called "clip" in practice) supports the full
range of indexing and slicing operations in Python. If you do perform a slicing
operation on a clip, you will get a new clip back with the desired frames.
Here are a few examples.

+---------------------------------+---------------------------------------------------------------+--------------------------------------------------------+
| Operation                       | Description                                                   | Equivalent                                             |
+=================================+===============================================================+========================================================+
| clip = clip[5]                  | Make a single frame clip containing frame number 5            | clip = core.std.Trim(clip, first=5, last=5)            |
+---------------------------------+---------------------------------------------------------------+--------------------------------------------------------+
| clip = clip[5:11]               | Make a clip containing frames 5 to 10 [#f1]_                  | clip = core.std.Trim(clip, first=5, last=10)           |
|                                 |                                                               |                                                        |
|                                 |                                                               | clip = core.std.AudioTrim(clip, first=5, last=10)      |
+---------------------------------+---------------------------------------------------------------+--------------------------------------------------------+
| clip = clip[::2]                | Select even numbered frames                                   | clip = core.std.SelectEvery(clip, cycle=2, offsets=0)  |
+---------------------------------+---------------------------------------------------------------+--------------------------------------------------------+
| clip = clip[1::2]               | Select odd numbered frames                                    | clip = core.std.SelectEvery(clip, cycle=2, offsets=1)  |
+---------------------------------+---------------------------------------------------------------+--------------------------------------------------------+
| clip = clip[::-1]               | Reverses a clip                                               | clip = core.std.Reverse(clip)                          |
|                                 |                                                               |                                                        |
|                                 |                                                               | clip = core.std.AudioReverse(clip)                     |
+---------------------------------+---------------------------------------------------------------+--------------------------------------------------------+
| clip = clip1 + clip2            | The addition operator can be used to splice clips together    | clip = core.std.Splice([clip1, clip2], mismatch=False) |
|                                 |                                                               |                                                        |
|                                 |                                                               | clip = core.std.AudioSplice([clip1, clip2])            |
+---------------------------------+---------------------------------------------------------------+--------------------------------------------------------+
| clip = clip * 10                | The multiplication operator can be used to loop a clip [#f2]_ | clip = core.std.Loop(clip, times=10)                   |
|                                 |                                                               |                                                        |
|                                 |                                                               | clip = core.std.AudioLoop(clip, times=10)              |
+---------------------------------+---------------------------------------------------------------+--------------------------------------------------------+

.. [#f1] Note that frame numbers, like python arrays, start counting at 0 and the end value of slicing is not inclusive

.. [#f2] Note that the factor must be 1 or more. Unlike *times* in Loop, multiplying by 0 is an error rather than a way to repeat the clip up to the maximum frame count


Filters can be chained with a dot::

   clip = clip.std.Trim(first=100, last=2000).std.FlipVertical()

Which is equivalent to::

   clip = core.std.FlipVertical(core.std.Trim(clip, first=100, last=2000))
   
Function Arguments, Return Types and Property Type Deduction in Python
**********************************************************************

VapourSynth internally uses a very simple map of key-value pairs to pass values to and from functions.
As a result of this every key is actually a one dimensional array of values of a single type. The Python bindings
try to hide this as best as possible to make things less annoying. For example a function returning only a single key
will have the only the array itself returned and an array with a single value will in turn only have the single value returned.

Similarly function arguments are first converted to the appropriate type specified by the function's argument string or fails if this isn't possible.
There is however one quirk where the data type's type hint (utf-8/non-printable raw data) is set based on whether a *str* or a *bytes*/*bytearray*
object is passed. Likewise a *str* object will be returned for all utf-8 hinted data and a bytes object for all other types,
as well as for utf-8 hinted data that isn't actually valid utf-8.

Frame properties and "anything goes" function arguments have much stricter type requirements since the underlying type has to be possible to deduce from them.
When using this type of functions, such as SetFrameProps, or property assignment it may be necessary to convert to int, float, str or bytes explicitly
to make things works.

Python Keywords as Filter Arguments
***********************************

If a filter's argument happens to be a Python keyword, you may append
an underscore to the argument's name when invoking the filter. The Python
module will strip one trailing underscore (if present) from all filter arguments before
passing them to the filters.

::

   clip = core.plugin.Filter(clip, lambda_=1)

Another way to deal with such arguments is to place them in a dictionary::

   kwargs = { "lambda": 1 }
   clip = core.plugin.Filter(clip, **kwargs)

VapourSynth will also support the PEP8 convention of using a single trailing
underscore to prevent collisions with python keywords.

Windows File Paths
******************

If you have a string containing backslashes, you must either prefix the
string with "r", or duplicate every single backslash. The reason is
that the backslash is an escape character in Python.

Correct example::

   "B:/VapourSynth/VapourSynth.dll"
   "B:\\VapourSynth\\VapourSynth.dll"
   r"B:\VapourSynth\VapourSynth.dll"

Output
******

The normal way of specifying the clip(s) to output is to call
*clip.set_output()*. All standard VapourSynth components only use output
index 0, except for vspipe, where it's configurable and defaults to 0, and
whose mkv output writes every output unless one is selected.
There are also other variables that can be set to control how a format is
output. For example, setting *alt_output=1* changes the packing of the
YUV422P10 format to one that is common in professional software (like Adobe
products). Note that currently *alt_output* modes only has an effect with
YUV420P8 (I420, IYUV), YUV422P8 (YUY2, UYVY) and YUV422P10 (v210).

An example on how to get v210 output::

   some_clip = core.resize.Bicubic(clip, format=vs.YUV422P10)
   some_clip.set_output(alt_output=1)

An example on how to get UYVY output::

   some_clip = core.resize.Bicubic(clip, format=vs.YUV422P8)
   some_clip.set_output(alt_output=2)

Raw Access to Frame Data
************************

The VideoFrame and AudioFrame classes contains one picture/audio chunk and all the metadata
associated with it. It is possible to access the raw data using either
*get_read_ptr(plane)* or *get_write_ptr(plane)* and *get_stride(plane)* with ctypes.

A more Python friendly wrapping is also available where each plane/channel can be accessed
as a Python array using *frame[plane/channel]*.

To get a frame simply call *get_frame(n)* on a clip. Should you desire to get
all frames in a clip, use this code::

   for frame in clip.frames():
       # Do stuff with your frame
       pass

Classes and Functions
#####################

.. py:attribute:: core

   Gets the singleton Core object. If it is the first time the function is called,
   the Core will be instantiated with the default options. This is the preferred
   way to reference the core.
   
.. py:function:: get_include()

   Returns the full path to the VapourSynth headers.
   
.. py:function:: get_plugin_dir()

   Returns the full path to the auto-loaded plugin directory.
   
.. py:function:: get_vsscript()

   Returns the full path to the VSScript library.

.. py:function:: get_outputs()

   Return a read-only mapping of all outputs registered on the current environment.

   The mapping will automatically update when a new output is registered.

.. py:function:: get_output([index = 0])

   Get a previously set output node. Throws an error if the index hasn't been
   set. Will return a VideoOutputTuple containing *alpha* and the *alt_output* setting for video output and an AudioNode for audio.

.. py:function:: clear_output([index = 0])

   Clears a clip previously set for output.

.. py:function:: clear_outputs()

   Clears all clips set for output in the current environment.

.. py:function:: construct_signature(signature, return_signature[, injected=None, name=None])

   Creates a *inspect.Signature* object for the given registration signature.

   If *injected* is not None, the default of the first argument of the signature will be replaced with the value supplied with injected.


.. py:function:: register_on_destroy(callback)

   Registers a callback that is called when the script is being finalized.
   This allows you to release resources at the end of a script.

   A callback must be registered with every script that is run,
   even if the code is being reused in multiple script runs.

   No new callbacks can be registered when the script is already being finalized.

.. py:function:: unregister_on_destroy(callback)

   Unregisters a previously added callback.

.. py:class:: Core

   The *Core* class uses a singleton pattern. Use the *core* attribute to obtain an
   instance. All loaded plugins are exposed as attributes of the core object.
   These attributes in turn hold the functions contained in the plugin.
   Use *plugins()* to obtain a full list of all currently loaded plugins
   you may call this way.

   .. py:attribute:: num_threads

      The number of concurrent threads used by the core. Can be set to change the number. Setting to a value less than one makes it default to the number of hardware threads.

   .. py:attribute:: max_cache_size

      Set the upper framebuffer cache size after which memory is aggressively
      freed. The value is in megabytes.

   .. py:attribute:: used_cache_size

      The size of the core's current cache. The value is in bytes.

   .. py:method:: clear_cache()

      Frees all memory used by internal caches. Useful when suspending or switching between multiple core instances.

   .. py:method:: set_vulkan_device(index)

      Selects the Vulkan device used for GPU filters, by an index from
      *vulkan_devices*. Must be called before the device is first used, i.e.
      before any GPU filter is created; the automatic choice is the most
      powerful usable device. See :doc:`gpufilters`.

   .. py:attribute:: vulkan_devices

      A list with one dict per Vulkan device on the system, usable or not:
      *index*, *name*, *api_version*, *type*, *device_memory*, *usable*,
      *reason* (why an unusable device is unusable) and *uuid* (in hexadecimal,
      the same one other APIs such as CUDA report for the device). Works without
      initializing GPU support on the core.

   .. py:attribute:: vulkan_device_info

      A dict describing the core's active Vulkan device: *name*,
      *vendor_id* (0x1002 for AMD, 0x10de for NVIDIA and 0x8086 for Intel),
      *device_memory*, *budget* (what the driver says the process may use
      right now), *allocated* (current VapourSynth VRAM use), *limit* (the
      eviction limit), *unified_memory* (whether the device's memory is
      system RAM), *extensions* (a tuple with the names of the enabled
      Vulkan device extensions, see :doc:`gpufilters`), *uuid* (as in
      *vulkan_devices*) and *export_handle_type* and
      *semaphore_export_handle_type* (the kinds of handle GPU frames and
      semaphores can be exported as, a ``VkExternalMemoryHandleTypeFlagBits``
      and a ``VkExternalSemaphoreHandleTypeFlagBits`` value, 0 where the device
      can't export them). Accessing it initializes the device like the first
      GPU filter would.

   .. py:attribute:: max_vram_cache_size

      The upper GPU frame cache size after which video memory is aggressively
      freed, the equivalent of *max_cache_size* for the device. The value is in
      megabytes and can be set to change it.

      The default is two thirds of the driver reported budget, leaving the rest
      for the transient working sets of large processing filters and for
      whatever the desktop needs after the budget was sampled. It is derived
      when the Vulkan device is created, so reading this before any GPU filter
      exists returns 0; setting it beforehand is respected and suppresses the
      default. Values below 256 MB are raised to that floor, the size of two
      allocator blocks: a smaller limit is exceeded by the first GPU frame and
      wedges the session into permanent cache pressure.

      On a device with *unified_memory* the budget is a share of system RAM
      rather than separate hardware, and the default is deliberately
      conservative: an eighth of the machine's memory at most, and never enough
      that it and *max_cache_size* together leave less than a quarter of the
      machine free. Video memory taken there is slow to come back — a block
      only returns to the driver once every frame carved out of it is gone — so
      a workload that wants more should ask for it here rather than have the
      default guess high. Both caches stop growing, and frame production is
      throttled, once their combined use approaches the ceiling. The startup
      log says which limit ended up in effect.

   .. py:attribute:: core_version

      Returns the core version as VapourSynthVersion tuple.

      .. note::

         If you are writing a library, and are not retrieving this from the proxy,
         you should consider using *vapoursynth.__version__* instead not to have to
         unnecessarily fetch the core and lock inside an environment.

   .. py:attribute:: api_version

      Returns the api version as VapourSynthAPIVersion tuple.

      .. note::

         If you are writing a library, and are not retrieving this from the proxy,
         you should consider using *vapoursynth.__api_version__* instead not to have to
         unnecessarily fetch the core and lock inside an environment.

   .. py:attribute:: flags

      The flags the core was created with, as an int holding a combination of
      the CoreCreationFlags values such as ENABLE_GRAPH_INSPECTION.

   .. py:attribute:: timings

      A :class:`CoreTimings` object that turns filter timing on and off for the
      whole core. The time measured for each node is read from the *timings*
      attribute of the node.

   .. py:method:: plugins()

      Containing all loaded plugins.

   .. py:method:: get_video_format(id)

      Retrieve a Format object corresponding to the specified id. Invalid ids throw an exception.

   .. py:method:: query_video_format(color_family, sample_type, bits_per_sample[, subsampling_w = 0, subsampling_h = 0])

      Retrieve a Format object corresponding to the format information, Invalid formats throw an exception.

   .. py:method:: create_video_frame(format, width, height)

      Creates a new frame with uninitialized planes with the given dimensions and format.
      This function is safe to call within a frame callback.

      Raises *ValueError* for zero or negative dimensions and for dimensions that aren't a multiple of the format's subsampling factor.

   .. py:method:: add_log_handler(handler_func)

      Installs a custom handler for the various error messages VapourSynth emits.
      The message handler is per Core instance.
      Returns a LogHandle object.
      *handler_func* is a callback function of the form *func(MessageType, message)*.
      The handler runs on whichever thread delivers the message, often one of
      the core's worker threads, so it must not request frames, destroy the
      environment or otherwise wait for processing to finish. It may log and
      add or remove log handlers, itself included. Exceptions it raises are
      printed and otherwise ignored.
      Once the interpreter has begun shutting down, handlers are no longer
      called; warnings and errors logged after that point go to stderr.

   .. py:method:: remove_log_handler(handle)

      Removes a custom handler.

   .. py:method:: log_message(message_type, message)

      Send a message through VapourSynth’s logging framework.

   .. py:method:: rule6()

      Illegal behavior detection.

.. py:class:: CoreTimings

   Controls filter timing for a core and is obtained from *Core.timings*.
   While timing is enabled, the time spent in each filter's "getframe"
   function is added up per node and can be read from the *timings* attribute
   of the node.

   .. py:attribute:: enabled

      Whether filter timing is enabled. Can be set to turn it on or off. It is
      off by default, and turning it off only stops the counters from
      increasing.

   .. py:attribute:: freed_nodes

      The combined time, in nanoseconds, of the nodes that were freed while
      timing was enabled. Set it to 0 to reset the counter.

.. py:class:: Local

   Internally, there can be more than one core. This is usually the case in previewer-applications.
   Use this class to store variables that depend on the currently active core.

   .. code::

        l = Local()
        l.test = 1


.. py:class:: VideoNode

   Represents a video clip. The class itself supports indexing and slicing to
   perform trim, reverse and selectevery operations. Several operators are also
   defined for the VideoNode class: addition appends clips and multiplication
   repeats them. Note that slicing and indexing always return a new VideoNode
   object and not a VideoFrame.

   .. py:attribute:: format

      A Format object describing the frame data. If the format can change
      between frames, this is the undefined format: its ``color_family`` is
      UNDEFINED and its ``id`` is NONE. It is never None.

   .. py:attribute:: width

      The width of the video. This value will be 0 if the width and height can
      change between frames.

   .. py:attribute:: height

      The height of the video. This value will be 0 if the width and height can
      change between frames.

   .. py:attribute:: num_frames

      The number of frames in the clip.

   .. py:attribute:: gpu_resident

      True when the clip's frames live in video memory, i.e. when its filter
      was created with *ffGPUOutput*. Such a clip's pixel data cannot be read
      from Python until it has passed through *std.GPUDownload*.

      A script may still leave its outputs GPU resident: *set_output()* stores
      the node exactly as given, and whoever consumes the output decides where
      the download goes — *output()* inserts one itself, and so do the VSScript
      functions vspipe and most applications use, each with a log message. Only
      a consumer that explicitly asks for GPU residency receives it unwrapped.
      The one requirement *set_output()* imposes is that a clip and its alpha
      have the same residency, so a consumer never has to bridge the two per
      frame. See :doc:`gpufilters`.

   .. py:attribute:: fps

      The framerate represented as a *Fraction*. It is 0/1 when the clip has a variable
      framerate.

      .. py:attribute:: numerator

         The numerator of the framerate. If the clip has variable framerate, the value will be 0.

      .. py:attribute:: denominator

         The denominator of the framerate. If the clip has variable framerate, the value will be 0.

   .. py:attribute:: fps_num

      Deprecated, use *fps.numerator* instead

   .. py:attribute:: fps_den

      Deprecated, use *fps.denominator* instead

   .. py:method:: get_frame(n)

      Returns a VideoFrame from position *n*.

   .. py:method:: get_frame_async(n)

      Returns a concurrent.futures.Future-object which result will be a VideoFrame instance or sets the
      exception thrown when rendering the frame.

      *The future will always be in the running or completed state*

   .. py:method:: get_frame_async(n, cb: callable)
      :noindex:

      Renders a frame in another thread. When the frame is rendered, it will either call `cb(Frame, None)` on success
      or `cb(None, Exception)` if something fails.

      Added: R58

   .. py:method:: set_output(index = 0, alpha = None, alt_output = 0)

      Set the clip to be accessible for output. This is the standard way to
      specify which clip(s) to output. All VapourSynth tools (vsvfw, vsfs,
      vspipe) use the clip in *index* 0. It's possible to specify an additional
      containing the *alpha* to output at the same time. Currently only vspipe
      takes *alpha* into consideration when outputting.
      The *alt_output* argument is for optional alternate output modes. Currently
      it controls the FOURCCs used for VFW-style output with certain formats.

   .. py:method:: output(fileobj[, y4m = False, progress_update = None, prefetch = 0, backlog=-1])

      Write the whole clip to the specified file handle. It is possible to pipe to stdout by specifying *sys.stdout* as the file.
      YUV4MPEG2 headers will be added when *y4m* is true.
      The current progress can be reported by passing a callback function of the form *func(current_frame, total_frames)* to *progress_update*.
      The *prefetch* argument is only for debugging purposes and should never need to be changed.
      The *backlog* argument is only for debugging purposes and should never need to be changed.

      Every frame has to have the dimensions and format the clip declares, and a frame carrying an *_Alpha* property has to carry a single CPU resident frame of the same dimensions and bit depth in it.
      Anything else raises an exception at that frame, and the frames prefetched so far are released with it.

      Writes are completed in full: a raw stream that accepts fewer bytes than offered is written to again with the rest, and a non-blocking raw stream that accepts nothing raises *BlockingIOError*.

   .. py:method:: frames([prefetch=None, backlog=None, close=False, collect_garbage=True])

      Returns an iterator over all VideoFrames in the clip. It will render multiple frames concurrently.
      It stops requesting frames when it's no longer used. Its *close()* method ends it as well, and returns once the frames that were being rendered are done.

      The *prefetch* argument defines how many frames are rendered concurrently. Is only there for debugging purposes and should never need to be changed.
      The *backlog* argument defines how many unconsumed frames (including those that did not finish rendering yet) vapoursynth buffers at most before it stops rendering additional frames. This argument is there to limit the memory this function uses storing frames.
      The *close* argument determines if the frame should be closed after each iteration step. It defaults to false to remain backward compatible.
      The *collect_garbage* argument determines if gc.collect() is called when the iteration ends. It defaults to true to remain backward compatible.

   .. py:method:: clear_cache()

      Frees all memory used by this node's internal cache.

   .. py:attribute:: node_name

      The name the node's filter was created with, such as "Trim".

   .. py:attribute:: mode

      The node's filter mode, a FilterMode value (PARALLEL, PARALLEL_REQUESTS,
      UNORDERED or FRAME_STATE).

   .. py:attribute:: dependencies

      A tuple of the nodes this node's filter requests frames from.

   .. py:attribute:: timings

      The time, in nanoseconds, spent in the node's filter while filter timing
      was enabled on the core, see :class:`CoreTimings`. Set it to 0 to reset
      the counter; other values are refused. A tiled filter's time includes
      the filters whose rows were computed together with its own, see
      *unit_members*.

   .. py:method:: is_inspectable(version=None)

      Returns a truthy value if you can use the node inspection API with a given version.
      The python inspection-api is versioned, as the underlying API is unstable at the time of writing.
      The version number will be incremented every time the python API changes.
      There will be no attempt to maintain backwards compatibility as long as the API is marked as unstable.

      This method may never return a truthy value.

      This is the only stable function of the inspection API, which exposes how a node was created.
      The basic node information in *node_name*, *mode*, *dependencies* and *timings* is part of the
      stable API and always available.

      .. note::

         Graph inspection has to be enabled when the core is created, and it's off by default, standalone
         Python scripts included. The backing environment decides: vspipe enables it for its graph options,
         and a standalone script can call *_try_enable_introspection(0)* before it first uses the core.

      .. warning::

         The graph-inspection-api is unstable. Omitting the version-argument will therefore always return
         False.

      The current version of the unstable python graph-inspection API is 0.

      Added: R58

      :param version: If None, it will use the version number of the last stable API.

   .. py:attribute:: unit_members

      The filters whose rows were computed together with this tiled filter's
      while filter timing was enabled, as (node, frames) tuples in the order
      they first took part. *frames* is the number of this filter's frames
      each took part in. Their time is part of this filter's *timings*, as
      they share its bands, buffers and caches, and setting *timings* to 0
      empties this as well. Frame and plane maps compute no rows and are not
      listed. See getNodeUnitMembers in the C API documentation.

      Like the inspection API it needs the core the module was built for.

      Added: R84

   .. py:method:: tiled_plan(n = 0)

      Plans frame *n* the way requesting it would, but without requesting or
      computing anything or changing how frames are made. Returns a
      :class:`TiledPlan` telling which filters the frame runs together with
      and why the frames of the others are requested instead. Returns None
      when the node's filter is no tiled filter, the only kind that runs
      others together with itself. See getTiledPlan in the C API
      documentation, which lists the reasons.

      Like the inspection API it needs the core the module was built for, but
      it works whether the core was created with graph inspection enabled or
      not, and its reasons may change along with the planner.

      Added: R84

.. py:class:: TiledPlan

   What :meth:`VideoNode.tiled_plan` returns; printing it lists all of it.
   ``node in plan`` tells whether *node* runs together with the others,
   comparing the filters nodes wrap rather than the node objects.

   .. py:attribute:: node

      The node planned.

   .. py:attribute:: frame

      The number of the frame planned.

   .. py:attribute:: nodes

      The filters running together, in the order they are begun, *node* last,
      as (node, frame, props_only) tuples. *frame* is the frame each makes,
      which a frame map on the way to it can make another than the frame
      planned. *props_only* is True for a filter that only frame properties
      are taken from, which is begun but never computed.

   .. py:attribute:: externals

      The frames requested instead, as (node, frame, reason) tuples, the
      reason being one of the names getTiledPlan gives.

   .. py:attribute:: planes

      Per plane of *node*, a (band, ring_bytes) tuple. *band* is how many rows
      the filters running together work on at a time. That is the plane's
      height when *node* runs alone, -1 when its size varies, which makes the
      plane whole at the size of each frame, and 0 for a plane shared with a
      requested frame. *ring_bytes* is the bytes of the rows kept between the
      filters. Empty when the format of *node* varies, as its frames then
      differ in how many planes they have.

   .. py:method:: reason(node, frame=None)

      Why a frame of *node*, or frame *frame* of it when that is given, is
      requested instead of computed with the others. None when no such frame
      is requested.

.. py:class:: VideoOutputTuple

      This class is returned by get_output if the output is video.

      .. py:attribute:: clip

         A VideoNode-instance containing the color planes.

      .. py:attribute:: alpha

         A VideoNode-instance containing the alpha planes.

      .. py:attribute:: alt_output

         An integer with the alternate output mode to be used. May be ignored if no meaningful mapping exists.

.. py:class:: VideoFrame

   This class represents a video frame and all metadata attached to it.

   .. py:attribute:: format

      A Format object describing the frame data.

   .. py:attribute:: width

      The width of the frame.

   .. py:attribute:: height

      The height of the frame.

   .. py:attribute:: readonly

      If *readonly* is True, the frame data and properties cannot be modified.

   .. py:attribute:: gpu_resident

      True when the frame's planes live in video memory. Reading pixel data of
      such a frame raises an error rather than downloading it silently: plane
      indexing (``frame[0]``, which is what numpy goes through), *readchunks()*,
      *get_read_ptr()* and *get_write_ptr()* are all guarded. Pass the clip
      through *std.GPUDownload* first. Dimensions, format, stride and frame
      properties are unaffected — properties are always CPU side and work
      normally either way. See :doc:`gpufilters`.

   .. py:attribute:: props

      This attribute holds all the frame's properties as a dict. They are also mapped as sub-attributes for
      compatibility with older scripts. Nodes and functions cannot be stored as frame properties;
      assigning one raises an error. For more information, see:
      `API Reference <apireference.html#reserved-frame-properties>`_
      Note: This includes the data for matrix, transfer and primaries. (_Matrix,
      _Transfer, _Primaries) See `Resize <functions/video/resize.html>`_ for more information.

   .. py:method:: copy()

      Returns a writable copy of the frame.

      This works on a GPU resident frame: the copy shares the planes and only
      the properties become independently writable, which is what property
      editing in *std.ModifyFrame* needs. Pixel access on the copy is not allowed.

   .. py:method:: close()

      Forcefully releases the frame. Once freed, you cannot call any function on the frame, nor use the associated
      FrameProps.

      To make sure you don't forget to close the frame, the frame is now a context-manager that automatically calls
      this method for you:

      .. code::

           with core.std.BlankClip().get_frame(0) as f:
               print(f.props)

   .. py:attribute:: closed

      Tells you if the frame has been closed. It will be False if the close()-method has not been called yet.

   .. py:method:: get_read_ptr(plane)

      Returns a pointer to the raw frame data. The data may not be modified.
      Note that this is a thin wrapper for the underlying
      C-api and as such calls to *get_write_ptr*, including the ones made internally by other functions in the Python bindings,
      may invalidate any pointers previously gotten to the frame with
      *get_read_ptr* when called.

   .. py:method:: get_write_ptr(plane)

      Returns a pointer to the raw frame data. It may be modified using ctypes
      or some other similar python package.  Note that this is a thin wrapper for the underlying
      C-api and as such calls to *get_write_ptr*, including the ones made internally by other functions in the Python bindings,
      may invalidate any pointers previously gotten to the frame with
      *get_read_ptr* when called.

   .. py:method:: get_stride(plane)

      Returns the stride between lines in a *plane*.

   .. py:method:: readchunks()

      This method is usually used to dump the contents of a VideoFrame to disk.
      The returned generator yields contiguous chunks of the VideoFrame memory.

      .. code::
      
         with open('output.raw', 'wb') as file:
            with vs.core.std.BlankClip(color=[25, 50, 60]).get_frame(0) as f:
               for chunk in f.readchunks():
                  file.write(chunk)

      .. note::
         Usually, the frame contents will be held in a contiguous array, and this method will
         yield *n_planes* of data chunks each holding the entire plane. Don't, however, take this
         for granted, as it may not be the case, and you will iterate over lines of plane data
         instead, which are assured to be contiguous.

         If you want to safely read the whole plane, use frame[plane_idx] to get the plane memoryview.

.. py:class:: VideoFormat

   This class represents all information needed to describe a frame format. It
   holds the general color type, subsampling, number of planes and so on.
   The names map directly to the C API so consult it for more detailed
   information.

   .. py:attribute:: id

      A unique *id* identifying the format.

   .. py:attribute:: name

      A human readable name of the format.

   .. py:attribute:: color_family

      Which group of colorspaces the format describes.

   .. py:attribute:: sample_type

      If the format is integer or floating point based.

   .. py:attribute:: bits_per_sample

      How many bits are used to store one sample in one plane.

   .. py:attribute:: bytes_per_sample

      The actual storage is padded up to 2^n bytes for efficiency.

   .. py:attribute:: subsampling_w

      The subsampling for the second and third plane in the horizontal
      direction.

   .. py:attribute:: subsampling_h

      The subsampling for the second and third plane in the vertical direction.

   .. py:attribute:: num_planes

      The number of planes the format has.

   .. py:method:: replace(core=None, **kwargs)

      Returns a new format with the given modifications.

      The only supported attributes that can be replaced are `color_family`,
      `sample_type`, `bits_per_sample`, `subsampling_w`, `subsampling_h`.

      The optional `core`-parameter defines on which core the new format
      should be registered. This is usually not needed and defaults
      to the core of the current environment.

.. py:class:: AudioNode

   Represents an audio clip. The class itself supports indexing and slicing to
   perform trim, reverse and selectevery operations. Several operators are also
   defined for the AudioNode class: addition appends clips and multiplication
   repeats them. Note that slicing and indexing always return a new AudioNode
   object and not a AudioFrame.

   .. py:attribute:: sample_type

      If the format is integer or floating point based.

   .. py:attribute:: bits_per_sample

      How many bits are used to store one sample in one plane.

   .. py:attribute:: bytes_per_sample

      The actual storage is padded up to 2^n bytes for efficiency.

   .. py:attribute:: channel_layout

      A mask of used channels.

   .. py:attribute:: num_channels

      The number of channels the format has.

   .. py:attribute:: sample_rate

      Playback sample rate.

   .. py:attribute:: num_samples

      The number of samples in the clip.

   .. py:attribute:: num_frames

      The number of frames in the clip. Every frame holds 3072 samples
      (VS_AUDIO_FRAME_SAMPLES in the C API), except the last one, which can
      hold fewer.

   .. py:attribute:: channels

      The *channel_layout* as a ChannelLayout, an int that can be iterated to
      get the AudioChannels values it contains, and that supports ``in`` and
      ``len()``.

   .. py:method:: get_frame(n)

      Returns an AudioFrame from position *n*.

   .. py:method:: get_frame_async(n)

      Returns a concurrent.futures.Future-object which result will be an AudioFrame instance or sets the
      exception thrown when rendering the frame.

      *The future will always be in the running or completed state*

   .. py:method:: set_output(index = 0)

      Set the clip to be accessible for output.

   .. py:method:: output(fileobj[, wav = False, w64 = False, progress_update = None, prefetch = 0, backlog=-1])

      Write the whole audio to the specified file handle. It is possible to pipe to stdout by specifying *sys.stdout* as the file.
      A WAV or WAVE64 header can be written by enabling *wav* or *w64* respectively; these options are mutually exclusive.
      The current progress can be reported by passing a callback function of the form *func(current_frame, total_frames)* to *progress_update*.
      The *prefetch* argument is only for debugging purposes and should never need to be changed.
      The *backlog* argument is only for debugging purposes and should never need to be changed.

      Writes are completed in full: a raw stream that accepts fewer bytes than offered is written to again with the rest, and a non-blocking raw stream that accepts nothing raises *BlockingIOError*.

      Added: R74

   .. py:method:: frames([prefetch=None, backlog=None, close=False, collect_garbage=True])

      Returns an iterator over all AudioFrames in the clip. It will render multiple frames concurrently.
      It stops requesting frames when it's no longer used. Its *close()* method ends it as well, and returns once the frames that were being rendered are done.

      The *prefetch* argument defines how many frames are rendered concurrently. Is only there for debugging purposes and should never need to be changed.
      The *backlog* argument defines how many unconsumed frames (including those that did not finish rendering yet) vapoursynth buffers at most before it stops rendering additional frames. This argument is there to limit the memory this function uses storing frames.
      The *close* argument determines if the frame should be closed after each iteration step. It defaults to false to remain backward compatible.
      The *collect_garbage* argument determines if gc.collect() is called when the iteration ends. It defaults to true to remain backward compatible.

   .. py:method:: clear_cache()

      Frees all memory used by this node's internal cache.

   .. py:attribute:: node_name

      The name the node's filter was created with, such as "AudioTrim".

   .. py:attribute:: mode

      The node's filter mode, a FilterMode value (PARALLEL, PARALLEL_REQUESTS,
      UNORDERED or FRAME_STATE).

   .. py:attribute:: dependencies

      A tuple of the nodes this node's filter requests frames from.

   .. py:attribute:: timings

      The time, in nanoseconds, spent in the node's filter while filter timing
      was enabled on the core, see :class:`CoreTimings`. Set it to 0 to reset
      the counter; other values are refused.

   .. py:method:: is_inspectable(version=None)

      Returns a truthy value if you can use the node inspection API with a given version.
      The python inspection-api is versioned, as the underlying API is unstable at the time of writing.
      The version number will be incremented every time the python API changes.
      There will be no attempt to maintain backwards compatibility as long as the API is marked as unstable.

      This method may never return a truthy value.

      This is the only stable function of the inspection API, which exposes how a node was created.
      The basic node information in *node_name*, *mode*, *dependencies* and *timings* is part of the
      stable API and always available.

      .. note::

         Graph inspection has to be enabled when the core is created, and it's off by default, standalone
         Python scripts included. The backing environment decides: vspipe enables it for its graph options,
         and a standalone script can call *_try_enable_introspection(0)* before it first uses the core.

      .. warning::

         The graph-inspection-api is unstable. Omitting the version-argument will therefore always return
         False.

      The current version of the unstable python graph-inspection API is 0.

      Added: R58

      :param version: If None, it will use the version number of the last stable API.


.. py:class:: AudioFrame

   This class represents an audio frame and all metadata attached to it.

   .. py:attribute:: sample_type

      If the format is integer or floating point based.

   .. py:attribute:: bits_per_sample

      How many bits are used to store one sample in one plane.

   .. py:attribute:: bytes_per_sample

      The actual storage is padded up to 2^n bytes for efficiency.

   .. py:attribute:: channel_layout

      A mask of used channels.

   .. py:attribute:: num_channels

      The number of channels the format has.

   .. py:attribute:: channels

      The *channel_layout* as a ChannelLayout, the same as *AudioNode.channels*.

   .. py:attribute:: readonly

      If *readonly* is True, the frame data and properties cannot be modified.

   .. py:attribute:: props

      This attribute holds all the frame's properties as a dict. Note that audio frame properties are fairly
      non-sensical as a concept for audio due to an arbitrary number of samples being lumped together and rarely used.
      Nodes and functions cannot be stored as frame properties; assigning one raises an error.

   .. py:method:: copy()

      Returns a writable copy of the frame.

   .. py:method:: close()

      Forcefully releases the frame. Once freed, you cannot call any function on the frame, nor use the associated
      FrameProps. Like a VideoFrame, the frame is a context manager that calls this method for you when the
      with-block ends.

   .. py:attribute:: closed

      Tells you if the frame has been closed. It will be False if the close()-method has not been called yet.

   .. py:method:: get_read_ptr(plane)

      Returns a pointer to the raw frame data. The data may not be modified.

   .. py:method:: get_write_ptr(plane)

      Returns a pointer to the raw frame data. It may be modified using ctypes
      or some other similar python package.

   .. py:method:: get_stride(plane)

      Returns the stride between lines in a *plane*.

.. py:class:: Plugin

   Plugin is a class that represents a loaded plugin and its namespace.

   .. py:attribute:: namespace

      The namespace of the plugin.

   .. py:attribute:: name

      The name string of the plugin.
      
   .. py:attribute:: version

      The version of the plugin returned as a PluginVersion tuple.
      
   .. py:attribute:: plugin_path

      The main library location of the plugin. Note that internal functions don't have a plugin path and instead return None.

   .. py:attribute:: identifier

   .. py:method:: functions()

      Containing all the functions in the plugin, You can access it by calling *core.<namespace>.functions()*.

.. py:class:: Function

   Function is a simple wrapper class for a function provided by a VapourSynth plugin.
   Its main purpose is to be called and nothing else.

   .. py:attribute:: name

      The function name. Identical to the string used to register the function.

   .. py:attribute:: plugin

      The *Plugin* object the function belongs to.

   .. py:attribute:: signature

      Raw function signature string. Identical to the string used to register the function.

   .. py:attribute:: return_signature

      Raw function signature string. Identical to the return type string used register the function.

.. py:class:: Environment

   This class represents an environment.

   Some editors allow multiple vsscripts to run in the same process, each of them comes with a different Core-instance and
   their own set of outputs. Each core-instance with their associated outputs represent their own environment.

   At any given time, only one environment can be active (in the same context). This class allows introspection about
   environments and allows to switch to them at will.

   .. code::

        env = get_current_environment()
        # sometime later
        with env.use():
          # Do stuff inside this env.

   .. py:classmethod:: is_single()

      Returns True if the script is *not* running inside a vsscript-Environment.
      If it is running inside a vsscript-Environment, it returns False.

   .. py:attribute:: env_id

      Return -1 if the script is not running inside a vsscript-Environment.
      Otherwise, it will return the current environment-id.

   .. py:attribute:: single

      See is_single()

   .. py:attribute:: alive

      Has the environment been destroyed by the underlying application?

   .. py:attribute:: active

      True if this is the environment active in the current context, False if
      another one is, and None if the environment no longer exists.

   .. py:method:: copy()

      Creates a copy of the environment-object.

      Added: R51

   .. py:method:: use()

      Returns a context-manager that enables the given environment in the block enclosed in the with-statement and restores the environment to the one
      defined before the with-block has been encountered.

      .. code::

         env = get_current_environment()
         with env.use():
             with env.use():
                 pass

      Added: R51

.. py:function:: get_current_environment()

   Returns an Environment-object representing the environment the script is currently running in. It will raise an error if we are currently not inside any
   script-environment while vsscript is being used.

   This function is intended for Python-based editors using vsscript.

   Added: R51

.. py:class:: EnvironmentPolicy

   This class is intended for subclassing by custom Script-Runners and Editors.
   Normal users don't need this class. Most methods implemented here have corresponding APIs in other parts of this module.

   An instance of this class controls which environment is activated in the current context.
   The exact meaning of "context" is defined by the concrete EnvironmentPolicy. A environment is represented by a :class:`EnvironmentData`-object.

   To use this class, first create a subclass and then use :func:`register_policy` to get VapourSynth to use your policy. This must happen before vapoursynth is first
   used. VapourSynth will automatically register an internal policy if it needs one. The subclass must be weak-referenciable!

   Once the method :meth:`on_policy_registered` has been called, the policy is responsible for creating and managing environments.

   Special considerations have been made to ensure the functions of class cannot be abused. You cannot retrieve the current running policy yourself.
   The additional API exposed by "on_policy_registered" is only valid if the policy has been registered.
   Once the policy is unregistered, all calls to the additional API will fail with a RuntimeError.

   Added: R51

   .. py:method:: on_policy_registered(special_api)

      This method is called when the policy has successfully been registered. It proivdes additional internal methods that are hidden as they are useless and or harmful
      unless you implement your own policy.

      :param special_api: This is a :class:`EnvironmentPolicyAPI`-object that exposes additional API

   .. py:method:: on_policy_cleared()

      This method is called once the python-process exits or when unregister_policy is called by the environment-policy. This allows the policy to free the resources
      used by the policy.

   .. py:method:: get_current_environment()

      This method is called by the module to detect which environment is currently running in the current context. If None is returned, it means that no environment is currently active.

      :returns: An :class:`EnvironmentData`-object representing the currently active environment in the current context.

   .. py:method:: set_environment(environment)

      This method is called by the module to change the currently active environment. If None is passed to this function the policy may switch to another environment of its choosing.

      Note: The function is responsible to check whether or not the environment is alive. If a dead environment is passed, it should act like None has been passed instead of the dead environment but must never error.

      :param environment: The :class:`EnvironmentData` to enable in the current context.
      :returns: The environment that was enabled previously.

   .. py:method:: is_alive(environment)

      Is the current environment still active and managed by the policy.

      The default implementation checks if `EnvironmentPolicyAPI.destroy_environment` has been called on the environment.


.. py:class:: EnvironmentPolicyAPI

   This class is intended to be used by custom Script-Runners and Editors. An instance of this class exposes an additional API.
   The methods are bound to a specific :class:`EnvironmentPolicy`-instance and will only work if the policy is currently registered.

   Added: R51

   .. py:method:: wrap_environment(environment_data)

      Creates a new :class:`Environment`-object bound to the passed :class:`EnvironmentData`.

      .. warning::

         This function does not check if the environment is alive as the caller is expected to know which environments are active.

   .. py:method:: create_environment(flags = 0)

      Returns a new :class:`EnvironmentData` that is used by the wrapper for context sensitive data used by VapourSynth.
      For example it holds the currently active core object as well as the currently registered outputs.

   .. py:method:: set_logger(env, logger)

      This function sets the logger for the given environment.

      This logger is a callback function that accepts two parameters: Level, which is an instance of vs.MessageType and a string containing the log message.
      What it may do is the same as for the handlers of *Core.add_log_handler*.

   .. py:method:: destroy_environment(env)

      Marks an environment as destroyed. Older environment-policy implementations that don't use this function still work.

      Either EnvironmentPolicy.is_alive must be overridden or this method be used to mark the environment as destroyed.

      Destruction first waits for the frame requests the environment still has outstanding, and refuses any started while it waits with an *Error*.
      Calls in progress on other threads that use its core, such as one creating a filter, are waited for as well.
      Ctrl+C or another signal doesn't end the wait, the exception it raises comes once the environment is destroyed.
      Called from inside a frame callback of the environment itself, such as a done callback of a *get_frame_async* future, it cannot wait there: the teardown is handed to a helper thread and happens once that callback has returned, and the call returns at once with the environment still alive at that moment.
      Afterwards every node, frame, core, plugin and function object that belonged to the environment is invalidated: methods that reach the core raise *Error*, attribute lookups on nodes raise *AttributeError*, comparisons fall back to identity, and representations show the object as invalidated.

      Added: R52

   .. py:method:: unregister_policy()

      Unregisters the policy it is bound to and allows another policy to be registered.

   .. py:method:: get_vapoursynth_api(version)

      Exposes getVapoursynthAPI to python. Returns a ctypes.c_void_p.

      Access to this function is provisional and might be removed if it is abused too much.

      Added: R62

   .. py:method:: get_core_ptr(environment_data)

      Returns a ctypes.c_void_p pointing to the `Core*`-object that powers the environment. The core is created if the environment doesn't have one yet.

      Access to this function is provisional and might be removed if it is abused too much.

      Added: R62

.. py:function:: register_policy(policy)

   This function is intended for use by custom Script-Runners and Editors. It installs your custom :class:`EnvironmentPolicy`. This function only works if no other policy has been
   installed.

   If no policy is installed, the first environment-sensitive call will automatically register an internal policy.

   Added: R50

   .. note::

      This must be done before VapourSynth is used in any way. Here is a non-exhaustive list that automatically register a policy:

      * Using "createScript" in "VSScript4.h"
      * Using :func:`get_outputs`
      * Using :func:`get_output`
      * Using :func:`clear_output`
      * Using :func:`clear_outputs`
      * Using :func:`get_current_environment`
      * Accessing any attribute of :attr:`core`


.. py:function:: _try_enable_introspection(version=None)

   Tries to enable introspection. Returns true if it succeeds.

   :param version: If not passed it will use the newest stable introspection-api.

   Added: R58

.. py:function:: has_policy()

   This function is intended for subclassing by custom Script-Runners and Editors. This function checks if a :class:`EnvironmentPolicy` has been installed.

   Added: R50

.. py:class:: EnvironmentData

   Internal class that stores the context sensitive data that VapourSynth needs. It is an opaque object whose attributes you cannot access directly.

   A normal user has no way of getting an instance of this object. You can only encounter EnvironmentData-objects if you work with EnvironmentPolicies.

   This object is weak-referenciable meaning you can get a callback if the environment-data object is actually being freed (i.e. no other object holds an instance
   to the environment data.)

   Added: R50

.. py:class:: Func

   Func is a simple wrapper class for VapourSynth VSFunc objects.
   Its main purpose is to be called and manage reference counting.

.. py:exception:: Error

   The standard exception class. This exception is thrown on most errors
   encountered in VapourSynth.

Constants
#########

Video
*****

Color Family
------------

The color family constants describe groups of formats and the basic way their
color information is stored. These are the declared constants in the module::

   UNDEFINED
   RGB
   YUV
   GRAY

Format
------

Format constants exactly describe a format. All common and even more uncommon
formats have handy constants predefined so in practice no one should really
need to register one of their own. These values are mostly used by the resizers
to specify which format to convert to. The naming system is quite simple. First
the color family, then the subsampling (only YUV has it) and after that how many
bits per sample in one plane. The exception to this rule is RGB, which has the
bits for all 3 planes added together. The long list of values::

   NONE
   GRAY8
   GRAY9
   GRAY10
   GRAY12
   GRAY14
   GRAY16
   GRAY32
   GRAYH
   GRAYS
   YUV420P8
   YUV422P8
   YUV444P8
   YUV410P8
   YUV411P8
   YUV440P8
   YUV420P9
   YUV422P9
   YUV444P9
   YUV420P10
   YUV422P10
   YUV444P10
   YUV420P12
   YUV422P12
   YUV444P12
   YUV420P14
   YUV422P14
   YUV444P14
   YUV420P16
   YUV422P16
   YUV444P16
   YUV410P16
   YUV411P16
   YUV440P16
   YUV420PH
   YUV420PS
   YUV422PH
   YUV422PS
   YUV444PH
   YUV444PS
   YUV410PH
   YUV410PS
   YUV411PH
   YUV411PS
   YUV440PH
   YUV440PS
   RGB24
   RGB27
   RGB30
   RGB36
   RGB42
   RGB48
   RGBH
   RGBS

Chroma Location
---------------

::

   CHROMA_LEFT
   CHROMA_CENTER
   CHROMA_TOP_LEFT
   CHROMA_TOP
   CHROMA_BOTTOM_LEFT
   CHROMA_BOTTOM

Field Based
-----------

::

   FIELD_PROGRESSIVE
   FIELD_TOP
   FIELD_BOTTOM

Range
-----------

::

   RANGE_FULL
   RANGE_LIMITED

Matrix Coefficients
-------------------

::

   MATRIX_RGB
   MATRIX_BT709
   MATRIX_UNSPECIFIED
   MATRIX_FCC
   MATRIX_BT470_BG
   MATRIX_ST170_M
   MATRIX_ST240_M
   MATRIX_YCGCO
   MATRIX_BT2020_NCL
   MATRIX_BT2020_CL
   MATRIX_CHROMATICITY_DERIVED_NCL
   MATRIX_CHROMATICITY_DERIVED_CL
   MATRIX_ICTCP

TransferCharacteristics
-----------------------

::

   TRANSFER_BT709
   TRANSFER_UNSPECIFIED
   TRANSFER_BT470_M
   TRANSFER_BT470_BG
   TRANSFER_BT601
   TRANSFER_ST240_M
   TRANSFER_LINEAR
   TRANSFER_LOG_100
   TRANSFER_LOG_316
   TRANSFER_IEC_61966_2_4
   TRANSFER_IEC_61966_2_1
   TRANSFER_BT2020_10
   TRANSFER_BT2020_12
   TRANSFER_ST2084
   TRANSFER_ST428
   TRANSFER_ARIB_B67

Color Primaries
---------------

::

   PRIMARIES_BT709
   PRIMARIES_UNSPECIFIED
   PRIMARIES_BT470_M
   PRIMARIES_BT470_BG
   PRIMARIES_ST170_M
   PRIMARIES_ST240_M
   PRIMARIES_FILM
   PRIMARIES_BT2020
   PRIMARIES_ST428
   PRIMARIES_ST431_2
   PRIMARIES_ST432_1
   PRIMARIES_EBU3213_E

Audio
*****

Channels
--------

::

   FRONT_LEFT
   FRONT_RIGHT
   FRONT_CENTER
   LOW_FREQUENCY
   BACK_LEFT
   BACK_RIGHT
   FRONT_LEFT_OF_CENTER
   FRONT_RIGHT_OF_CENTER
   BACK_CENTER
   SIDE_LEFT
   SIDE_RIGHT
   TOP_CENTER
   TOP_FRONT_LEFT
   TOP_FRONT_CENTER
   TOP_FRONT_RIGHT
   TOP_BACK_LEFT
   TOP_BACK_CENTER
   TOP_BACK_RIGHT
   STEREO_LEFT
   STEREO_RIGHT
   WIDE_LEFT
   WIDE_RIGHT
   SURROUND_DIRECT_LEFT
   SURROUND_DIRECT_RIGHT
   LOW_FREQUENCY2

Sample Type
***********

::

   INTEGER
   FLOAT
