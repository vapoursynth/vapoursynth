#  Copyright (c) 2012-2025 Fredrik Mellbin
#
#  This file is part of VapourSynth.
#
#  VapourSynth is free software; you can redistribute it and/or
#  modify it under the terms of the GNU Lesser General Public
#  License as published by the Free Software Foundation; either
#  version 2.1 of the License, or (at your option) any later version.
#
#  VapourSynth is distributed in the hope that it will be useful,
#  but WITHOUT ANY WARRANTY; without even the implied warranty of
#  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
#  Lesser General Public License for more details.
#
#  You should have received a copy of the GNU Lesser General Public
#  License along with VapourSynth; if not, write to the Free Software
#  Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA 02110-1301 USA
""" This is the VapourSynth module implementing the Python bindings. """

cimport vapoursynth
include 'vsconstants.pxd'
from vsvulkan cimport VSVULKANAPI, VSVulkanCoreInfo, VSVulkanDeviceListEntry, VSVulkanCoreHandles, VkPhysicalDeviceProperties2
from vsvulkan cimport VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2
from vshelper cimport bitblt
from vsscript_internal cimport VSScript
from wave cimport WaveHeader, Wave64Header, CreateWave64Header, CreateWaveHeader, PackChannels16to16le, PackChannels32to24le, PackChannels32to32le
cimport cython
from libc.stdio cimport fprintf, stderr
from libc.stdlib cimport malloc, free, realloc
from libcpp.atomic cimport atomic
from libc.stdint cimport intptr_t, int16_t, uint16_t, int32_t, uint32_t, uint8_t, uint64_t, int64_t
from cpython.buffer cimport PyBUF_READ, PyBUF_SIMPLE, PyBuffer_FillInfo, PyBuffer_Release
from cpython.exc cimport PyErr_CheckSignals
from cpython.memoryview cimport PyMemoryView_FromMemory, PyMemoryView_FromObject
from cpython.number cimport PyIndex_Check
from cpython.number cimport PyNumber_Index
from cpython.ref cimport Py_INCREF, Py_DECREF
import os
import io
import enum
import ctypes
import traceback
import gc
import sys
import inspect
import weakref
import atexit
import contextlib
import logging
import functools
import typing
import warnings
import keyword
import time
from threading import local as ThreadLocal, Condition, Lock, Thread, get_ident
from types import MappingProxyType
from collections.abc import ItemsView, Iterable, KeysView, MutableMapping, ValuesView
from concurrent.futures import Future, CancelledError as FutureCancelledError
from fractions import Fraction


class MediaType(IntEnum):
    VIDEO = mtVideo
    AUDIO = mtAudio

class ColorFamily(IntEnum):
    UNDEFINED = cfUndefined
    GRAY = cfGray
    RGB = cfRGB
    YUV = cfYUV

class SampleType(IntEnum):
    INTEGER = stInteger
    FLOAT = stFloat

class PresetVideoFormat(IntEnum):
    NONE = pfNone

    GRAY8 = pfGray8
    GRAY9 = pfGray9
    GRAY10 = pfGray10
    GRAY12 = pfGray12
    GRAY14 = pfGray14
    GRAY16 = pfGray16
    GRAY32 = pfGray32

    GRAYH = pfGrayH
    GRAYS = pfGrayS

    YUV410P8 = pfYUV410P8
    YUV411P8 = pfYUV411P8
    YUV440P8 = pfYUV440P8

    YUV420P8 = pfYUV420P8
    YUV422P8 = pfYUV422P8
    YUV444P8 = pfYUV444P8

    YUV420P9 = pfYUV420P9
    YUV422P9 = pfYUV422P9
    YUV444P9 = pfYUV444P9

    YUV420P10 = pfYUV420P10
    YUV422P10 = pfYUV422P10
    YUV444P10 = pfYUV444P10

    YUV420P12 = pfYUV420P12
    YUV422P12 = pfYUV422P12
    YUV444P12 = pfYUV444P12

    YUV420P14 = pfYUV420P14
    YUV422P14 = pfYUV422P14
    YUV444P14 = pfYUV444P14

    YUV410P16 = pfYUV410P16
    YUV411P16 = pfYUV411P16
    YUV440P16 = pfYUV440P16

    YUV420P16 = pfYUV420P16
    YUV422P16 = pfYUV422P16
    YUV444P16 = pfYUV444P16

    YUV410PH = pfYUV410PH
    YUV410PS = pfYUV410PS

    YUV411PH = pfYUV411PH
    YUV411PS = pfYUV411PS

    YUV440PH = pfYUV440PH
    YUV440PS = pfYUV440PS

    YUV420PH = pfYUV420PH
    YUV420PS = pfYUV420PS

    YUV422PH = pfYUV422PH
    YUV422PS = pfYUV422PS

    YUV444PH = pfYUV444PH
    YUV444PS = pfYUV444PS

    RGB24 = pfRGB24
    RGB27 = pfRGB27
    RGB30 = pfRGB30
    RGB36 = pfRGB36
    RGB42 = pfRGB42
    RGB48 = pfRGB48

    RGBH = pfRGBH
    RGBS = pfRGBS

class FilterMode(IntEnum):
    PARALLEL = fmParallel
    PARALLEL_REQUESTS = fmParallelRequests
    UNORDERED = fmUnordered
    FRAME_STATE = fmFrameState

class AudioChannels(IntEnum):
    FRONT_LEFT = acFrontLeft
    FRONT_RIGHT = acFrontRight
    FRONT_CENTER = acFrontCenter
    LOW_FREQUENCY = acLowFrequency
    BACK_LEFT = acBackLeft
    BACK_RIGHT = acBackRight
    FRONT_LEFT_OF_CENTER = acFrontLeftOFCenter
    FRONT_RIGHT_OF_CENTER = acFrontRightOFCenter
    BACK_CENTER = acBackCenter
    SIDE_LEFT = acSideLeft
    SIDE_RIGHT = acSideRight
    TOP_CENTER = acTopCenter
    TOP_FRONT_LEFT = acTopFrontLeft
    TOP_FRONT_CENTER = acTopFrontCenter
    TOP_FRONT_RIGHT = acTopFrontRight
    TOP_BACK_LEFT = acTopBackLeft
    TOP_BACK_CENTER = acTopBackCenter
    TOP_BACK_RIGHT = acTopBackRight
    STEREO_LEFT = acStereoLeft
    STEREO_RIGHT = acStereoRight
    WIDE_LEFT = acWideLeft
    WIDE_RIGHT = acWideRight
    SURROUND_DIRECT_LEFT = acSurroundDirectLeft
    SURROUND_DIRECT_RIGHT = acSurroundDirectRight
    LOW_FREQUENCY2 = acLowFrequency2

class MessageType(IntFlag):
    MESSAGE_TYPE_DEBUG = mtDebug
    MESSAGE_TYPE_INFORMATION = mtInformation
    MESSAGE_TYPE_WARNING = mtWarning
    MESSAGE_TYPE_CRITICAL = mtCritical
    MESSAGE_TYPE_FATAL = mtFatal

class CoreCreationFlags(IntFlag):
    ENABLE_GRAPH_INSPECTION = ccfEnableGraphInspection
    DISABLE_AUTO_LOADING = ccfDisableAutoLoading
    DISABLE_LIBRARY_UNLOADING = ccfDisableLibraryUnloading
    ENABLE_FRAME_REF_DEBUG = ccfEnableFrameRefDebug

# Alias for deprecated type name, remove this in 2030 or so
ColorRange = Range

# In this file
globals().update(MediaType.__members__)
globals().update(ColorFamily.__members__)
globals().update(SampleType.__members__)
globals().update(PresetVideoFormat.__members__)
globals().update(FilterMode.__members__)
globals().update(AudioChannels.__members__)
globals().update(MessageType.__members__)
globals().update(CoreCreationFlags.__members__)

# From vsconstants.pxd
globals().update(Range.__members__)
globals().update(ChromaLocation.__members__)
globals().update(FieldBased.__members__)
globals().update(MatrixCoefficients.__members__)
globals().update(TransferCharacteristics.__members__)
globals().update(ColorPrimaries.__members__)

class VapourSynthVersion(typing.NamedTuple):
    release_major: int
    release_minor: int

    def __str__(self):
        if self.release_minor:
            return f'R{self.release_major}.{self.release_minor}'
        return f'R{self.release_major}'

class VapourSynthAPIVersion(typing.NamedTuple):
    api_major: int
    api_minor: int

    def __str__(self):
        return f'R{self.api_major}.{self.api_minor}'


__version__ = VapourSynthVersion(VS_CURRENT_RELEASE, 0)
__api_version__ = VapourSynthAPIVersion(VAPOURSYNTH_API_MAJOR, VAPOURSYNTH_API_MINOR)


cdef object _SYNCHRONIZED_SENTINEL
try:
    _SYNCHRONIZED_SENTINEL = sentinel("_SYNCHRONIZED_SENTINEL")
except NameError:
    _SYNCHRONIZED_SENTINEL = object()


# What several threads use is read and changed in critical sections, here and in the classes below.
# Without a GIL those lock the object, and letting go of anything can run destructors that come back to
# it: a critical section makes way for its own thread then, where a plain lock would hang. With a GIL
# they do nothing, so there must be no Python code in them, which would let other threads in and with it
# also garbage collection.
#
# What is taken out of this dict is let go of afterwards for the same reason.
@cython.final
@cython.internal
cdef class SynchronizedDict:
    cdef dict data

    def __cinit__(self):
        self.data = {}

    def __getitem__(self, object key):
        with cython.critical_section(self):
            return self.data[key]

    def __setitem__(self, object key, object value):
        with cython.critical_section(self):
            replaced = self.data.get(key)
            self.data[key] = value

    def __delitem__(self, object key):
        with cython.critical_section(self):
            removed = self.data.pop(key)

    def __contains__(self, object key):
        with cython.critical_section(self):
            return key in self.data

    def __len__(self):
        with cython.critical_section(self):
            return len(self.data)

    def __iter__(self):
        with cython.critical_section(self):
            return iter(list(self.data))

    def __repr__(self):
        return repr(self.copy())

    def get(self, object key, object default=None):
        with cython.critical_section(self):
            return self.data.get(key, default)

    def pop(self, object key, object default=_SYNCHRONIZED_SENTINEL):
        with cython.critical_section(self):
            if default is _SYNCHRONIZED_SENTINEL:
                return self.data.pop(key)
            return self.data.pop(key, default)

    def clear(self):
        with cython.critical_section(self):
            removed = dict(self.data)
            self.data.clear()

    def keys(self):
        with cython.critical_section(self):
            return list(self.data.keys())

    def values(self):
        with cython.critical_section(self):
            return list(self.data.values())

    def items(self):
        with cython.critical_section(self):
            return list(self.data.items())

    def copy(self):
        with cython.critical_section(self):
            return dict(self.data)


@cython.final
@cython.internal
cdef class _Gate:
    """Counts the uses of something that is freed later on. Once it is closed no more can begin,
    and those that were in progress have been waited for."""
    cdef int inside
    cdef bint closed
    # a locked lock while it is being closed, which the last one to leave unlocks
    cdef object last

    @cython.critical_section
    cdef bint enter(self) noexcept:
        # False when it is closed
        if not self.closed:
            self.inside += 1
        return not self.closed

    cdef leave(self):
        with cython.critical_section(self):
            self.inside -= 1
            last = self.last if self.inside == 0 else None
        if last is not None:
            last.release()

    cdef close(self, pending):
        """Returns the exception to raise once everything is freed, pending if there was one. What
        Ctrl+C or another signal raises must not end the wait, as what is freed next is in use."""
        cdef bint busy
        last = Lock()
        last.acquire()
        with cython.critical_section(self):
            self.closed = True
            self.last = last
            busy = self.inside > 0
        while True:
            try:
                if busy:
                    last.acquire()
                    busy = False
                # not every wait can be interrupted, then the signal is still to be handled
                PyErr_CheckSignals()
                return pending
            except BaseException as e:
                if pending is None:
                    pending = e


@cython.final
cdef class EnvironmentData(object):
    cdef bint alive
    cdef bint destroying
    # The core, outputs, exceptions and locals are None once the environment is destroyed.
    cdef Core core
    cdef list on_destroy
    cdef SynchronizedDict outputs
    cdef SynchronizedDict active_exceptions
    cdef int next_exc_id

    cdef int coreCreationFlags
    cdef VSLogHandle* log

    cdef object env_locals
    # the frame requests in progress
    cdef _Gate requests
    # thread ident -> frame callbacks of this environment running on that thread, so
    # destroy_environment can tell when it is called from one of the callbacks it would
    # otherwise wait for; destroy_deferred records that such a call handed the teardown off
    cdef dict callback_depth
    cdef bint destroy_deferred

    cdef object __weakref__

    def __init__(self):
        raise RuntimeError("Cannot directly instantiate this class.")

    def __dealloc__(self):
        if self.alive:
            warnings.warn(
                "An environment is getting collected "
                "without calling EnvironmentPolicyAPI.destroy_environment(). "
                "This skips some lifecycle callbacks (e.g. register_on_destroy). "
                "This might cause libraries to misbehave.",
                RuntimeWarning
            )
        _unset_logger(self)

    cdef int store_exception(self, object e):
        cdef SynchronizedDict exc
        with cython.critical_section(self):
            exc = self.active_exceptions

        if exc is None:
            return 0

        cdef int exc_id
        with cython.critical_section(exc):
            self.next_exc_id += 1
            exc_id = self.next_exc_id
            exc.data[exc_id] = e

            if len(exc.data) > 1000:
                oldest = exc.data.pop(next(iter(exc.data)), None)
        return exc_id

    cdef object retrieve_exception(self, str msg_str):
        cdef SynchronizedDict exc
        with cython.critical_section(self):
            exc = self.active_exceptions

        if exc is not None and msg_str.startswith("[VS_PY_EXC_ID:"):
            try:
                parts = msg_str.split("]\n", 1)
                exc_id = int(parts[0][len("[VS_PY_EXC_ID:"):])
                return exc.pop(exc_id, None)
            except (ValueError, KeyError, IndexError):
                pass
        return None


class EnvironmentPolicy(object):

    def on_policy_registered(self, special_api):
        pass

    def on_policy_cleared(self):
        pass

    def get_current_environment(self):
        raise NotImplementedError

    def set_environment(self, environment):
        raise NotImplementedError

    def is_alive(self, environment):
        if not isinstance(environment, EnvironmentData):
            return False
        return (<EnvironmentData>environment).alive


@cython.final
cdef class StandaloneEnvironmentPolicy:
    cdef EnvironmentData _environment
    cdef object _api
    cdef object _logger
    cdef int _flags

    cdef object __weakref__

    def __init__(self):
        raise RuntimeError("Cannot directly instantiate this class.")

    def _on_log_message(self, level, msg):
        levelmap = {
            MessageType.MESSAGE_TYPE_DEBUG: logging.DEBUG,
            MessageType.MESSAGE_TYPE_INFORMATION: logging.INFO,
            MessageType.MESSAGE_TYPE_WARNING: logging.WARN,
            MessageType.MESSAGE_TYPE_CRITICAL: logging.ERROR,
            MessageType.MESSAGE_TYPE_FATAL: logging.FATAL
        }
        self._logger.log(levelmap[level], msg)

    def on_policy_registered(self, api):
        self._api = api
        self._logger = logging.getLogger("vapoursynth")
        self._environment = api.create_environment(self._flags)
        api.set_logger(self._environment, self._on_log_message)

    def on_policy_cleared(self):
        self._api.destroy_environment(self._environment)
        self._environment = None
        self._api = None

    def get_current_environment(self):
        return self._environment

    def set_environment(self, environment):
        return self._environment

    def is_alive(self, environment):
        return environment is self._environment


# Internal holder of the current policy.
cdef object _policy = None
cdef bint _policy_ready = False
cdef object _policy_cond = Condition(Lock())
# _policy and _policy_ready are read and written in critical sections of this object, so that a
# reference is only ever acquired while the slot still holds one.
cdef object _policy_slot = object()
cdef object _registering_thread = None

# Set by the last exit hook; the log callbacks then stay out of Python. Callbacks already inside
# are counted so the hook can wait them out while the gil can still be taken.
cdef atomic[int] _finalizing
cdef atomic[int] _python_callbacks


cdef bint _enter_python_callback() noexcept nogil:
    # counted before the flag is read; the hook sets the flag before reading the count
    _python_callbacks.fetch_add(1)
    if _finalizing.load():
        _python_callbacks.fetch_sub(1)
        return False
    return True


cdef void _leave_python_callback() noexcept nogil:
    _python_callbacks.fetch_sub(1)


cdef object _policy_snapshot():
    # The one safe way to read the slot without holding _policy_cond.
    with cython.critical_section(_policy_slot):
        policy = _policy
    return policy

cdef const VSAPI *_vsapi = getVapourSynthAPI(VAPOURSYNTH_API_VERSION)


cdef void _set_logger(EnvironmentData env, VSLogHandler handler, VSLogHandlerFree free, void *userData):
    cdef Core core = vsscript_get_core_internal(env)
    with _CoreCall(core):
        _unset_logger(env)
        env.log = core.funcs.addLogHandler(handler, free, userData, core.core)

cdef void _unset_logger(EnvironmentData env):
    if env.log == NULL or env.core is None:
        env.log = NULL # if the core has been freed then so has the log as well
        return

    cdef const VSAPI *funcs = env.core.funcs
    cdef VSCore *core = env.core.core
    cdef VSLogHandle *log = env.log
    # released gil: waits for a running call of the handler, which needs it
    with nogil:
        funcs.removeLogHandler(log, core)
    env.log = NULL


cdef void _log_while_finalizing(int msgType, const char *msg) noexcept nogil:
    # Python is out of reach during finalization (a thread asking for the gil is parked or ended,
    # and whoever waits for its delivery hangs); warnings and worse go to stderr instead
    if msgType == mtWarning:
        fprintf(stderr, "Warning: %s\n", msg)
    elif msgType == mtCritical:
        fprintf(stderr, "Critical: %s\n", msg)

# The bodies of callbacks are functions like this one, which have the GIL and are noexcept. That
# reports an exception right away. One that leaves a `with gil` block is lost when a thread of the core
# gives up its Python state there, and reporting it afterwards crashes Python 3.15.
cdef void _call_log_handler(object handler, int msgType, const char *msg) noexcept:
    # backslashreplace, like every error text taken from the core: a plugin message in the local
    # 8 bit code page must still arrive rather than raise here
    handler(msgType, msg.decode("utf-8", "backslashreplace"))


cdef void __stdcall _logCb(int msgType, const char *msg, void *userData) noexcept nogil:
    if not _enter_python_callback():
        _log_while_finalizing(msgType, msg)
        return
    with gil:
        _call_log_handler(<object>userData, msgType, msg)
        _leave_python_callback()

cdef void __stdcall _logFree(void* userData) noexcept nogil:
    if not _enter_python_callback():
        return
    with gil:
        try:
            Py_DECREF(<object>userData)
        finally:
            _leave_python_callback()


@cython.final
cdef class EnvironmentPolicyAPI:
    # This must be a weak-ref to prevent a cyclic dependency that happens if the API
    # is stored within an EnvironmentPolicy-instance.
    cdef object _target_policy

    # weak references to those that haven't been destroyed, by id
    cdef dict _known_environments

    def __init__(self):
        raise RuntimeError("Cannot directly instantiate this class.")

    cdef ensure_policy_matches(self):
        if _policy_snapshot() is not self._target_policy():
            raise ValueError("The currently activated policy does not match the bound policy. Was the environment unregistered?")

    def wrap_environment(self, environment_data):
        self.ensure_policy_matches()
        if not isinstance(environment_data, EnvironmentData):
            raise ValueError("environment_data must be an EnvironmentData instance.")
        return use_environment(<EnvironmentData>environment_data)

    def create_environment(self, int flags = 0):
        self.ensure_policy_matches()

        cdef EnvironmentData env = EnvironmentData.__new__(EnvironmentData)
        env.core = None
        env.log = NULL
        env.outputs = SynchronizedDict()
        env.active_exceptions = SynchronizedDict()
        env.next_exc_id = 0
        env.coreCreationFlags = flags
        env.on_destroy = []
        env.env_locals = weakref.WeakKeyDictionary()
        env.requests = _Gate()
        env.callback_depth = {}
        env.destroy_deferred = False
        env.destroying = False
        env.alive = True

        ref = weakref.ref(env)
        with cython.critical_section(self):
            self._known_environments[id(env)] = ref

        return env

    cdef list known_environments(self):
        cdef list known
        with cython.critical_section(self):
            known = list(self._known_environments.values())
        return [env for env in [ref() for ref in known] if env is not None]

    def set_logger(self, env, logger):
        # the core takes over this reference and returns it through _logFree, so it
        # only stands once the handler is actually installed
        Py_INCREF(logger)
        try:
            _set_logger(env, _logCb, _logFree, <void *>logger)
        except BaseException:
            Py_DECREF(logger)
            raise

    def get_vapoursynth_api(self, int version):
        self.ensure_policy_matches()
        return ctypes.c_void_p(<uintptr_t>getVapourSynthAPI(version))

    def get_core_ptr(self, EnvironmentData environment_data):
        self.ensure_policy_matches()
        # the core is created on first use, which may well be this call
        cdef Core core = vsscript_get_core_internal(environment_data)
        return ctypes.c_void_p(<uintptr_t>core.core)

    def destroy_environment(self, EnvironmentData env):
        self.ensure_policy_matches()

        cdef bint claimed = False
        cdef bint defer = False
        callbacks = None
        with cython.critical_section(env):
            if env.alive and not env.destroying:
                if env.callback_depth.get(get_ident(), 0) == 0:
                    claimed = env.destroying = True
                    callbacks = env.on_destroy
                    env.on_destroy = None
                elif not env.destroy_deferred:
                    defer = env.destroy_deferred = True

        if defer:
            # Inside one of this environment's own frame callbacks, typically a done callback of a
            # get_frame_async future. Waiting here for the outstanding requests would wait for the
            # callback we are in, and the core cannot be freed from one of its own worker threads
            # either, so a helper thread does the teardown once this callback has returned. The
            # environment is still alive when this returns.
            Thread(target=self.destroy_environment, args=(env,), name="VapourSynth environment teardown").start()
        if not claimed:
            return

        # Everything past this point has to run: env.destroying is already set, so a later call
        # returns immediately and no one else will finish the job. A callback raising SystemExit
        # or KeyboardInterrupt used to escape here and strand the environment with its nodes,
        # frames and core alive forever. Such an exception is carried past the teardown and
        # raised at the end instead, so the caller still sees it.
        pending = env.requests.close(None)
        try:
            with use_environment(env).use():
                for callback in callbacks:
                    try:
                        callback()
                    except Exception as e:
                        formatted = ''.join(traceback.format_exception(type(e), e, e.__traceback__))
                        if env.core is not None:
                            env.core.log_message(MessageType.MESSAGE_TYPE_CRITICAL, formatted)
                        else:
                            sys.stderr.write(formatted)
                    except BaseException as e:
                        if pending is None:
                            pending = e
        except BaseException as e:
            if pending is None:
                pending = e

        # after the callbacks, which may still use the core
        if env.core is not None:
            pending = env.core.close(pending)
        self._finish_destroy(env)

        if pending is not None:
            raise pending

    cdef _finish_destroy(self, EnvironmentData env):
        cdef Core c = env.core
        cdef VSCore *doomed_core
        cdef RawNode node
        cdef VSNode *doomed_node
        cdef const VSAPI *doomed_node_funcs

        # Invalidate everything that was made with the core
        for made in (c.take_made() if c is not None else ()):
            if isinstance(made, RawFrame):
                (<RawFrame>made).close()
                continue
            # Detached first, then freed without the GIL, for the reasons on RawNode.__dealloc__
            # below. It keeps its core, which refuses calls that found the node valid before this.
            node = <RawNode>made
            with cython.critical_section(node):
                doomed_node = node.node
                node.node = NULL
            if doomed_node:
                doomed_node_funcs = node.funcs
                with nogil:
                    doomed_node_funcs.freeNode(doomed_node)

        _unset_logger(env)

        # Invalidate the core wrapper itself, detached before it is freed like the nodes and
        # frames: other threads run while the GIL is released, and must not find a core that is
        # being freed.
        if c is not None:
            with cython.critical_section(c):
                doomed_core = c.core
                c.core = NULL
            if doomed_core:
                with nogil:
                    c.funcs.freeCore(doomed_core)

        # What these hold runs user code when it goes, which may use the module. So that comes last,
        # with everything marked as gone.
        contents = [held for held in (env.outputs, env.env_locals, env.active_exceptions) if held is not None]
        with cython.critical_section(env):
            env.alive = False
            env.core = None
            env.outputs = None
            env.env_locals = None
            env.active_exceptions = None
            env.log = NULL
        with cython.critical_section(self):
            self._known_environments.pop(id(env), None)

        for held in contents:
            held.clear()

    def unregister_policy(self):
        self.ensure_policy_matches()
        for environment in self.known_environments():
            self.destroy_environment(environment)
        clear_policy(delay=False)

    def __repr__(self):
        target = self._target_policy()
        if target is None:
            return f"<EnvironmentPolicyAPI bound to <garbage collected> (unregistered)>"
        elif _policy_snapshot() is not target:
            return f"<EnvironmentPolicyAPI bound to {target!r} (unregistered)>"
        else:
            return f"<EnvironmentPolicyAPI bound to {target!r}>"


cdef bint _register_policy(object policy, bint raise_if_registered=True):
    global _policy, _policy_ready, _registering_thread

    with _policy_cond:
        _policy_cond.wait_for(lambda: _policy is None or _policy_ready or _registering_thread == get_ident())

        if _policy is not None:
            if raise_if_registered:
                raise RuntimeError("There is already a policy registered.")
            return False

        with cython.critical_section(_policy_slot):
            _policy = policy
            _policy_ready = False
        _registering_thread = get_ident()

    cdef EnvironmentPolicyAPI api

    try:
        api = EnvironmentPolicyAPI.__new__(EnvironmentPolicyAPI)
        api._target_policy = weakref.ref(policy)
        api._known_environments = {}
        policy.on_policy_registered(api)
        with _policy_cond:
            # The callback may have unregistered this policy again, or a new one may
            # already have taken its place, so only publish state that still belongs
            # to this registration.
            if _policy is policy:
                with cython.critical_section(_policy_slot):
                    _policy_ready = True
            if _registering_thread == get_ident():
                _registering_thread = None
            _policy_cond.notify_all()
        return True
    except BaseException:
        # environments the policy created before failing would be orphaned once the
        # slot is cleared, since every api call then fails ensure_policy_matches
        if api is not None and api._known_environments is not None:
            for environment in api.known_environments():
                with contextlib.suppress(Exception):
                    api.destroy_environment(environment)
        with _policy_cond:
            if _policy is policy:
                with cython.critical_section(_policy_slot):
                    _policy = None
                    _policy_ready = False
            if _registering_thread == get_ident():
                _registering_thread = None
            _policy_cond.notify_all()
        raise


def register_policy(object policy):
    _register_policy(policy, raise_if_registered=True)


def _try_enable_introspection(version=None):
    if version != 0:
        return False

    cdef StandaloneEnvironmentPolicy standalone_policy = StandaloneEnvironmentPolicy.__new__(StandaloneEnvironmentPolicy)
    standalone_policy._flags = ccfEnableGraphInspection
    return _register_policy(standalone_policy, raise_if_registered=False)


## DO NOT EXPOSE THIS FUNCTION TO PYTHON-LAND!
cdef get_policy():
    cdef StandaloneEnvironmentPolicy standalone_policy

    while True:
        # Both fields together: a concurrent clear_policy() can only send us to the locked
        # path below, never hand back None or a freed policy.
        with cython.critical_section(_policy_slot):
            policy = _policy
            ready = _policy_ready
        if ready and policy is not None:
            return policy

        with _policy_cond:
            _policy_cond.wait_for(lambda: _policy_ready or _policy is None or _registering_thread == get_ident())

            if _policy_ready or _registering_thread == get_ident():
                return _policy

        standalone_policy = StandaloneEnvironmentPolicy.__new__(StandaloneEnvironmentPolicy)
        standalone_policy._flags = 0

        _register_policy(standalone_policy, raise_if_registered=False)


def has_policy():
    return _policy_snapshot() is not None and _policy_ready


cdef object clear_policy(delay=False):
    global _policy, _policy_ready

    cdef object old_policy

    with _policy_cond:
        old_policy = _policy
        if not delay:
            with cython.critical_section(_policy_slot):
                _policy = None
                _policy_ready = False
            _policy_cond.notify_all()

    if old_policy is not None:
        old_policy.on_policy_cleared()

    if delay:
        with _policy_cond:
            # only retract the policy that was just cleared, another one may have been
            # registered while on_policy_cleared ran
            if _policy is old_policy:
                with cython.critical_section(_policy_slot):
                    _policy = None
                    _policy_ready = False
            _policy_cond.notify_all()

    return old_policy

cdef EnvironmentData _env_current():
    return get_policy().get_current_environment()


def _mark_finalizing():
    _finalizing.store(1)
    # lets callbacks already inside Python finish while the gil can still be taken; bounded, since
    # at exit a handler may wait on something that never comes
    deadline = time.monotonic() + 2.0
    while _python_callbacks.load() > 0 and time.monotonic() < deadline:
        time.sleep(0.001)

# registered first so it runs last: the policy teardown below still logs through Python
atexit.register(_mark_finalizing)
# Make sure the policy is cleared at exit.
atexit.register(lambda: clear_policy(delay=True))


def register_on_destroy(callback):
    cdef EnvironmentData env = get_policy().get_current_environment()
    if env is None:
        raise RuntimeError("No environment is currently activated.")

    with cython.critical_section(env):
        callbacks = env.on_destroy
        if callbacks is not None:
            callbacks.append(callback)
    if callbacks is None:
        raise ValueError("The environment is already being destroyed.")


def unregister_on_destroy(callback):
    cdef EnvironmentData env = get_policy().get_current_environment()
    if env is None:
        raise RuntimeError("No environment is currently activated.")

    with cython.critical_section(env):
        callbacks = env.on_destroy
        if callbacks is not None:
            callbacks.remove(callback)
    if callbacks is None:
        raise ValueError("The environment is already being destroyed.")


@cython.final
cdef class _FastManager(object):
    cdef EnvironmentData target
    cdef EnvironmentData previous
    # resolved once on entry and reused on exit: every lookup takes the global policy
    # mutex and this runs for every delivered frame, so one per use() instead of three
    cdef object policy

    def __init__(self):
        raise RuntimeError("Cannot directly instantiate this class.")

    def __enter__(self):
        policy = get_policy()
        self.policy = policy
        self.previous = policy.get_current_environment()
        if self.target is not None:
            policy.set_environment(self.target)
            self.target = None

    def __exit__(self, *_):
        policy = self.policy if self.policy is not None else get_policy()
        self.policy = None
        if policy.is_alive(self.previous):
            policy.set_environment(self.previous)
        else:
            policy.set_environment(None)
        self.previous = None


cdef class Environment(object):
    cdef readonly object env

    def __init__(self):
        raise Error('Class cannot be instantiated directly')

    @property
    def alive(self):
        env = self.get_env()
        if env is None:
            return False
        return get_policy().is_alive(env)

    @property
    def single(self):
        return self.is_single()

    @classmethod
    def is_single(self):
        return not has_policy() or isinstance(_policy_snapshot(), StandaloneEnvironmentPolicy)

    @property
    def env_id(self):
        if self.single:
            return -1
        return id(self.env)

    cdef EnvironmentData get_env(self):
        return self.env()

    @property
    def active(self):
        env = self.get_env()
        if env is None:
            return None
        return get_policy().get_current_environment() is env

    def copy(self):
        cdef Environment env = Environment.__new__(Environment)
        env.env = self.env
        return env

    def use(self):
        env = self.get_env()
        if env is None:
            raise RuntimeError("The environment is dead.")

        cdef _FastManager ctx = _FastManager.__new__(_FastManager)
        ctx.target = env
        ctx.previous = None
        return ctx

    def __eq__(self, other):
        if not isinstance(other, Environment):
            return NotImplemented
        return other.env_id == self.env_id

    def __repr__(self):
        if self.single:
            return "<Environment (default)>"

        return f"<Environment {id(self.env)} ({('active' if self.active else 'alive') if self.alive else 'dead'})>"


cdef class Local:
    cdef object __weakref__

    cdef dict _values(self):
        cdef EnvironmentData env = get_policy().get_current_environment()
        if env is None:
            raise RuntimeError("No environment is currently activated.")
        with cython.critical_section(env):
            env_locals = env.env_locals
        if env_locals is None:
            raise AttributeError("The current environment has already been destroyed.")
        return env_locals.setdefault(self, {})

    def __getattr__(self, key):
        # protocol probes (copy, pickle, hasattr on dunders) expect AttributeError and
        # never denote stored values
        if key.startswith('__') and key.endswith('__'):
            raise AttributeError(key)
        values = self._values()
        if key not in values:
            raise AttributeError(key)
        return values[key]

    def __setattr__(self, key, value):
        self._values()[key] = value

    def __delattr__(self, key):
        self._values().pop(key)


cdef Environment use_environment(EnvironmentData env):
    if env is None:
        raise ValueError("env may not be None.")

    cdef Environment instance = Environment.__new__(Environment)
    instance.env = weakref.ref(env)

    return instance

def get_current_environment():
    env = get_policy().get_current_environment()
    if env is None:
        raise RuntimeError("We are not running inside an environment.")

    vsscript_get_core_internal(env) # Make sure a core is defined
    return use_environment(env)

# Create an empty list whose instance will represent a not passed value.
_EMPTY = []

class VideoOutputTuple(typing.NamedTuple):
    clip: VideoNode
    alpha: typing.Union[VideoNode, None]
    alt_output: typing.Literal[0, 1, 2]


def _construct_type(signature):
    type,*opt = signature.split(":")
    # Residency modifiers refine the type ("vnode:gpu", "vnode:all"); they do not mark
    # the argument optional the way trailing "opt" does.
    opt = [m for m in opt if m not in ("gpu", "all")]

    # Handle Arrays.
    if type.endswith("[]"):
        array = True
        type = type[:-2]
    else:
        array = False

    # Handle types
    if type == "vnode":
        type = vapoursynth.VideoNode
    elif type == "anode":
        type = vapoursynth.AudioNode
    elif type == "vframe":
        type = vapoursynth.VideoFrame
    elif type == "aframe":
        type = vapoursynth.AudioFrame
    elif type == "func":
        type = typing.Union[vapoursynth.Func, typing.Callable]
    elif type == "int":
        type = int
    elif type == "float":
        type = float
    elif type == "data":
        type = typing.Union[str, bytes, bytearray]
    else:
        type = typing.Any

    # Make the type a sequence.
    if array:
        type = typing.Union[type, typing.Sequence[type]]

    # Mark an optional type
    if opt:
        type = typing.Optional[type]

    return type

def _construct_parameter(signature):
    if signature == "any":
        return inspect.Parameter(
            "kwargs", inspect.Parameter.VAR_KEYWORD,
            annotation=typing.Any
        )

    name, signature = signature.split(":", 1)

    if keyword.iskeyword(name):
        name += "_"

    type = _construct_type(signature)

    __,*opt = signature.split(":")
    opt = [m for m in opt if m not in ("gpu", "all")]
    if opt:
        default_value = None
    else:
        default_value = inspect.Parameter.empty

    return inspect.Parameter(
        name, inspect.Parameter.POSITIONAL_OR_KEYWORD,
        default=default_value, annotation=type
    )

def construct_signature(signature, return_signature, injected=None, name=None):
    if isinstance(signature, vapoursynth.Function):
        signature = signature.signature

    params = list(
        _construct_parameter(param)
        for param in signature.split(";")
        if param
    )

    if injected and params:
        del params[0]

    return_annotations = list(
        _construct_parameter(rparam)
        for rparam in return_signature.split(";")
        if rparam
    )

    if not return_annotations:
        return_annotation = None
    elif len(return_annotations) == 1:
        return_annotation = return_annotations.pop().annotation
    else:
        ret_dict_name = f'_ReturnDict_{name}' if name else '_ReturnDict'
        return_annotation = typing.TypedDict(
            ret_dict_name, {ret_ann.name: ret_ann.annotation for ret_ann in return_annotations}, total=True
        )
        return_annotation.__module__ = Exception.__module__


    return inspect.Signature(tuple(params), return_annotation=return_annotation)

def _construct_repr_wrap(value):
    if isinstance(value, (enum.Enum, VideoFormat)):
        return value.name

    if isinstance(value, typing.Iterator):
        value = ', '.join(_construct_repr_wrap(v) for v in value)

    to_wrap = isinstance(value, str) and not value.startswith('<') and ' ' in value

    if to_wrap:
        return f'"{value}"'

    return value

def _construct_repr(obj, **kwargs):
    address = f'{id(obj):X}'.rjust(16, "0")

    add_data = ''

    if kwargs:
        add_data += ', '.join(
            f'{key}={_construct_repr_wrap(value)}'
            for key, value in kwargs.items()
        )
        add_data = f' {add_data}'

    return f'<{obj.__class__.__module__}.{obj.__class__.__qualname__} object at 0x{address}{add_data}>'

class Error(Exception):
    def __init__(self, value):
        self.value = value

    def __str__(self):
        return str(self.value)

    def __repr__(self):
        return repr(self.value)


cdef SynchronizedDict _get_output_dict(funcname="this function"):
    cdef EnvironmentData env = _env_current()
    if env is None:
        raise Error(f'Internal environment id not set. {funcname} called from a filter callback?')
    cdef SynchronizedDict outputs
    with cython.critical_section(env):
        outputs = env.outputs
    if outputs is None:
        raise Error(f'{funcname} called on an environment that has already been destroyed.')
    return outputs


def clear_output(int index = 0):
    _get_output_dict("clear_output").pop(index, None)


def clear_outputs():
    _get_output_dict("clear_outputs").clear()


def get_outputs():
    # Proxy the inner dict itself so keys()/values()/items() stay live dict views and
    # comparisons keep dict semantics; the proxy is read-only, and bare dict reads
    # need no lock on free-threaded builds.
    return MappingProxyType(_get_output_dict("get_outputs").data)


def get_output(int index = 0):
    return _get_output_dict("get_output")[index]


cdef class FuncData(object):
    cdef object func
    cdef VSCore *core
    cdef EnvironmentData env

    def __init__(self):
        raise Error('Class cannot be instantiated directly')

    def __call__(self, **kwargs):
        return self.func(**kwargs)

cdef FuncData createFuncData(object func, VSCore *core, EnvironmentData env):
    cdef FuncData instance = FuncData.__new__(FuncData)
    instance.func = func
    instance.core = core
    instance.env = env
    return instance

cdef class Func(object):
    cdef const VSAPI *funcs
    cdef VSFunction *ref
    # the one it was got from, None when that isn't known
    cdef Core core

    def __init__(self):
        raise Error('Class cannot be instantiated directly')

    def __dealloc__(self):
        # released gil: the plugin's free callback may wait on a lock a plugin thread holds while
        # it delivers to the Python log handler
        cdef VSFunction *ref = self.ref
        cdef const VSAPI *funcs = self.funcs
        if funcs:
            with nogil:
                funcs.freeFunction(ref)

    def __call__(self, **kwargs):
        cdef VSMap *outm
        cdef VSMap *inm
        cdef const VSAPI *vsapi
        cdef const char *error
        cdef const VSAPI *funcs = self.funcs
        cdef VSFunction *ref = self.ref
        cdef EnvironmentData env = self.core.environment() if self.core is not None else _env_current()
        vsapi = getVSAPIInternal()
        outm = funcs.createMap()
        inm = funcs.createMap()
        try:
            dictToMap(kwargs, inm, NULL, vsapi, env)
            # released so a long running C side function does not stall every python
            # thread; a python backed one reacquires the gil itself
            with nogil:
                funcs.callFunction(ref, inm, outm)
            error = funcs.mapGetError(outm)
            if error:
                msg_str = error.decode('utf-8', 'backslashreplace')
                py_exc = env.retrieve_exception(msg_str) if env is not None else None
                raise py_exc or Error(msg_str)
            return mapToDict(outm, True, self.core)
        finally:
            vsapi.freeMap(outm)
            vsapi.freeMap(inm)

# env is the environment it runs in, the current one when it isn't given
cdef Func createFuncPython(object func, VSCore *core, const VSAPI *funcs, EnvironmentData env = None):
    cdef Func instance = Func.__new__(Func)
    instance.funcs = funcs

    if env is None:
        env = _env_current()
    if env is None:
        raise Error('Internal environment id not set. Did the environment die?')
    fdata = createFuncData(func, core, env)

    Py_INCREF(fdata)
    instance.ref = instance.funcs.createFunction(publicFunction, <void *>fdata, freeFunc, core)
    return instance

cdef Func createFuncRef(VSFunction *ref, const VSAPI *funcs, Core core):
    cdef Func instance = Func.__new__(Func)
    instance.funcs = funcs
    instance.ref = ref
    instance.core = core
    return instance


cdef EnvironmentData _caller_env():
    # The current environment as far as a frame request is concerned. One that has been destroyed
    # doesn't count, nothing waits for the request there any longer.
    cdef EnvironmentData env = _env_current()
    return env if env is not None and env.alive else None


cdef _admit_frame_request(EnvironmentData env, EnvironmentData caller_env):
    # Makes environment teardown wait for a frame request, and refuses it once teardown has claimed
    # an environment. Both the node's environment and, when it is a different one, the caller's
    # track it: the first is the one whose destruction invalidates the node, the second the one the
    # callback runs in.
    cdef bint admitted = env is None or env.requests.enter()
    if admitted and caller_env is not None and caller_env is not env and not caller_env.requests.enter():
        admitted = False
        if env is not None:
            env.requests.leave()
    if not admitted:
        raise Error('The environment is being destroyed, no new frame requests can be started.')


cdef _end_frame_request(EnvironmentData env, EnvironmentData caller_env):
    if env is not None:
        env.requests.leave()
    if caller_env is not None and caller_env is not env:
        caller_env.requests.leave()


cdef void writeAll(object fileobj, object data) except *:
    """Writes the whole of data to fileobj, looping over partial writes: a raw stream may
    accept fewer bytes than offered, and its return value is the only way to know. A raw
    stream reporting no progress at all is non-blocking, which output cannot serve; anything
    else answering None is a duck typed sink that took everything, as such sinks always have."""
    cdef object view = data if isinstance(data, memoryview) else memoryview(data)
    cdef Py_ssize_t total = view.nbytes
    cdef Py_ssize_t done = 0
    while done < total:
        n = fileobj.write(view[done:] if done else view)
        if n is None:
            if isinstance(fileobj, io.RawIOBase):
                raise BlockingIOError("output needs a blocking stream, the write accepted nothing")
            return
        if n <= 0:
            raise OSError("write() accepted nothing")
        done += n


cdef class CallbackData(object):
    cdef const VSAPI *funcs
    cdef object callback

    cdef RawNode node

    # the node's environment, where tunnelled exceptions are looked up
    cdef EnvironmentData env
    # the caller's environment at request time, where the callback runs; None when
    # the request was made outside any environment
    cdef EnvironmentData caller_env

    def __init__(self, RawNode node not None, object callback):
        # Keeps the node alive during the call.
        self.node = node

        self.callback = callback
        self.env = node.core.environment()
        self.caller_env = _caller_env()
        # ended by frameDoneImpl
        _admit_frame_request(self.env, self.caller_env)


cdef createCallbackData(const VSAPI* funcs, RawNode node, object cb):
    cbd = CallbackData(node, cb)
    cbd.funcs = funcs
    return cbd


cdef class FramePtr(object):
    cdef const VSFrame *f
    cdef const VSAPI *funcs

    def __init__(self):
        raise Error('Class cannot be instantiated directly')

    def __dealloc__(self):
        cdef const VSFrame *f = self.f
        cdef const VSAPI *funcs = self.funcs
        if funcs:
            # Released for the reason RawFrame.close gives. Nothing else can reach this object
            # at dealloc, so no detaching is needed.
            with nogil:
                funcs.freeFrame(f)

cdef FramePtr createFramePtr(const VSFrame *f, const VSAPI *funcs):
    cdef FramePtr instance = FramePtr.__new__(FramePtr)
    instance.f = f
    instance.funcs = funcs
    return instance


cdef void _enter_frame_callback(EnvironmentData env, object ident) except *:
    with cython.critical_section(env):
        env.callback_depth[ident] = env.callback_depth.get(ident, 0) + 1


cdef void _leave_frame_callback(EnvironmentData env, object ident) except *:
    with cython.critical_section(env):
        depth = env.callback_depth.get(ident, 1) - 1
        if depth > 0:
            env.callback_depth[ident] = depth
        else:
            env.callback_depth.pop(ident, None)


# The body is a separate gil-holding function for the reason given at _call_log_handler, and so that
# `with nogil` is usable inside it, which Cython refuses within the `with gil` of a nogil function.
cdef void frameDoneImpl(void *data, const VSFrame *f, int n, VSNode *node, const char *errormsg) noexcept:
    result = error = None
    d = <CallbackData>data
    env = d.env
    caller_env = d.caller_env
    # Both environments that admitted the request would wait for its end: the node's, and the
    # caller's the callback runs in when that is a different one. Each has to know it is inside
    # this callback for destroy_environment to defer instead of waiting for the very callback it
    # was called from.
    ident = get_ident()
    if env is not None:
        _enter_frame_callback(env, ident)
    if caller_env is not None and caller_env is not env:
        _enter_frame_callback(caller_env, ident)

    try:
        try:
            if d.node.node == NULL:
                if f != NULL:
                    # Released for the reason RawFrame.close gives. Inline rather than deferred
                    # to the end of the call, where anything raising in the finally would skip it.
                    with nogil:
                        d.funcs.freeFrame(f)
                error = Error("Use of invalidated VideoNode (the environment has been destroyed).")
            elif f == NULL:
                error_str = 'Internal error - no error message.'
                if errormsg != NULL:
                    error_str = errormsg.decode('utf-8', 'backslashreplace')
                py_exc = d.env.retrieve_exception(error_str) if d.env is not None else None
                error = py_exc or Error(error_str)
            else:
                result = createConstFrame(f, d.funcs, d.node.core)
        except BaseException as e:
            # Whatever went wrong building the answer is the answer. The callback is the only
            # thing that settles get_frame_async's future and wakes frames(), so an exception
            # here that skipped it would leave them waiting forever.
            result = None
            error = e

        try:
            if d.caller_env is not None:
                with use_environment(d.caller_env).use():
                    d.callback(result, error)
            else:
                # requested outside any environment, so there is none to switch to
                d.callback(result, error)
        except:
            traceback.print_exc()
    finally:
        _end_frame_request(env, caller_env)
        if env is not None:
            _leave_frame_callback(env, ident)
        if caller_env is not None and caller_env is not env:
            _leave_frame_callback(caller_env, ident)
        Py_DECREF(d)

cdef void __stdcall frameDoneCallback(void *data, const VSFrame *f, int n, VSNode *node, const char *errormsg) noexcept nogil:
    with gil:
        frameDoneImpl(data, f, n, node, errormsg)

cdef object intToRangeFilter(int64_t value, str key):
    isrange = (key == '_Range')
    iscolorrange = (key =='_ColorRange')
    if ((isrange and value == Range.RANGE_FULL) or (iscolorrange and value == Range.RANGE_LIMITED)):
        return Range.RANGE_FULL
    elif ((isrange and value == Range.RANGE_LIMITED) or (iscolorrange and value == Range.RANGE_FULL)):
        return Range.RANGE_LIMITED
    return value

cdef int64_t rangeToIntFilter(object value, str key):
    if (key == '_ColorRange') and (isinstance(value, Range)):
        warnings.warn('The _ColorRange property has been deprecated, use _Range instead', DeprecationWarning)
        if value == Range.RANGE_FULL:
            value = Range.RANGE_LIMITED
        elif value == Range.RANGE_LIMITED:
            value = Range.RANGE_FULL
    return int(value)

# core is the one the nodes and frames in the map belong to, the current one when it isn't given
cdef object mapToDict(const VSMap *map, bint flatten, Core core = None):
    cdef const VSAPI *funcs = getVSAPIInternal()
    cdef int numKeys = funcs.mapNumKeys(map)
    retdict = {}
    cdef const char *retkey
    cdef int proptype

    cdef int numElements

    for x in range(numKeys):
        retkey = funcs.mapGetKey(map, x)
        proptype = funcs.mapGetType(map, retkey)
        decretkey = retkey.decode('utf-8')
        numElements = funcs.mapNumElements(map, retkey)
        vval = []
        for y in range(numElements):
            if proptype == ptInt:
                newval = intToRangeFilter(funcs.mapGetInt(map, retkey, y, NULL), decretkey)
            elif proptype == ptFloat:
                newval = funcs.mapGetFloat(map, retkey, y, NULL)
            elif proptype == ptData:
                newval = funcs.mapGetData(map, retkey, y, NULL)[:funcs.mapGetDataSize(map, retkey, y, NULL)]
                if funcs.mapGetDataTypeHint(map, retkey, y, NULL) == dtUtf8:
                    try:
                        newval = newval.decode('utf-8')
                    except UnicodeDecodeError:
                        # tagged as text but not valid utf-8: the bytes as they are, the way
                        # an untagged value comes back, rather than an unreadable map
                        pass
            elif proptype == ptVideoNode or proptype == ptAudioNode:
                # the wrapper belongs to the core the node lives in, the caller's when it
                # is known; resolved before the reference is taken, since without a
                # current environment the lookup raises and a reference taken first
                # would never be released
                if core is None:
                    core = _get_core()
                newval = createNode(funcs.mapGetNode(map, retkey, y, NULL), funcs, core)
            elif proptype == ptVideoFrame or proptype == ptAudioFrame:
                if core is None:
                    core = _get_core()
                newval = createConstFrame(funcs.mapGetFrame(map, retkey, y, NULL), funcs, core)
            elif proptype == ptFunction:
                newval = createFuncRef(funcs.mapGetFunction(map, retkey, y, NULL), funcs, core)

            if y == 0:
                vval = newval
            elif y == 1:
                vval = [vval, newval]
            else:
                vval.append(newval)
        retdict[decretkey] = vval

    if not flatten:
        return retdict
    elif len(retdict) == 0:
        return None
    elif len(retdict) == 1:
        a, b = retdict.popitem()
        return b
    else:
        return retdict

# env is the environment that Python functions among the values run in, see createFuncPython
cdef void dictToMap(dict ndict, VSMap *inm, VSCore *core, const VSAPI *funcs, EnvironmentData env = None) except *:
    for key in ndict:
        ckey = key.encode('utf-8')
        val = ndict[key]

        if isinstance(val, (str, bytes, bytearray, RawNode, RawFrame, enum.Flag)):
            val = [val]
        else:
            try:
                iter(val)
            except:
                val = [val]

        for v in val:
            if isinstance(v, (int, enum.Flag)):
                if funcs.mapSetInt(inm, ckey, rangeToIntFilter(v, key), 1) != 0:
                    raise Error('not all values are of the same type in ' + key)
            elif isinstance(v, float):
                if funcs.mapSetFloat(inm, ckey, float(v), 1) != 0:
                    raise Error('not all values are of the same type in ' + key)
            elif isinstance(v, str):
                s = v.encode('utf-8')
                if funcs.mapSetData(inm, ckey, s, <int>len(s), dtUtf8, 1) != 0:
                    raise Error('not all values are of the same type in ' + key)
            elif isinstance(v, (bytes, bytearray)):
                if funcs.mapSetData(inm, ckey, v, <int>len(v), dtBinary, 1) != 0:
                    raise Error('not all values are of the same type in ' + key)
            elif isinstance(v, RawNode):
                with cython.critical_section(v):
                    (<RawNode>v).ensure_valid()
                    if funcs.mapSetNode(inm, ckey, (<RawNode>v).node, 1) != 0:
                        raise Error('not all values are of the same type in ' + key)
            elif isinstance(v, RawFrame):
                if funcs.mapSetFrame(inm, ckey, (<RawFrame>v)._hold().f, 1) != 0:
                    raise Error('not all values are of the same type in ' + key)
            elif isinstance(v, Func):
                if funcs.mapSetFunction(inm, ckey, (<Func>v).ref, 1) != 0:
                    raise Error('not all values are of the same type in ' + key)
            elif callable(v):
                tf = createFuncPython(v, core, funcs, env)

                if funcs.mapSetFunction(inm, ckey, (<Func>tf).ref, 1) != 0:
                    raise Error('not all values are of the same type in ' + key)

            else:
                raise Error('argument ' + key + ' was passed an unsupported type (' + type(v).__name__ + ')')


cdef void typedDictToMap(dict ndict, dict atypes, VSMap *inm, VSCore *core, const VSAPI *funcs, bint filterAllInts, EnvironmentData env) except *:
    for key in ndict:
        ckey = key.encode('utf-8')
        val = ndict[key]
        if val is None:
            continue

        if isinstance(val, (str, bytes, bytearray, RawNode, RawFrame, enum.Flag)):
            val = [val]
        else:
            try:
                iter(val)
            except:
                val = [val]
            else:
                # materialized, since a generator or iterator is consumed by the loop below and then fails at len(val)
                val = list(val)

        for v in val:
            if (atypes[key][:5] == 'vnode' and isinstance(v, VideoNode)) or (atypes[key][:5] == 'anode' and isinstance(v, AudioNode)):
                with cython.critical_section(v):
                    (<RawNode>v).ensure_valid()
                    if funcs.mapSetNode(inm, ckey, (<RawNode>v).node, 1) != 0:
                        raise Error('not all values are of the same type in ' + key)
            elif ((atypes[key][:6] == 'vframe') and isinstance(v, VideoFrame)) or (atypes[key][:6] == 'aframe' and isinstance(v, AudioFrame)):
                if funcs.mapSetFrame(inm, ckey, (<RawFrame>v)._hold().f, 1) != 0:
                    raise Error('not all values are of the same type in ' + key)
            elif atypes[key][:4] == 'func' and isinstance(v, Func):
                if funcs.mapSetFunction(inm, ckey, (<Func>v).ref, 1) != 0:
                    raise Error('not all values are of the same type in ' + key)
            elif atypes[key][:4] == 'func' and callable(v):
                tf = createFuncPython(v, core, funcs, env)
                if funcs.mapSetFunction(inm, ckey, tf.ref, 1) != 0:
                    raise Error('not all values are of the same type in ' + key)
            elif atypes[key][:3] == 'int':
                if funcs.mapSetInt(inm, ckey, rangeToIntFilter(v, '_ColorRange') if filterAllInts else rangeToIntFilter(v, key), 1) != 0:
                    raise Error('not all values are of the same type in ' + key)
            elif atypes[key][:5] == 'float':
                if funcs.mapSetFloat(inm, ckey, float(v), 1) != 0:
                    raise Error('not all values are of the same type in ' + key)
            elif atypes[key][:4] == 'data':
                if not isinstance(v, (str, bytes, bytearray)):
                    v = str(v)
                if isinstance(v, str):
                    s = v.encode('utf-8')
                else:
                    s = v
                if funcs.mapSetData(inm, ckey, s, <int>len(s), dtUtf8 if isinstance(v, str) else dtBinary, 1) != 0:
                    raise Error('not all values are of the same type in ' + key)
            else:
                raise Error('argument ' + key + ' was passed an unsupported type (expected ' + atypes[key] + ' compatible type but got ' + type(v).__name__ + ')')
        if len(val) == 0:
        # set an empty key if it's an empty array
            if atypes[key][:5] == 'vnode':
                funcs.mapSetEmpty(inm, ckey, ptVideoNode)
            elif atypes[key][:5] == 'anode':
                funcs.mapSetEmpty(inm, ckey, ptAudioNode)
            elif atypes[key][:6] == 'vframe':
                funcs.mapSetEmpty(inm, ckey, ptVideoFrame)
            elif atypes[key][:6] == 'aframe':
                funcs.mapSetEmpty(inm, ckey, ptAudioFrame)
            elif atypes[key][:4] == 'func':
                funcs.mapSetEmpty(inm, ckey, ptFunction)
            elif atypes[key][:3] == 'int':
                funcs.mapSetEmpty(inm, ckey, ptInt)
            elif atypes[key][:5] == 'float':
                funcs.mapSetEmpty(inm, ckey, ptFloat)
            elif atypes[key][:4] == 'data':
                funcs.mapSetEmpty(inm, ckey, ptData)
            else:
                raise Error('argument ' + key + ' has an unknown type: ' + atypes[key])

cdef class VideoFormat(object):
    cdef readonly uint32_t id
    cdef readonly str name
    cdef readonly object color_family
    cdef readonly object sample_type
    cdef readonly int bits_per_sample
    cdef readonly int bytes_per_sample
    cdef readonly int subsampling_w
    cdef readonly int subsampling_h
    cdef readonly int num_planes

    def __init__(self):
        raise Error('Class cannot be instantiated directly')

    def _as_dict(self):
        return {
            'id': self.id,
            'name': self.name,
            'color_family': self.color_family,
            'sample_type': self.sample_type,
            'bits_per_sample': self.bits_per_sample,
            'bytes_per_sample': self.bytes_per_sample,
            'subsampling_w': self.subsampling_w,
            'subsampling_h': self.subsampling_h,
            'num_planes': self.num_planes
        }

    def replace(self, **kwargs):
        core = kwargs.pop("core", None) or _get_core()
        vals = {
            'color_family': self.color_family,
            'sample_type': self.sample_type,
            'bits_per_sample': self.bits_per_sample,
            'subsampling_w': self.subsampling_w,
            'subsampling_h': self.subsampling_h,
            **kwargs,
        }
        return core.query_video_format(**vals)

    def __eq__(self, other):
        if not isinstance(other, VideoFormat):
            return False
        return other.id == self.id

    def __hash__(self):
        return hash(self.id)

    def __int__(self):
        return self.id

    def __repr__(self):
        return _construct_repr(
            self, id=self.id, name=self.name,
            color_family=self.color_family,
            sample_type=self.sample_type,
            bits_per_sample=self.bits_per_sample,
            bytes_per_sample=self.bytes_per_sample,
            num_planes=self.num_planes,
            subsampling_w=self.subsampling_w,
            subsampling_h=self.subsampling_h,
        )

    def __str__(self):
        return (
            'VideoFormat\n'
            f'\tID: {self.id:d}\n'
            f'\tName: {self.name}\n'
            f'\tColor Family: {self.color_family.name}\n'
            f'\tSample Type: {self.sample_type.name}\n'
            f'\tBits Per Sample: {self.bits_per_sample:d}\n'
            f'\tBytes Per Sample: {self.bytes_per_sample:d}\n'
            f'\tNum Planes: {self.num_planes:d}\n'
            f'\tSubsampling W: {f"{1 << self.subsampling_w}x" if self.subsampling_w else "None"}\n'
            f'\tSubsampling H: {f"{1 << self.subsampling_h}x" if self.subsampling_h else "None"}\n'
        )

cdef VideoFormat createVideoFormat(const VSVideoFormat *f, const VSAPI *funcs, VSCore *core):
    cdef VideoFormat instance = VideoFormat.__new__(VideoFormat)
    cdef char nameBuffer[32]
    if f.colorFamily != cfUndefined:
        funcs.getVideoFormatName(f, nameBuffer)
        instance.name = nameBuffer.decode('utf-8')
    else:
        instance.name = 'None'
    instance.color_family = ColorFamily(f.colorFamily)
    instance.sample_type = SampleType(f.sampleType)
    instance.bits_per_sample = f.bitsPerSample
    instance.bytes_per_sample = f.bytesPerSample
    instance.subsampling_w = f.subSamplingW
    instance.subsampling_h = f.subSamplingH
    instance.num_planes = f.numPlanes
    instance.id = funcs.queryVideoFormatID(instance.color_family, instance.sample_type, instance.bits_per_sample, instance.subsampling_w, instance.subsampling_h, core)
    return instance

cdef bytes _stored_name(bytes name):
    # Asked for the old name _ColorRange, mapNumElements and mapGetType look at _Range. Of the
    # functions that get values only those for integers do.
    return b'_Range' if name == b'_ColorRange' else name


cdef list _frames_in_property(const VSMap *m, bytes name, const VSAPI *funcs):
    # References to the frames a property holds. Whoever removes the property keeps them until after
    # that, so that the frames are freed without the GIL, see RawFrame.close.
    cdef bytes key = _stored_name(name)
    cdef int t = funcs.mapGetType(m, key)
    if t != ptVideoFrame and t != ptAudioFrame:
        return []
    return [createFramePtr(funcs.mapGetFrame(m, key, i, NULL), funcs) for i in range(funcs.mapNumElements(m, key))]


cdef _convert_property(VSMap *new, str name, value, const VSAPI *funcs):
    # Sets a property in a map of its own. Everything the caller controls runs in here: iterating
    # what they passed, an int subclass' __int__, a str's encoding. Any of it can close the frame the
    # property is for, and any value can be refused. So the frame's own map is only fetched and
    # changed once this has succeeded and nothing user written is left to run.
    cdef bytes b = name.encode('utf-8')
    cdef int ret
    val = value
    if (name == '_ColorRange'):
        warnings.warn('The _ColorRange frame property has been deprecated, use _Range instead', DeprecationWarning)
        if isinstance(val, Range):
            if val == Range.RANGE_FULL:
                val = 0
            elif val == Range.RANGE_LIMITED:
                val = 1
    if isinstance(val, (str, bytes, bytearray, RawNode, RawFrame, enum.Flag)):
        val = [val]
    else:
        try:
            iter(val)
        except:
            val = [val]
        else:
            # a generator is drained here rather than while the native map is held
            val = list(val)

    # the last one counts when the same property is set twice
    funcs.mapDeleteKey(new, b)
    for i, v in enumerate(val):
        if isinstance(v, RawNode):
            raise Error('Nodes cannot be stored in frame properties')
        elif isinstance(v, RawFrame):
            ret = funcs.mapSetFrame(new, b, (<RawFrame>v)._hold().f, 1)
        elif isinstance(v, Func) or callable(v):
            raise Error('Functions cannot be stored in frame properties')
        elif isinstance(v, (int, enum.Flag)):
            ret = funcs.mapSetInt(new, b, int(v), 1)
        elif isinstance(v, float):
            ret = funcs.mapSetFloat(new, b, float(v), 1)
        elif isinstance(v, str):
            data = v.encode('utf-8')
            ret = funcs.mapSetData(new, b, data, <int>len(data), dtUtf8, 1)
        elif isinstance(v, (bytes, bytearray)):
            data = bytes(v)
            ret = funcs.mapSetData(new, b, data, <int>len(data), dtBinary, 1)
        else:
            raise Error('Setter was passed an unsupported type (' + type(v).__name__ + ')')
        if ret != 0:
            # nothing is set at first, so only the name can make the first value fail
            if i == 0:
                raise Error(repr(name) + ' is not a valid property name, it must be a letter or underscore followed by letters, digits and underscores')
            raise Error('Not all values are of the same type')


# Other threads may use the properties of the same frame. Each access to them is therefore a critical
# section of the frame without any Python code in it, which would let others run with a GIL as well.
cdef class FrameProps(object):
    cdef RawFrame frame
    cdef const VSAPI *funcs
    cdef bint readonly

    def __init__(self):
        raise Error('Class cannot be instantiated directly')

    def __contains__(self, str name):
        cdef FramePtr held = self.frame._hold()
        cdef bytes b = name.encode('utf-8')
        with cython.critical_section(self.frame):
            return self.funcs.mapNumElements(self.funcs.getFramePropertiesRO(held.f), b) > 0

    def __getitem__(self, str name):
        if (name == '_ColorRange'):
            warnings.warn('The _ColorRange frame property has been deprecated, use _Range instead', DeprecationWarning)
        cdef FramePtr held = self.frame._hold()
        cdef const VSMap *m
        cdef bytes b = name.encode('utf-8')
        cdef list ol = []
        cdef int numelem
        cdef int t
        cdef const int64_t *intArray
        cdef const double *floatArray
        cdef const char *data
        cdef int size
        cdef bytes stored = _stored_name(b)
        with cython.critical_section(self.frame):
            m = self.funcs.getFramePropertiesRO(held.f)
            numelem = self.funcs.mapNumElements(m, b)
            t = self.funcs.mapGetType(m, b)
            if t == ptInt and numelem > 0:
                if name == '_ColorRange':
                    # mapGetIntArray's _ColorRange compatibility path can only serve the
                    # flipped value from static 0/1 storage, which clamps out-of-range
                    # values that are defined to pass through unchanged; the scalar getter
                    # flips by value and preserves them.
                    for i in range(numelem):
                        ol.append(self.funcs.mapGetInt(m, b, i, NULL))
                else:
                    intArray = self.funcs.mapGetIntArray(m, b, NULL)
                    for i in range(numelem):
                        ol.append(intArray[i])
            elif t == ptFloat and numelem > 0:
                floatArray = self.funcs.mapGetFloatArray(m, stored, NULL)
                for i in range(numelem):
                    ol.append(floatArray[i])
            elif t == ptData:
                for i in range(numelem):
                    data = self.funcs.mapGetData(m, stored, i, NULL)
                    size = self.funcs.mapGetDataSize(m, stored, i, NULL)
                    aval = data[:size]
                    if self.funcs.mapGetDataTypeHint(m, stored, i, NULL) == dtUtf8:
                        try:
                            aval = data[:size].decode('utf-8')
                        except UnicodeDecodeError:
                            pass  # not valid utf-8 despite the tag: bytes, as in mapToDict
                    ol.append(aval)
            else:
                ol = _frames_in_property(m, b, self.funcs)

        if numelem < 0:
            raise KeyError('No key named ' + name + ' exists')
        if t == ptInt and name in ('_Range', '_ColorRange'):
            ol = [intToRangeFilter(value, name) for value in ol]
        elif t == ptVideoFrame or t == ptAudioFrame:
            ol = [createConstFrame(self.funcs.addFrameRef((<FramePtr>frame).f), self.funcs, self.frame.core) for frame in ol]

        if len(ol) == 1:
            return ol[0]
        else:
            return ol

    def __setitem__(self, str name, value):
        self.frame._ensure_open()
        if self.readonly:
            raise Error('Cannot set properties of a read only object')
        cdef VSMap *m
        cdef FramePtr held
        cdef bytes b = name.encode('utf-8')
        cdef const VSAPI *funcs = self.funcs
        cdef VSMap *new = funcs.createMap()
        try:
            _convert_property(new, name, value, funcs)
            held = self.frame._hold()
            with cython.critical_section(self.frame):
                m = funcs.getFramePropertiesRW(<VSFrame *>held.f)
                replaced = _frames_in_property(m, b, funcs)
                funcs.mapDeleteKey(m, b)
                funcs.copyMap(new, m)
        finally:
            funcs.freeMap(new)

    cdef _replace_all(self, new_props):
        # as __setitem__ does with one
        if self.readonly:
            raise Error('Cannot set properties of a read only object')
        cdef VSMap *m
        cdef FramePtr held
        cdef const VSAPI *funcs = self.funcs
        cdef VSMap *new = funcs.createMap()
        cdef VSMap *replaced = funcs.createMap()
        try:
            for name, value in {**new_props}.items():
                _convert_property(new, name, value, funcs)
            held = self.frame._hold()
            with cython.critical_section(self.frame):
                m = funcs.getFramePropertiesRW(<VSFrame *>held.f)
                funcs.copyMap(m, replaced)
                funcs.clearMap(m)
                funcs.copyMap(new, m)
        finally:
            with nogil:
                funcs.freeMap(replaced)
                funcs.freeMap(new)

    def __delitem__(self, str name):
        cdef FramePtr held = self.frame._hold()
        if self.readonly:
            raise Error('Cannot delete properties of a read only object')
        cdef VSMap *m
        cdef bytes b = name.encode('utf-8')
        with cython.critical_section(self.frame):
            m = self.funcs.getFramePropertiesRW(<VSFrame *>held.f)
            removed = _frames_in_property(m, b, self.funcs)
            self.funcs.mapDeleteKey(m, b)

    def __iter__(self):
        # the keys are snapshotted: a caller may close the frame while iterating, and
        # the property map dies with it
        cdef FramePtr held = self.frame._hold()
        cdef const VSMap *m
        with cython.critical_section(self.frame):
            m = self.funcs.getFramePropertiesRO(held.f)
            names = [self.funcs.mapGetKey(m, i).decode('utf-8') for i in range(self.funcs.mapNumKeys(m))]
        return iter(names)

    def __len__(self):
        cdef FramePtr held = self.frame._hold()
        with cython.critical_section(self.frame):
            return self.funcs.mapNumKeys(self.funcs.getFramePropertiesRO(held.f))

    def __setattr__(self, str name, value):
        self[name] = value

    def __delattr__(self, str name):
        del self[name]

    def __getattr__(self, str name):
        try:
           return self[name]
        except KeyError as e:
           raise AttributeError from e

    def keys(self):
        return KeysView(self)

    def items(self):
        return ItemsView(self)

    def values(self):
        return ValuesView(self)

    def get(self, key, /, default=None):
        if key in self:
            try:
                return self[key]
            except KeyError:
                # another thread has just removed it, which takes a build without a GIL
                pass
        return default

    def pop(self, key, /, default=_EMPTY):
        if key in self:
            try:
                value = self[key]
                del self[key]
                return value
            except KeyError:
                pass

        # The is-operator is required to ensure that
        # we have actually passed the _EMPTY list instead any other list with length zero.
        if default is _EMPTY:
            raise KeyError

        return default

    def popitem(self):
        for key in self:
            try:
                return (key, self.pop(key))
            except KeyError:
                # another thread has taken this one
                pass
        raise KeyError

    def clear(self):
        self.frame._ensure_open()
        if self.readonly:
            raise Error('Cannot delete properties of a read only object')
        self._replace_all({})

    def update(self, *args, **kwargs):
        # This code converts the positional argument into a dict of our own which we then can
        # update with the kwargs.
        if 0 < len(args) < 2:
            args = dict(args[0])
        elif len(args) > 1:
            raise TypeError("update takes 1 positional argument but %d was given" % len(args))
        else:
            args = {}

        args.update(kwargs)

        for k, v in args.items():
            self[k] = v

    def setdefault(self, key, default=0, /):
        if key not in self:
            self[key] = default
        return self.get(key, default)

    def copy(self):
        # We can't copy VideoFrames directly, so we're just gonna return a real dictionary.
        return dict(self)

    def __dir__(self):
        self.frame._ensure_open()
        return super(FrameProps, self).__dir__() + list(self.keys())

    def __repr__(self):
        if self.frame.closed:
            return "<vapoursynth.FrameProps on closed frame>"
        return "<vapoursynth.FrameProps %r>" % dict(self)


MutableMapping.register(FrameProps)


cdef FrameProps createFrameProps(RawFrame f):
    cdef FrameProps instance = FrameProps.__new__(FrameProps)
    instance.frame = f
    instance.funcs = f.funcs
    instance.readonly = f.readonly
    return instance



class ChannelLayout(int):
    def __contains__(self, layout):
        return bool(self & (1 << layout))

    def __iter__(self):
        for v in AudioChannels:
            if ((1 << v) & self):
                yield v

    def __len__(self):
        return self.bit_count()

    def __repr__(self):
        return _construct_repr(
            self, num_channels=len(self), layout=iter(self)
        )

    def __str__(self):
        layout = ', '.join([c.name for c in self])

        return (
            'ChannelLayout\n'
            f'\tNum channels: {len(self):d}\n'
            f'\tLayout: {layout}\n'
        )

@cython.no_gc_clear
cdef class RawFrame(object):
    # The reference to the frame, None once closed. Other threads may close the frame at any time,
    # also by destroying the environment, so everything that uses it gets this from _hold and keeps
    # it meanwhile. The frame is freed when nothing has it any longer.
    cdef FramePtr ptr
    cdef VSFrame *f
    # the one it was made with, whose environment closes it
    cdef Core core
    cdef const VSAPI *funcs
    cdef unsigned flags

    cdef object __weakref__

    def __init__(self):
        raise Error('Class cannot be instantiated directly')

    def copy(self):
        raise NotImplementedError

    @cython.critical_section
    cdef VSFrame *_copy(self) except NULL:
        # needs the core as well, which teardown frees after it has closed every frame
        self._ensure_open()
        cdef VSFrame *f = self.funcs.copyFrame(self.ptr.f, self.core.core)
        cdef int plane
        # The two share their planes until one is written to. Those handed out for writing get no
        # further copy-on-write, see _frame.getdata, so the copy needs its own of them right away.
        if self.flags & 1:
            for plane in range(3):
                if not self.flags & (2 << plane):
                    self.funcs.getWritePtr(f, plane)
        return f

    @property
    def closed(self):
        return self.ptr is None

    cdef _ensure_open(self):
        if self.ptr is None:
            raise RuntimeError("The Frame has already been released.")

    @cython.critical_section
    cdef FramePtr _hold(self):
        self._ensure_open()
        return self.ptr

    def close(self):
        # The frame is let go on return, once it is marked as closed, since other threads run while
        # it is freed.
        # Freeing a GPU resident frame destroys its planes, which returns their regions
        # through the allocator's mutex, and GPU work holds that mutex across driver calls,
        # so the free can wait. Every freeFrame in this file releases the GIL rather than
        # stall the other Python threads meanwhile. It no longer guards against a deadlock:
        # that needed a log call under the mutex, and the Vulkan validation messages that
        # were one go to stderr now.
        cdef FramePtr held
        with cython.critical_section(self):
            held = self.ptr
            self.ptr = None

    def __getitem__(self, index):
        raise NotImplementedError

    def __len__(self):
        raise NotImplementedError

    def __enter__(self):
        return self

    def __exit__(self, exc=None, val=None, tb=None):
        self.close()

    @property
    def props(self):
        self._ensure_open()
        return createFrameProps(self)

    @props.setter
    def props(self, new_props):
        self._ensure_open()
        createFrameProps(self)._replace_all(new_props)

    @property
    def gpu_resident(self):
        return bool(self.funcs.getFrameResidency(self._hold().f) == nrGPU)

    cdef FramePtr _hold_cpu(self):
        # The core's CPU accessors return NULL for a GPU frame; from python that has to
        # be an exception instead.
        cdef FramePtr held = self._hold()
        if self.funcs.getFrameResidency(held.f) == nrGPU:
            raise Error('The frame is GPU resident and its pixel data cannot be accessed directly, pass the clip through std.GPUDownload first')
        return held

    def get_write_ptr(self, int plane):
        cdef FramePtr held = self._hold_cpu()
        if self.f == NULL:
            raise Error('Can only obtain write pointer for writable frames')
        cdef const uint8_t *d
        with cython.critical_section(self):
            d = self.funcs.getWritePtr(<VSFrame *>held.f, plane)
            if d != NULL:
                # notes that the plane has been handed out for writing, which _copy has to know
                _frame.getdata(<VSFrame *>held.f, plane, &self.flags, self.funcs)
        if d == NULL:
            raise IndexError('Specified plane index out of range')
        return ctypes.c_void_p(<uintptr_t>d)

    def get_read_ptr(self, int plane):
        cdef FramePtr held = self._hold_cpu()
        cdef const uint8_t *d
        with cython.critical_section(self):
            d = self.funcs.getReadPtr(held.f, plane)
        if d == NULL:
            raise IndexError('Specified plane index out of range')
        return ctypes.c_void_p(<uintptr_t>d)

    def get_stride(self, int plane):
        cdef ptrdiff_t stride = self.funcs.getStride(self._hold().f, plane)
        if stride == 0:
            raise IndexError('Specified plane index out of range')
        return stride

    @property
    def readonly(self):
        return not self.flags & 1

    def __dealloc__(self):
        if self.core is not None:
            self.core.unregister(<uintptr_t><void *>self)


cdef class VideoFrame(RawFrame):
    cdef readonly VideoFormat format
    cdef readonly int width
    cdef readonly int height

    def __init__(self):
        raise Error('Class cannot be instantiated directly')

    def copy(self):
        return createVideoFrame(self._copy(), self.funcs, self.core)

    def readchunks(self):
        cdef FramePtr held = self._hold_cpu()

        lib = self.funcs
        frame = <VSFrame*> held.f
        format = lib.getVideoFrameFormat(frame)

        # reuse the same _2dview for each plane; the views need to hold the frame
        # reference so the data stays valid even after close()
        view = _video.allocinfo(format)
        view.base.obj = held
        view.base.readonly = not self.flags & 1

        for plane in range(format.numPlanes):
            if lib.getStride(frame, plane) == lib.getFrameWidth(frame, plane) * format.bytesPerSample:
                with cython.critical_section(self):
                    _video.fillinfo(&view.base, frame, plane, &self.flags, lib)
                yield PyMemoryView_FromObject(view)
            else:
                for row in range(lib.getFrameHeight(frame, plane)):
                    with cython.critical_section(self):
                        _video.filllineinfo(&view.base, frame, plane, row, &self.flags, lib)
                    yield PyMemoryView_FromObject(view)

    def __getitem__(self, index):
        if PyIndex_Check(index):
            index = PyNumber_Index(index)
        else:
            raise TypeError("frame indices must be integers, not %s"
                            % (type(index).__name__,))

        # only now, since an __index__ written in python may have closed the frame
        cdef FramePtr held = self._hold_cpu()
        lib = self.funcs
        frame = <VSFrame*> held.f
        format = lib.getVideoFrameFormat(frame)

        if index < 0:
            index += format.numPlanes
        if not 0 <= index < format.numPlanes:
            raise IndexError("index out of range")

        data = _video.allocinfo(format)
        data.base.obj = held
        data.base.readonly = not self.flags & 1

        with cython.critical_section(self):
            _video.fillinfo(&data.base, frame, index, &self.flags, lib)

        return PyMemoryView_FromObject(data)

    def __len__(self):
        cdef FramePtr held = self._hold()
        return self.funcs.getVideoFrameFormat(held.f).numPlanes

    def __repr__(self):
        d = 'dynamic'
        width, height = (self.width, self.height) if self.width and self.height else (d, d)

        return _construct_repr(
            self, format=self.format or d, width=width, height=height, readonly=self.readonly,
        )

    def __str__(self):
        d = 'dynamic'
        format = self.format.name if self.format else d
        width, height = (self.width, self.height) if self.width and self.height else (d, d)

        return (
            'VideoFrame\n'
            f'\tFormat: {format}\n'
            f'\tWidth: {width}\n'
            f'\tHeight: {height}\n'
            f'\tReadonly: {str(self.readonly)}\n'
        )


cdef VideoFrame createConstVideoFrame(const VSFrame *constf, const VSAPI *funcs, Core core):
    cdef VideoFrame instance = VideoFrame.__new__(VideoFrame)
    instance.ptr = createFramePtr(constf, funcs)
    instance.f = NULL
    instance.funcs = funcs
    instance.core = core
    instance.flags = 0
    instance.format = createVideoFormat(funcs.getVideoFrameFormat(constf), funcs, core.core)
    instance.width = funcs.getFrameWidth(constf, 0)
    instance.height = funcs.getFrameHeight(constf, 0)
    core.register(instance)
    return instance


cdef VideoFrame createVideoFrame(VSFrame *f, const VSAPI *funcs, Core core):
    cdef VideoFrame instance = VideoFrame.__new__(VideoFrame)
    instance.ptr = createFramePtr(f, funcs)
    instance.f = f
    instance.funcs = funcs
    instance.core = core
    instance.flags = -1
    instance.format = createVideoFormat(funcs.getVideoFrameFormat(f), funcs, core.core)
    instance.width = funcs.getFrameWidth(f, 0)
    instance.height = funcs.getFrameHeight(f, 0)
    core.register(instance)
    return instance


@cython.final
@cython.internal
cdef class _frame:

    # called in a critical section of the frame that the flags belong to
    @staticmethod
    cdef void* getdata(VSFrame* frame, int index, unsigned* flags, const VSAPI* lib) noexcept nogil:
        cdef:
            unsigned mask

        if lib.getFrameType(frame) == mtVideo:
            mask = 1 << index+1
        else:
            mask = ~1  # there's only one plane in audio frames
        if flags[0] & mask:  # trigger copy-on-write
            flags[0] &= ~mask  # only do so once, see GH-724
            return <void*> lib.getWritePtr(frame, index)
        else:
            return <void*> lib.getReadPtr(frame, index)


@cython.final
@cython.internal
@cython.freelist(16)
cdef class _2dview:
    cdef:
        Py_buffer base
        ssize_t smalltable[4]  # shape, strides

    def __cinit__(self):
        # need Py_buffer.obj to be non-NULL
        PyBuffer_FillInfo(&self.base, None, NULL, 0, True, PyBUF_SIMPLE)

        self.base.ndim = 2
        self.base.shape = &self.smalltable[0]
        self.base.strides = &self.smalltable[2]

    def __dealloc__(self):
        PyBuffer_Release(&self.base)  # not handled by Cython

    def __getbuffer__(self, Py_buffer* view, int flags):
        # provide full info right away,
        # PEP-3118 compliance is left to memoryview
        view.obj = self.base.obj  # XXX: _2dview instances are temporary
                                  #      (requires Python>=3.3)
        view.buf = self.base.buf
        view.len = self.base.len
        view.readonly = self.base.readonly
        view.itemsize = self.base.itemsize
        view.format = self.base.format
        view.ndim = self.base.ndim
        view.shape = self.base.shape
        view.strides = self.base.strides
        view.suboffsets = self.base.suboffsets
        view.internal = self.base.internal


@cython.final
@cython.internal
cdef class _video:

    @staticmethod
    cdef _2dview allocinfo(const VSVideoFormat* format):
        cdef:
            _2dview self

        self = _2dview.__new__(_2dview)
        self.base.itemsize = format.bytesPerSample
        self.base.strides[1] = format.bytesPerSample

        if format.sampleType == stInteger:
            if format.bytesPerSample == 1:
                self.base.format = 'B'
            elif format.bytesPerSample == 2:
                self.base.format = 'H'
            elif format.bytesPerSample == 4:
                self.base.format = 'I'
        elif format.sampleType == stFloat:
            if format.bytesPerSample == 2:
                self.base.format = 'e'
            elif format.bytesPerSample == 4:
                self.base.format = 'f'

        return self

    @staticmethod
    cdef void fillinfo(Py_buffer* view, VSFrame* frame, int plane, unsigned* flags, const VSAPI* lib) nogil:
        view.shape[1] = lib.getFrameWidth(frame, plane)
        view.shape[0] = lib.getFrameHeight(frame, plane)
        view.strides[0] = lib.getStride(frame, plane)
        view.len = view.shape[0] * view.shape[1] * view.itemsize
        view.buf = _frame.getdata(frame, plane, flags, lib)

    @staticmethod
    cdef void filllineinfo(Py_buffer* view, VSFrame* frame, int plane, int line, unsigned* flags, const VSAPI* lib) nogil:
        view.shape[1] = lib.getFrameWidth(frame, plane)
        view.shape[0] = 1
        view.strides[0] = lib.getStride(frame, plane)
        view.len = view.shape[0] * view.shape[1] * view.itemsize
        view.buf = <void *>(<uint8_t *>_frame.getdata(frame, plane, flags, lib) + lib.getStride(frame, plane) * line)

cdef class AudioFrame(RawFrame):
    cdef readonly object sample_type
    cdef readonly int bits_per_sample
    cdef readonly int bytes_per_sample
    cdef readonly int64_t channel_layout
    cdef readonly int num_channels

    def __init__(self):
        raise Error('Class cannot be instantiated directly')

    def copy(self):
        return createAudioFrame(self._copy(), self.funcs, self.core)

    @property
    def channels(self):
        return ChannelLayout(self.channel_layout)

    def __getitem__(self, index):
        cdef FramePtr held
        if PyIndex_Check(index):
            index = PyNumber_Index(index)

            # after the index for the reason VideoFrame gives
            held = self._hold()
            lib = self.funcs
            frame = <VSFrame*> held.f
            format = lib.getAudioFrameFormat(frame)

            if index < 0:
                index += format.numChannels
            if not 0 <= index < format.numChannels:
                raise IndexError("index out of range")

            data = _audio.allocinfo(format)
            data.base.obj = held
            data.base.readonly = not self.flags & 1

            with cython.critical_section(self):
                _audio.fillinfo(&data.base, frame, index, &self.flags, lib)

            return PyMemoryView_FromObject(data)
        else:
            raise TypeError("frame indices must be integers, not %s"
                            % (type(index).__name__,))

    def __len__(self):
        cdef FramePtr held = self._hold()
        return self.funcs.getAudioFrameFormat(held.f).numChannels

    def __repr__(self):
        return _construct_repr(
            self, sample_type=self.sample_type,
            bits_per_sample=self.bits_per_sample,
            bytes_per_sample=self.bytes_per_sample,
            num_channels=self.num_channels, channels=iter(self.channels),
            readonly=self.readonly
        )

    def __str__(self):
        channels = ', '.join([c.name for c in self.channels])

        return (
            'AudioFrame\n'
            f'\tSample Type: {self.sample_type.name}\n'
            f'\tBits Per Sample: {self.bits_per_sample:d}\n'
            f'\tBytes Per Sample: {self.bytes_per_sample:d}\n'
            f'\tNum Channels: {self.num_channels:d}\n'
            f'\tChannels: {channels}\n'
            f'\tReadonly: {str(self.readonly)}\n'
        )


cdef AudioFrame createConstAudioFrame(const VSFrame *constf, const VSAPI *funcs, Core core):
    cdef:
        AudioFrame instance = AudioFrame.__new__(AudioFrame)
        const VSAudioFormat *format = funcs.getAudioFrameFormat(constf)
    instance.ptr = createFramePtr(constf, funcs)
    instance.f = NULL
    instance.funcs = funcs
    instance.core = core
    instance.flags = 0
    instance.sample_type = SampleType(format.sampleType)
    instance.bits_per_sample = format.bitsPerSample
    instance.bytes_per_sample = format.bytesPerSample
    instance.channel_layout = format.channelLayout
    instance.num_channels = format.numChannels
    core.register(instance)
    return instance


cdef AudioFrame createAudioFrame(VSFrame *f, const VSAPI *funcs, Core core):
    cdef:
        AudioFrame instance = AudioFrame.__new__(AudioFrame)
        const VSAudioFormat *format = funcs.getAudioFrameFormat(f)
    instance.ptr = createFramePtr(f, funcs)
    instance.f = f
    instance.funcs = funcs
    instance.core = core
    instance.flags = -1
    instance.sample_type = SampleType(format.sampleType)
    instance.bits_per_sample = format.bitsPerSample
    instance.bytes_per_sample = format.bytesPerSample
    instance.channel_layout = format.channelLayout
    instance.num_channels = format.numChannels
    core.register(instance)
    return instance


@cython.final
@cython.internal
@cython.freelist(16)
cdef class _1dview_contig:
    cdef:
        Py_buffer base
        ssize_t smalltable[1]  # shape

    def __cinit__(self):
        # need Py_buffer.obj to be non-NULL
        PyBuffer_FillInfo(&self.base, None, NULL, 0, True, PyBUF_SIMPLE)

        self.base.ndim = 1
        self.base.shape = &self.smalltable[0]
        self.base.strides = &self.base.itemsize

    def __dealloc__(self):
        PyBuffer_Release(&self.base)  # not handled by Cython

    def __getbuffer__(self, Py_buffer* view, int flags):
        view.obj = self.base.obj
        view.buf = self.base.buf
        view.len = self.base.len
        view.readonly = self.base.readonly
        view.itemsize = self.base.itemsize
        view.format = self.base.format
        view.ndim = self.base.ndim
        view.shape = self.base.shape
        view.strides = self.base.strides
        view.suboffsets = self.base.suboffsets
        view.internal = self.base.internal


@cython.final
@cython.internal
cdef class _audio:

    @staticmethod
    cdef _1dview_contig allocinfo(const VSAudioFormat* format):
        cdef:
            _1dview_contig self

        self = _1dview_contig.__new__(_1dview_contig)
        self.base.itemsize = format.bytesPerSample

        if format.sampleType == stInteger:
            if format.bytesPerSample == 2:
                self.base.format = 'H'
            elif format.bytesPerSample == 4:
                self.base.format = 'I'
        elif format.sampleType == stFloat:
            if format.bytesPerSample == 4:
                self.base.format = 'f'

        return self

    @staticmethod
    cdef void fillinfo(Py_buffer* view, VSFrame* frame, int channel, unsigned* flags, const VSAPI* lib) nogil:
        view.shape[0] = lib.getFrameLength(frame)
        view.len = view.shape[0] * view.itemsize
        view.buf = _frame.getdata(frame, channel, flags, lib)


@cython.final
@cython.internal
@cython.freelist(16)
cdef class HandleFuture:
    cdef object fut

    def __cinit__(self):
        # teardown tracking lives in CallbackData so no environment access is needed here,
        # _env_current() may also legitimately return None on user created threads
        self.fut = Future()
        self.fut.set_running_or_notify_cancel()

    def __call__(self, result, exception):
        if exception is not None:
            self.fut.set_exception(exception)
        else:
            self.fut.set_result(result)


@cython.final
@cython.internal
cdef class _FrameRequest:
    # passed to get_frame_async for a frame of an iteration
    cdef _FrameRequests requests
    cdef int n

    def __call__(self, frame, error):
        self.requests.finished(self.n, frame, error)


@cython.final
@cython.internal
@cython.no_gc_clear
cdef class _FrameRequests:
    """The frames that an iteration has requested and not handed out yet. The requests that are
    running keep it alive, and as it doesn't know the iterator that can go at any time."""
    cdef RawNode node
    # how many requests may run at a time, and how many frames there may be along with those
    cdef int prefetch
    cdef int backlog
    # the frames that are handed out and requested next, and the one the iteration ends before
    cdef int next_frame
    cdef int next_request
    cdef int end
    cdef int running
    cdef bint requesting
    # by frame number, (frame, None) or (None, error)
    cdef dict done
    # locked locks, which are unlocked when something changes
    cdef list waiting

    cdef object _waiter(self):
        # got before looking at what to wait for, so that no change is missed
        waiter = Lock()
        waiter.acquire()
        with cython.critical_section(self):
            self.waiting.append(waiter)
        return waiter

    cdef refill(self):
        # Requests as many frames as there may be. Only one thread at a time does, so that they are
        # requested in order. It looks again after each, and so sees what others change meanwhile.
        cdef int n
        with cython.critical_section(self):
            if self.requesting:
                return
            self.requesting = True
        while True:
            with cython.critical_section(self):
                if self.next_request >= self.end or self.running >= self.prefetch or self.running + len(self.done) >= self.backlog:
                    self.requesting = False
                    return
                n = self.next_request
                self.next_request += 1
                self.running += 1
            request = _FrameRequest.__new__(_FrameRequest)
            (<_FrameRequest>request).requests = self
            (<_FrameRequest>request).n = n
            try:
                self.node.get_frame_async(n, request)
            except BaseException as e:
                # comes up after the frames before it, where an error of the frame itself would
                self.finished(n, None, e)

    cdef finished(self, int n, frame, error):
        with cython.critical_section(self):
            self.running -= 1
            if n < self.end:
                self.done[n] = (frame, error)
                if error is not None:
                    self.end = n + 1
            waiting = self.waiting
            self.waiting = []
        for waiter in waiting:
            waiter.release()
        self.refill()

    cdef tuple take(self):
        # waits for the next one, None when there are no more
        cdef tuple result
        while True:
            waiter = self._waiter()
            with cython.critical_section(self):
                if self.next_frame >= self.end:
                    return None
                result = self.done.pop(self.next_frame, None)
                if result is not None:
                    self.next_frame += 1
            self.refill()
            if result is not None:
                return result
            waiter.acquire()

    cdef stop(self):
        # no more are requested, and nobody takes those that are done or still come
        with cython.critical_section(self):
            self.end = 0
            done = self.done
            self.done = {}
            waiting = self.waiting
            self.waiting = []
        for waiter in waiting:
            waiter.release()

    cdef wait(self):
        # until no request is running
        while True:
            waiter = self._waiter()
            if self.running == 0:
                return
            waiter.acquire()


# What frames() returns. A generator would not do, as its cleanup is the same whether it is closed,
# which waits for the requests that are running, or garbage collected. That may happen anywhere, also
# in a frame callback, which holds up the delivery of all other frames, and so must not wait.
@cython.final
@cython.internal
@cython.no_gc_clear
@cython.auto_pickle(False)  # a copy would share the requests, and end them
cdef class _FrameIterator:
    # None at the end of the iteration
    cdef _FrameRequests requests
    # the frame to close at the next step
    cdef RawFrame previous
    cdef bint close_frames
    cdef bint collect_garbage

    def __iter__(self):
        return self

    def __next__(self):
        cdef _FrameRequests requests
        with cython.critical_section(self):
            requests = self.requests
        if requests is None:
            raise StopIteration
        self._close_previous()
        try:
            result = requests.take()
            if result is None:
                raise StopIteration
            frame, error = result
            if error is not None:
                raise error
        except BaseException:
            # that was the end, whatever it is
            self.close()
            raise
        if self.close_frames:
            with cython.critical_section(self):
                self.previous = frame
        return frame

    def close(self):
        """Ends the iteration. No more frames are requested, and none is being made any longer when
        it returns."""
        cdef _FrameRequests requests
        with cython.critical_section(self):
            requests = self.requests
            self.requests = None
        if requests is None:
            return
        self._close_previous()
        requests.stop()
        requests.wait()
        if self.collect_garbage:
            gc.collect()

    cdef _close_previous(self):
        cdef RawFrame previous
        with cython.critical_section(self):
            previous = self.previous
            self.previous = None
        if previous is not None:
            previous.close()

    def __dealloc__(self):
        if self.requests is not None:
            self.requests.stop()


cdef _FrameIterator createFrameIterator(RawNode node, int prefetch, int backlog, bint close, bint collect_garbage):
    cdef _FrameRequests requests = _FrameRequests.__new__(_FrameRequests)
    requests.node = node
    requests.prefetch = prefetch
    requests.backlog = backlog
    requests.end = node.num_frames
    requests.done = {}
    requests.waiting = []
    cdef _FrameIterator instance = _FrameIterator.__new__(_FrameIterator)
    instance.requests = requests
    instance.close_frames = close
    instance.collect_garbage = collect_garbage
    return instance


@cython.no_gc_clear
cdef class RawNode(object):
    cdef VSNode *node
    cdef const VSAPI *funcs
    # the one it was made with, whose environment invalidates it
    cdef Core core

    cdef object __weakref__

    def __init__(self):
        raise Error('Class cannot be instantiated directly')

    cdef ensure_valid_frame_number(self, int n):
        raise NotImplementedError("Needs to be implemented by subclass.")

    def get_frame(self, int n):
        cdef char errorMsg[4096]
        cdef char *ep = errorMsg
        cdef const VSFrame *f
        self.ensure_valid_frame_number(n)
        cdef EnvironmentData env = self.core.environment()
        cdef EnvironmentData caller_env = _caller_env()

        _admit_frame_request(env, caller_env)
        try:
            with nogil:
                f = self.funcs.getFrame(n, self.node, errorMsg, 4096)

            if f == NULL:
                if (errorMsg[0]):
                    msg_str = ep.decode('utf-8', 'backslashreplace')
                    py_exc = env.retrieve_exception(msg_str) if env is not None else None
                    raise py_exc or Error(msg_str)
                else:
                    raise Error('Internal error - no error given')
            else:
                return createConstFrame(f, self.funcs, self.core)
        finally:
            # only once the wrapper exists: teardown waits for this before it invalidates the
            # node and frees the core the wrapper is built from
            _end_frame_request(env, caller_env)

    def set_output(self, int index = 0):
        raise NotImplementedError

    cdef ensure_valid(self):
        # Only true until other threads can run, which they always can without a GIL. What goes on
        # to use the node has to be a critical section for those builds, as taking the node away is.
        # When others can run with a GIL as well it needs a _CoreCall.
        if self.node == NULL:
            raise Error(f"Use of invalidated {self.__class__.__name__} (the environment has been destroyed).")

    def get_frame_async(self, int n, object cb = None):
        self.ensure_valid()
        if cb is None:
            handle = HandleFuture()

            try:
                self.get_frame_async(n, handle)
            except Exception as e:
                handle.fut.set_exception(e)

            return handle.fut

        cdef CallbackData data = createCallbackData(self.funcs, self, cb)
        Py_INCREF(data)
        with nogil:
            self.funcs.getFrameAsync(n, self.node, frameDoneCallback, <void *>data)


    def frames(self, prefetch=None, backlog=None, close=False, collect_garbage=True):
        self.ensure_valid()
        if prefetch is None or prefetch <= 0:
            prefetch = self.core.num_threads
        if backlog is None or backlog < 0:
            backlog = prefetch * 3
        # more than all frames is the same as all of them
        prefetch = max(int(min(prefetch, self.num_frames)), 1)
        backlog = max(int(min(backlog, self.num_frames)), prefetch)
        return createFrameIterator(self, prefetch, backlog, close, collect_garbage)

    def clear_cache(self):
        self.ensure_valid()
        # Clearing the cache releases the frames it held, which for a GPU node reaches the
        # GPU allocator's mutex exactly as freeing a frame does, so the GIL goes for the reason
        # RawFrame.close gives.
        with _CoreCall(self.core):
            with nogil:
                self.funcs.clearNodeCache(self.node)

    # Inspect API
    cdef bint _inspectable(self):
        # an invalidated node can't be asked and falls back to identity semantics
        if self.node == NULL:
            return False
        if self.funcs.getAPIVersion() != VAPOURSYNTH_API_VERSION:
            return False
        return bool(self.core.creationFlags & ccfEnableGraphInspection)

    def is_inspectable(self, version=None):
        if version != 0:
            return False
        return self._inspectable()

    @property
    @cython.critical_section
    def node_name(self):
        self.ensure_valid()
        return self.funcs.getNodeName(self.node).decode("utf-8")

    @property
    @cython.critical_section
    def timings(self):
        self.ensure_valid()
        return self.funcs.getNodeProcessingTime(self.node, False)

    @timings.setter
    @cython.critical_section
    def timings(self, bint value):
        self.ensure_valid()
        if value != 0:
            raise ValueError("You can only set timings to 0, to reset its counter!")
        self.funcs.getNodeProcessingTime(self.node, True)

    @property
    @cython.critical_section
    def mode(self):
        self.ensure_valid()
        # before FilterMode is looked up, which may let other threads in
        cdef int mode = self.funcs.getNodeFilterMode(self.node)
        return FilterMode(mode)

    @property
    def dependencies(self):
        self.ensure_valid()
        # other threads get to run while the wrappers are made
        with _CoreCall(self.core):
            return tuple([
                createNode(self.funcs.addNodeRef(self.funcs.getNodeDependency(self.node, idx).source), self.funcs, self.core)
                for idx in range(self.funcs.getNumNodeDependencies(self.node))
            ])

    @property
    @cython.critical_section
    def _name(self):
        if not self._inspectable():
            raise Error("This node is not inspectable.")

        return self.funcs.getNodeCreationFunctionName(self.node, 0).decode("utf-8")

    @property
    @cython.critical_section
    def _plugin_id(self):
        if not self._inspectable():
            raise Error("This node is not inspectable.")

        return self.funcs.getNodeCreationPluginID(self.node, 0).decode("utf-8")

    @property
    @cython.critical_section
    def _plugin_ns(self):
        if not self._inspectable():
            raise Error("This node is not inspectable.")

        return self.funcs.getNodeCreationPluginNS(self.node, 0).decode("utf-8")

    @property
    def _inputs(self):
        if not self._inspectable():
            raise Error("This node is not inspectable.")

        # as for dependencies
        with _CoreCall(self.core):
            return mapToDict(self.funcs.getNodeCreationFunctionArguments(self.node, 0), False, self.core)

    def __add__(self, other):
        raise NotImplementedError

    def __mul__(self, other):
        raise NotImplementedError

    def __getattr__(self, str name):
        raise NotImplementedError

    def __getitem__(self, val):
        raise NotImplementedError

    def __len__(self):
        raise NotImplementedError

    def __eq__(self, other):
        if other is self:
            return True
        if not self._inspectable():
            # This makes __eq__ only check for being the same,
            # when introspection is enabled.
            return False

        if not isinstance(other, RawNode):
            return False
        else:
            return self.node == (<RawNode>other).node

    def __hash__(self):
        if not self._inspectable():
            # Since nodes are immutable, this is valid:
            return hash(id(self))
        else:
            return hash(int(<uintptr_t>self.node))

    def __dealloc__(self):
        # Freeing a node clears its cache (the GPU allocator's mutex, as for a frame) and runs the
        # filter's free callback (plugin locks, see Func.__dealloc__; a GPU filter drains its exec
        # pool). None of that belongs under the GIL.
        cdef VSNode *n = self.node
        cdef const VSAPI *funcs = self.funcs
        if self.core is not None:
            self.core.unregister(<uintptr_t><void *>self)
        self.node = NULL
        if funcs != NULL and n != NULL:
            with nogil:
                funcs.freeNode(n)


cdef class TiledPlan(object):
    """What VideoNode.tiled_plan reports: the filters a frame of a tiled filter is computed
    together with, and why the frames of the others are requested instead."""
    cdef readonly VideoNode node
    cdef readonly int frame
    cdef readonly tuple nodes
    cdef readonly tuple externals
    cdef readonly tuple planes
    # the nodes' pointers, which identify them whatever objects wrap them
    cdef frozenset _fused
    cdef tuple _external_ptrs

    def __init__(self):
        raise Error('Class cannot be instantiated directly')

    # The pointers say nothing once the environment is gone, new nodes can have them. All nodes of
    # the plan go together with the planned one.
    def __contains__(self, other):
        return self.node.node != NULL and isinstance(other, RawNode) and <uintptr_t>(<RawNode>other).node in self._fused

    def reason(self, RawNode node not None, frame=None):
        """Why a frame of node, or frame `frame` of it, is requested instead of computed in the
        tree, None when none is."""
        cdef uintptr_t ptr = <uintptr_t>node.node
        if self.node.node == NULL:
            return None
        for external_ptr, (_, external_frame, why) in zip(self._external_ptrs, self.externals):
            if external_ptr == ptr and (frame is None or external_frame == frame):
                return why
        return None

    def __str__(self):
        lines = [f'Tiled plan for frame {self.frame} of {self.node.node_name}']
        for node, frame, props_only in self.nodes:
            lines.append(f'\tcomputes {node.node_name} frame {frame}' + (', properties only' if props_only else ''))
        for node, frame, reason in self.externals:
            lines.append(f'\trequests {node.node_name} frame {frame}: {reason}')
        for plane, (band, ring_bytes) in enumerate(self.planes):
            if band > 0:
                lines.append(f'\tplane {plane}: {band} rows at a time, {ring_bytes} bytes of rings')
            elif band < 0:
                lines.append(f'\tplane {plane}: the whole plane at once, at the size of each frame')
            else:
                lines.append(f'\tplane {plane}: shared with a requested frame')
        return '\n'.join(lines) + '\n'

cdef TiledPlan createTiledPlan(VSMap *m, VideoNode root, int n):
    cdef const VSAPI *funcs = root.funcs
    cdef TiledPlan plan = TiledPlan.__new__(TiledPlan)
    cdef int i
    cdef VSNode *ptr
    nodes = []
    fused = []
    externals = []
    external_ptrs = []
    planes = []
    try:
        for i in range(funcs.mapNumElements(m, b'nodes')):
            ptr = funcs.mapGetNode(m, b'nodes', i, NULL)
            fused.append(<uintptr_t>ptr)
            nodes.append((createNode(ptr, funcs, root.core), funcs.mapGetInt(m, b'frames', i, NULL), bool(funcs.mapGetInt(m, b'props_only', i, NULL))))
        for i in range(funcs.mapNumElements(m, b'externals')):
            ptr = funcs.mapGetNode(m, b'externals', i, NULL)
            external_ptrs.append(<uintptr_t>ptr)
            externals.append((createNode(ptr, funcs, root.core), funcs.mapGetInt(m, b'external_frames', i, NULL), funcs.mapGetData(m, b'reasons', i, NULL).decode('utf-8')))
        for i in range(funcs.mapNumElements(m, b'bands')):
            planes.append((funcs.mapGetInt(m, b'bands', i, NULL), funcs.mapGetInt(m, b'ring_bytes', i, NULL)))
    finally:
        funcs.freeMap(m)
    plan.node = root
    plan.frame = n
    plan.nodes = tuple(nodes)
    plan.externals = tuple(externals)
    plan.planes = tuple(planes)
    plan._fused = frozenset(fused)
    plan._external_ptrs = tuple(external_ptrs)
    return plan


cdef class VideoNode(RawNode):
    cdef const VSVideoInfo *vi
    cdef readonly VideoFormat format
    cdef readonly int width
    cdef readonly int height
    cdef readonly int num_frames
    cdef readonly int64_t fps_num
    cdef readonly int64_t fps_den
    cdef readonly object fps

    def __init__(self):
        raise Error('Class cannot be instantiated directly')

    def __getattr__(self, name):
        if name.startswith('__') and name.endswith('__'):
            raise AttributeError(name)
        if self.node == NULL:
            raise AttributeError(f'Use of invalidated {self.__class__.__name__} (the environment has been destroyed).')
        try:
            obj = self.core.__getattr__(name)
            if isinstance(obj, Plugin):
                (<Plugin>obj).injected_arg = self
            return obj
        except AttributeError:
            raise AttributeError(f'There is no attribute or namespace named {name}. Did you mistype a plugin namespace or forget to install a plugin?') from None

    cdef ensure_valid_frame_number(self, int n):
        self.ensure_valid()
        if n < 0:
            raise ValueError('Requesting negative frame numbers not allowed')
        if (self.num_frames > 0) and (n >= self.num_frames):
            raise ValueError('Requesting frame number is beyond the last frame')

    @property
    @cython.critical_section
    def gpu_resident(self):
        """Whether this node's frames live on the GPU, i.e. whether its filter was created with ffGPUOutput."""
        self.ensure_valid()
        return bool(self.funcs.getNodeResidency(self.node) == nrGPU)

    def tiled_plan(self, int n = 0):
        """Which filters frame n of this tiled filter would be computed together with, and why
        the frames of the others would be requested instead, as a TiledPlan; None when this is
        no tiled filter. Computes and requests nothing."""
        self.ensure_valid_frame_number(n)
        if self.funcs.getAPIVersion() != VAPOURSYNTH_API_VERSION:
            raise Error('tiled_plan needs the core the module was built for')
        cdef VSMap *m
        cdef EnvironmentData env = self.core.environment()
        cdef EnvironmentData caller_env = _caller_env()
        # makes environment teardown wait for this call or refuse it, as for a frame request,
        # since it would free the node while the GIL is released
        _admit_frame_request(env, caller_env)
        try:
            with nogil:
                m = self.funcs.getTiledPlan(self.node, n)
            if m == NULL:
                return None
            return createTiledPlan(m, self, n)
        finally:
            _end_frame_request(env, caller_env)

    @property
    def unit_members(self):
        """The filters that computed rows together with this tiled filter in its frames while
        filter timing was on, whose time its timings count as its own, as (node, frames) tuples in
        the order they first did: frames is in how many of its frames each did. Reset along with
        timings."""
        self.ensure_valid()
        if self.funcs.getAPIVersion() != VAPOURSYNTH_API_VERSION:
            raise Error('unit_members needs the core the module was built for')
        cdef VSMap *m
        cdef int i
        cdef EnvironmentData env = self.core.environment()
        cdef EnvironmentData caller_env = _caller_env()
        members = []
        # admitted for the reason tiled_plan gives
        _admit_frame_request(env, caller_env)
        try:
            with nogil:
                m = self.funcs.getNodeUnitMembers(self.node)
            try:
                for i in range(self.funcs.mapNumElements(m, b'nodes')):
                    members.append((createNode(self.funcs.mapGetNode(m, b'nodes', i, NULL), self.funcs, self.core), self.funcs.mapGetInt(m, b'frames', i, NULL)))
            finally:
                self.funcs.freeMap(m)
        finally:
            _end_frame_request(env, caller_env)
        return tuple(members)

    def set_output(self, int index = 0, VideoNode alpha = None, int alt_output = 0):
        self.ensure_valid()
        if alpha is not None and self.gpu_resident != alpha.gpu_resident:
            raise Error('Alpha clip must have the same residency as the main video; insert GPUUpload or GPUDownload to make them match')
        if alpha is not None:
            if (self.width != alpha.width) or (self.height != alpha.height):
                raise Error('Alpha clip dimensions must match the main video')
            if (self.num_frames != alpha.num_frames):
                raise Error('Alpha clip length must match the main video')
            if (self.format.color_family != cfUndefined) and (alpha.format.color_family != cfUndefined):
                if (alpha.format.color_family != cfGray) or (alpha.format.sample_type != self.format.sample_type) or (alpha.format.bits_per_sample != self.format.bits_per_sample):
                    raise Error('Alpha clip format must match the main video')
            elif (self.format.color_family != cfUndefined) or (alpha.format.color_family != cfUndefined):
                raise Error('Format must be either known or unknown for both alpha and main clip')

        _get_output_dict("set_output")[index] = VideoOutputTuple(self, alpha, alt_output)

    def output(self, object fileobj not None, bint y4m = False, object progress_update = None, int prefetch = 0, int backlog = -1):
        self.ensure_valid()
        if self.gpu_resident:
            self.core.log_message(mtInformation, "GPUDownload automatically inserted for output")
            self.core.std.GPUDownload(clip=self).output(fileobj, y4m, progress_update, prefetch, backlog)
            return
        if (fileobj is sys.stdout or fileobj is sys.stderr):
            # If you are embedded in a vsscript-application, don't allow outputting to stdout/stderr.
            # This is the responsibility of the application, which does know better where to output it.
            if not isinstance(get_policy(), StandaloneEnvironmentPolicy):
                raise ValueError("In this context, use set_output() instead.")

            if hasattr(fileobj, "buffer"):
                fileobj = fileobj.buffer

        if progress_update is not None:
            if not callable(progress_update):
                raise TypeError("progress_update must be a callable")
            progress_update(0, self.num_frames)

        if self.format is None or self.width == 0 or self.height == 0:
            raise ValueError("Cannot output clips with variable format or size")

        if y4m:
            if self.format.color_family == cfGray:
                y4mformat = "mono"
                if self.format.bits_per_sample > 8:
                    y4mformat += str(self.format.bits_per_sample)
            elif self.format.color_family == cfYUV:
                if (self.format.subsampling_w, self.format.subsampling_h) == (1, 1):
                    y4mformat = "420"
                elif (self.format.subsampling_w, self.format.subsampling_h) == (1, 0):
                    y4mformat = "422"
                elif (self.format.subsampling_w, self.format.subsampling_h) == (0, 0):
                    y4mformat = "444"
                elif (self.format.subsampling_w, self.format.subsampling_h) == (2, 2):
                    y4mformat = "410"
                elif (self.format.subsampling_w, self.format.subsampling_h) == (2, 0):
                    y4mformat = "411"
                elif (self.format.subsampling_w, self.format.subsampling_h) == (0, 1):
                    y4mformat = "440"
                else:
                    raise NotImplementedError("Unsupported subsampling for Y4M")

                if self.format.bits_per_sample > 8:
                    y4mformat += f"p{self.format.bits_per_sample}"
            else:
                raise ValueError("Can only use GRAY and YUV for Y4M-Streams")

            data = (
                f"YUV4MPEG2 C{y4mformat} W{self.width} H{self.height} F{self.fps_num}:{self.fps_den} "
                f"Ip A0:0 XLENGTH={self.num_frames}\n"
            )
            writeAll(fileobj, data.encode("ascii"))

        write = functools.partial(writeAll, fileobj)
        total = self.num_frames
        # before the buffer, as the environment may be gone by now; it requests nothing yet
        frame_gen = self.frames(prefetch, backlog, close=True)

        cdef:
            const VSAPI *lib = self.funcs
            const VSVideoFormat *fi
            uint8_t *buffer = NULL
            size_t buffer_size = <size_t>0
            ptrdiff_t stride
            const uint8_t *readPtr
            size_t rowSize
            int height
            int p
            const VSFrame *constf
            FramePtr held

        # Pre-allocate buffer for packing
        buffer_size = <size_t>(self.width * self.height * self.format.bytes_per_sample)
        buffer = <uint8_t *>malloc(buffer_size)
        if not buffer:
            raise Error("Failed to allocate memory for output buffer")

        # closed explicitly: when an exception from the writer or the progress callback gets out
        # of here, no frame is being made any longer
        try:
            for idx, frame in enumerate(frame_gen):
                if y4m:
                    write(b"FRAME\n")

                # the packing buffer is sized from the clip's declared format, so every
                # frame written through it has to match, the alpha included
                if frame.width != self.width or frame.height != self.height or frame.format.id != self.format.id:
                    raise Error(f'Frame {idx} does not have the dimensions and format the clip declares')

                # its planes are read between writes, during which other threads run
                held = (<VideoFrame>frame)._hold()
                constf = held.f
                fi = lib.getVideoFrameFormat(constf)
                for p in range(fi.numPlanes):
                    stride = lib.getStride(constf, p)
                    readPtr = lib.getReadPtr(constf, p)
                    rowSize = <size_t>lib.getFrameWidth(constf, p) * fi.bytesPerSample
                    height = lib.getFrameHeight(constf, p)

                    if stride == <ptrdiff_t>rowSize:
                        write(PyMemoryView_FromMemory(<char *>readPtr, rowSize * height, PyBUF_READ))
                    else:
                        with nogil:
                            bitblt(buffer, rowSize, readPtr, stride, rowSize, height)
                        write(PyMemoryView_FromMemory(<char *>buffer, rowSize * height, PyBUF_READ))

                alpha = frame.props.get("_Alpha")
                if alpha is not None:
                    if y4m:
                        raise ValueError("Can only apply y4m headers to clips without alpha")
                    if not isinstance(alpha, VideoFrame):
                        raise ValueError(f'The _Alpha property of frame {idx} must hold a single video frame')
                    if alpha.gpu_resident:
                        raise ValueError(f'The _Alpha frame of frame {idx} is GPU resident, pass the alpha clip through std.GPUDownload before attaching it')
                    if alpha.width != frame.width or alpha.height != frame.height or alpha.format.bits_per_sample != frame.format.bits_per_sample:
                        raise ValueError(f'The _Alpha frame of frame {idx} must have the same dimensions and bit depth as the frame')

                    held = (<VideoFrame>alpha)._hold()
                    constf = held.f
                    fi = lib.getVideoFrameFormat(constf)
                    for p in range(fi.numPlanes):
                        stride = lib.getStride(constf, p)
                        readPtr = lib.getReadPtr(constf, p)
                        rowSize = <size_t>lib.getFrameWidth(constf, p) * fi.bytesPerSample
                        height = lib.getFrameHeight(constf, p)

                        if stride == <ptrdiff_t>rowSize:
                            write(PyMemoryView_FromMemory(<char *>readPtr, rowSize * height, PyBUF_READ))
                        else:
                            with nogil:
                                bitblt(buffer, rowSize, readPtr, stride, rowSize, height)
                            write(PyMemoryView_FromMemory(<char *>buffer, rowSize * height, PyBUF_READ))

                    alpha.close()

                if progress_update is not None:
                    progress_update(idx + 1, total)
        finally:
            frame_gen.close()
            free(buffer)

        if hasattr(fileobj, "flush"):
            fileobj.flush()

    def __add__(self, other):
        if not isinstance(self, VideoNode) or not isinstance(other, VideoNode):
            return NotImplemented
        return (<VideoNode>self).core.std.Splice(clips=[self, other])

    def __mul__(self, other):
        if isinstance(self, VideoNode):
            node = self
            val = other
        else:
            node = other
            val = self

        if not isinstance(val, int):
            raise TypeError('Clips may only be repeated by integer factors')
        if val <= 0:
            raise ValueError('Loop count must be one or bigger')
        return (<VideoNode>node).core.std.Loop(clip=node, times=val)

    def __getitem__(self, val):
        if isinstance(val, slice):
            if val.step is not None and val.step == 0:
                raise ValueError('Slice step cannot be zero')

            frames = range(self.num_frames)[val]
            if not frames:
                raise Error('The slice has no frames, a clip must have at least one')
            backwards = frames.step < 0
            if backwards:
                frames = frames[::-1]

            ret = self
            first = frames.start
            if frames.step != 1:
                # Its offset skips the frames before the first one, up to a cycle of them, so that
                # most slices need no Trim. SelectEvery also comes before a Trim that is needed, as
                # the core looks for it right after DoubleWeave (see "Tiled filters" in the docs).
                ret = self.core.std.SelectEvery(clip=ret, cycle=frames.step, offsets=[first % frames.step])
                first //= frames.step
            # returns the clip itself when all of its frames are kept
            ret = self.core.std.Trim(clip=ret, first=first, length=len(frames))
            if backwards:
                ret = self.core.std.Reverse(clip=ret)
            return ret
        elif isinstance(val, int):
            if val < 0:
                n = self.num_frames + val
            else:
                n = val
            if n < 0 or (self.num_frames > 0 and n >= self.num_frames):
                raise IndexError('List index out of bounds')
            return self.core.std.Trim(clip=self, first=n, length=1)
        else:
            raise TypeError("index must be int or slice")

    def __dir__(self):
        if self.node == NULL:
            return super(VideoNode, self).__dir__()
        plugins = []
        for plugin in self.core.plugins():
            if (<Plugin>plugin).is_video_injectable():
                plugins.append(plugin.namespace)
        return super(VideoNode, self).__dir__() + plugins

    def __len__(self):
        return self.num_frames

    def __repr__(self):
        d = 'dynamic'
        width, height = (self.width, self.height) if self.width and self.height else (d, d)

        return _construct_repr(
            self, format=self.format or d, width=width, height=height, num_frames=self.num_frames, fps=self.fps or d
        )

    def __str__(self):
        d = 'dynamic'
        format = self.format.name if self.format else d
        width, height = (self.width, self.height) if self.width and self.height else (d, d)

        return (
            'VideoNode\n'
            f'\tFormat: {format}\n'
            f'\tWidth: {width}\n'
            f'\tHeight: {height}\n'
            f'\tNum Frames: {self.num_frames:d}\n'
            f'\tFPS: {self.fps or d}\n'
        )

cdef VideoNode createVideoNode(VSNode *node, const VSAPI *funcs, Core core):
    cdef VideoNode instance = VideoNode.__new__(VideoNode)
    instance.core = core
    instance.node = node
    instance.funcs = funcs
    instance.vi = funcs.getVideoInfo(node)
    instance.format = createVideoFormat(&instance.vi.format, funcs, core.core)
    instance.width = instance.vi.width
    instance.height = instance.vi.height
    instance.num_frames = instance.vi.numFrames
    instance.fps_num = <int64_t>instance.vi.fpsNum
    instance.fps_den = <int64_t>instance.vi.fpsDen
    if instance.vi.fpsDen:
        instance.fps = Fraction(
            <int64_t> instance.vi.fpsNum, <int64_t> instance.vi.fpsDen)
    else:
        instance.fps = Fraction(0, 1)

    core.register(instance)
    return instance

cdef class AudioNode(RawNode):
    cdef const VSAudioInfo *ai
    cdef readonly object sample_type
    cdef readonly int bits_per_sample
    cdef readonly int bytes_per_sample
    cdef readonly uint64_t channel_layout
    cdef readonly int num_channels
    cdef readonly int sample_rate
    cdef readonly int64_t num_samples
    cdef readonly int num_frames

    def __init__(self):
        raise Error('Class cannot be instantiated directly')

    def __getattr__(self, name):
        if name.startswith('__') and name.endswith('__'):
            raise AttributeError(name)
        if self.node == NULL:
            raise AttributeError(f'Use of invalidated {self.__class__.__name__} (the environment has been destroyed).')
        try:
            obj = self.core.__getattr__(name)
            if isinstance(obj, Plugin):
                (<Plugin>obj).injected_arg = self
            return obj
        except AttributeError:
            raise AttributeError(f'There is no attribute or namespace named {name}. Did you mistype a plugin namespace or forget to install a plugin?') from None

    cdef ensure_valid_frame_number(self, int n):
        self.ensure_valid()
        if n < 0:
            raise ValueError('Requesting negative frame numbers not allowed')
        if (self.num_frames > 0) and (n >= self.num_frames):
            raise ValueError('Requesting frame number is beyond the last frame')

    def output(self, object fileobj not None, bint wav = False, bint w64 = False, object progress_update = None, int prefetch = 0, int backlog = -1):
        self.ensure_valid()
        if (fileobj is sys.stdout or fileobj is sys.stderr):
            # If you are embedded in a vsscript-application, don't allow outputting to stdout/stderr.
            # This is the responsibility of the application, which does know better where to output it.
            if not isinstance(get_policy(), StandaloneEnvironmentPolicy):
                raise ValueError("In this context, use set_output() instead.")

            if hasattr(fileobj, "buffer"):
                fileobj = fileobj.buffer

        if wav and w64:
            raise ValueError("Only one header type can be selected.")

        cdef:
            WaveHeader whdr
            Wave64Header w64hdr

            size_t bytes_per_output_sample = (self.bits_per_sample + 7) // 8
            # VapourSynth audio frames contain at most VS_AUDIO_FRAME_SAMPLES samples
            size_t buffer_size = VS_AUDIO_FRAME_SAMPLES * self.num_channels * bytes_per_output_sample

            uint8_t *interleave_buffer = NULL
            const uint8_t **src_ptrs = NULL
            uint8_t *new_buffer

            void (*pack_func)(const uint8_t *const *const, uint8_t *, size_t, size_t) noexcept nogil

            AudioFrame af
            FramePtr held
            int num_samples_in_frame
            size_t required_size

        if bytes_per_output_sample == 2:
            pack_func = PackChannels16to16le
        elif bytes_per_output_sample == 3:
            pack_func = PackChannels32to24le
        elif bytes_per_output_sample == 4:
            pack_func = PackChannels32to32le
        else:
            raise Error(f"Unsupported bit depth for output: {self.bits_per_sample}")

        write = functools.partial(writeAll, fileobj)
        # before the buffers, as in VideoNode.output
        frame_gen = self.frames(prefetch, backlog, close=True)

        interleave_buffer = <uint8_t *>malloc(buffer_size)
        if not interleave_buffer:
            raise Error("Failed to allocate interleave buffer")

        src_ptrs = <const uint8_t **>malloc(self.num_channels * sizeof(uint8_t *))
        if not src_ptrs:
            free(interleave_buffer)
            raise Error("Failed to allocate source pointers array")

        # closed explicitly for the same reason as in VideoNode.output
        try:
            if progress_update is not None:
                progress_update(0, self.num_frames)

            if w64:
                if not CreateWave64Header(
                    w64hdr,
                    self.sample_type == SampleType.FLOAT,
                    self.bits_per_sample,
                    self.sample_rate,
                    self.channel_layout,
                    self.num_samples,
                ):
                    raise Error("Failed to create WAVE64 header")
                write((<char *>&w64hdr)[:sizeof(Wave64Header)])
            elif wav:
                if not CreateWaveHeader(
                    whdr,
                    self.sample_type == SampleType.FLOAT,
                    self.bits_per_sample,
                    self.sample_rate,
                    self.channel_layout,
                    self.num_samples,
                ):
                    raise Error("Failed to create WAV header")
                write((<char *>&whdr)[:sizeof(WaveHeader)])

            for idx, frame in enumerate(frame_gen):
                af = <AudioFrame>frame
                held = af._hold()
                num_samples_in_frame = af.funcs.getFrameLength(held.f)
                required_size = <size_t>num_samples_in_frame * self.num_channels * bytes_per_output_sample

                if required_size > buffer_size:
                    new_buffer = <uint8_t *>realloc(interleave_buffer, required_size)

                    if not new_buffer:
                        raise Error("Failed to reallocate interleave buffer")

                    interleave_buffer = new_buffer
                    buffer_size = required_size

                with nogil:
                    for c in range(self.num_channels):
                        src_ptrs[c] = af.funcs.getReadPtr(held.f, c)

                    pack_func(src_ptrs, interleave_buffer, num_samples_in_frame, self.num_channels)

                write((<char *>interleave_buffer)[:required_size])

                if progress_update is not None:
                    progress_update(idx + 1, self.num_frames)
        finally:
            frame_gen.close()
            free(src_ptrs)
            free(interleave_buffer)

        if hasattr(fileobj, "flush"):
            fileobj.flush()

    def set_output(self, int index = 0):
        self.ensure_valid()
        _get_output_dict("set_output")[index] = self

    @property
    def channels(self):
        return ChannelLayout(self.channel_layout)

    def __add__(self, other):
        if not isinstance(self, AudioNode) or not isinstance(other, AudioNode):
            return NotImplemented
        return (<AudioNode>self).core.std.AudioSplice(clips=[self, other])

    def __mul__(self, other):
        if isinstance(self, AudioNode):
            node = self
            val = other
        else:
            node = other
            val = self

        if not isinstance(val, int):
            raise TypeError('Clips may only be repeated by integer factors')
        if val <= 0:
            raise ValueError('Loop count must be one or bigger')
        return (<AudioNode>node).core.std.AudioLoop(clip=node, times=val)

    def __getitem__(self, val):
        if isinstance(val, slice):
            if val.step is not None and val.step == 0:
                raise ValueError('Slice step cannot be zero')
            if val.step is not None and abs(val.step) != 1:
                raise ValueError('Slice step must be 1')

            indices = val.indices(self.num_samples)

            step = indices[2]

            if step > 0:
                start = indices[0]
                stop = indices[1]
            else:
                start = indices[1]
                stop = indices[0]

            ret = self

            if step > 0 and stop is not None:
                stop -= 1
            if step < 0 and start is not None:
                start += 1

            if start is not None and stop is not None:
                ret = self.core.std.AudioTrim(clip=ret, first=start, last=stop)
            elif start is not None:
                ret = self.core.std.AudioTrim(clip=ret, first=start)
            elif stop is not None:
                ret = self.core.std.AudioTrim(clip=ret, last=stop)

            if step < 0:
                ret = self.core.std.AudioReverse(clip=ret)

            return ret
        elif isinstance(val, int):
            if val < 0:
                n = self.num_samples + val
            else:
                n = val
            if n < 0 or (self.num_samples > 0 and n >= self.num_samples):
                raise IndexError('List index out of bounds')
            return self.core.std.AudioTrim(clip=self, first=n, length=1)
        else:
            raise TypeError("index must be int or slice")

    def __dir__(self):
        if self.node == NULL:
            return super(AudioNode, self).__dir__()
        plugins = []
        for plugin in self.core.plugins():
            if (<Plugin>plugin).is_audio_injectable():
                plugins.append(plugin.namespace)
        return super(AudioNode, self).__dir__() + plugins

    def __len__(self):
        return self.num_samples

    def __repr__(self):
        return _construct_repr(
            self, sample_type=self.sample_type,
            bits_per_sample=self.bits_per_sample,
            bytes_per_sample=self.bytes_per_sample,
            num_channels=self.num_channels,
            channels=iter(self.channels), sample_rate=self.sample_rate,
            num_samples=self.num_samples

        )

    def __str__(self):
        channels = ', '.join([c.name for c in self.channels])

        return (
            'AudioNode\n'
            f'\tSample Type: {self.sample_type.name}\n'
            f'\tBits Per Sample: {self.bits_per_sample:d}\n'
            f'\tBytes Per Sample: {self.bytes_per_sample:d}\n'
            f'\tNum Channels: {self.num_channels:d}\n'
            f'\tChannels: {channels}\n'
            f'\tSample Rate: {self.sample_rate:d}\n'
            f'\tNum Samples: {self.num_samples:d}\n'
        )

cdef AudioNode createAudioNode(VSNode *node, const VSAPI *funcs, Core core):
    cdef AudioNode instance = AudioNode.__new__(AudioNode)
    instance.core = core
    instance.node = node
    instance.funcs = funcs
    instance.ai = funcs.getAudioInfo(node)
    instance.sample_rate = instance.ai.sampleRate
    instance.num_samples = instance.ai.numSamples
    instance.num_frames = instance.ai.numFrames
    instance.sample_type = SampleType(instance.ai.format.sampleType)
    instance.bits_per_sample = instance.ai.format.bitsPerSample
    instance.bytes_per_sample = instance.ai.format.bytesPerSample
    instance.channel_layout = instance.ai.format.channelLayout
    instance.num_channels = instance.ai.format.numChannels

    core.register(instance)
    return instance

cdef class LogHandle(object):
    cdef VSLogHandle *handle
    cdef object handler_func

    def __init__(self):
        raise Error('Class cannot be instantiated directly')

cdef LogHandle createLogHandle(object handler_func):
    cdef LogHandle instance = LogHandle.__new__(LogHandle)
    instance.handler_func = handler_func
    instance.handle = NULL
    return instance

cdef void __stdcall log_handler_wrapper(int msgType, const char *msg, void *userData) noexcept nogil:
    if not _enter_python_callback():
        _log_while_finalizing(msgType, msg)
        return
    with gil:
        _call_log_handler((<LogHandle>userData).handler_func, msgType, msg)
        _leave_python_callback()

cdef void __stdcall log_handler_free(void *userData) noexcept nogil:
    if not _enter_python_callback():
        return
    with gil:
        try:
            # the core freed the record, so a later remove_log_handler must not look for its
            # address, which a newly added handler may reuse
            (<LogHandle>userData).handle = NULL
            Py_DECREF(<LogHandle>userData)
        finally:
            _leave_python_callback()


cdef class CoreTimings(object):
    cdef Core core

    cdef object __weakref__

    def __init__(self):
        raise Error('Class cannot be instantiated directly')

    @property
    def enabled(self):
        with cython.critical_section(self.core):
            self.core.ensure_valid()
            return bool(self.core.funcs.getCoreNodeTiming(self.core.core))

    @enabled.setter
    def enabled(self, bint enabled):
        with cython.critical_section(self.core):
            self.core.ensure_valid()
            self.core.funcs.setCoreNodeTiming(self.core.core, enabled)

    @property
    def freed_nodes(self):
        with cython.critical_section(self.core):
            self.core.ensure_valid()
            return self.core.funcs.getFreedNodeProcessingTime(self.core.core, False)

    @freed_nodes.setter
    def freed_nodes(self, bint value):
        with cython.critical_section(self.core):
            self.core.ensure_valid()
            if value != 0:
                raise ValueError("You can only set freed_nodes to 0, to reset its counter!")
            self.core.funcs.getFreedNodeProcessingTime(self.core.core, True)

    def __repr__(self):
        return _construct_repr(
            self, enabled=self.enabled, freed_nodes=self.freed_nodes
        )

    def __str__(self):
        return (
            'CoreTimings\n'
            f'\tEnabled: {self.enabled}\n'
            f'\tFreed Nodes Time: {self.freed_nodes}\n'
        )

cdef CoreTimings createCoreTimings(Core core):
    cdef CoreTimings instance = CoreTimings.__new__(CoreTimings)
    instance.core = core

    return instance


@cython.final
cdef class _CoreCall(object):
    """Held around everything that uses a core or one of its nodes while other threads can run,
    since teardown on one of them would free both. Core.close waits for the ones in progress and
    lets no more begin."""
    cdef Core core

    def __init__(self, Core core not None):
        self.core = core

    def __enter__(self):
        if not self.core.calls.enter():
            raise Error("Use of invalidated Core (the environment is being destroyed).")

    def __exit__(self, *exc_info):
        self.core.calls.leave()


cdef class Core(object):
    cdef int creationFlags
    cdef VSCore *core
    cdef const VSAPI *funcs
    # weak reference to the environment it is the core of
    cdef object owner_env

    # the calls in progress, see _CoreCall
    cdef _Gate calls
    # the thread that called close, 0 before that
    cdef uint64_t closing_thread

    # Weak references to the nodes and frames made with it, which its environment's teardown
    # invalidates. By id, as with graph inspection on all wrappers of a filter compare equal. None
    # once the teardown has got them.
    cdef dict made

    cdef readonly object timings

    cdef object __weakref__

    def __cinit__(self):
        self.calls = _Gate()
        self.made = {}

    def __init__(self):
        raise Error('Class cannot be instantiated directly')

    cdef close(self, pending):
        # see _Gate.close
        self.closing_thread = get_ident()
        return self.calls.close(pending)

    cdef EnvironmentData environment(self):
        # None when it was collected without being destroyed, after which nothing invalidates the core
        cdef EnvironmentData env = self.owner_env()
        if env is None:
            self.ensure_valid()
        return env

    cdef register(self, made):
        # Everything new has to go through here, what the teardown doesn't get to know would be left
        # with a core that is gone.
        cdef dict known
        ref = weakref.ref(made)
        with cython.critical_section(self):
            known = self.made
            if known is not None:
                known[<uintptr_t><void *>made] = ref
        if known is None:
            raise Error(f"No new {'nodes' if isinstance(made, RawNode) else 'frames'} can be created, the environment is being or has been destroyed.")

    @cython.critical_section
    cdef void unregister(self, uintptr_t made_id) noexcept:
        cdef dict known = self.made
        if known is not None:
            known.pop(made_id, None)

    cdef list take_made(self):
        cdef dict known
        with cython.critical_section(self):
            known = self.made
            self.made = None
        result = []
        for ref in list(known.values()) if known is not None else ():
            wrapper = ref()
            if wrapper is not None:
                result.append(wrapper)
        return result

    def __dealloc__(self):
        if self.funcs and self.core != NULL:
            with nogil:
                self.funcs.freeCore(self.core)

    cdef ensure_valid(self):
        # see RawNode.ensure_valid
        if self.core == NULL:
            raise Error("Use of invalidated Core (the environment has been destroyed).")

    @property
    @cython.critical_section
    def num_threads(self):
        self.ensure_valid()
        cdef VSCoreInfo2 v
        self.funcs.getCoreInfo2(self.core, &v)
        return v.numThreads

    @num_threads.setter
    @cython.critical_section
    def num_threads(self, int value):
        self.ensure_valid()
        self.funcs.setThreadCount(value, self.core)

    @property
    @cython.critical_section
    def max_cache_size(self):
        self.ensure_valid()
        cdef VSCoreInfo2 v
        self.funcs.getCoreInfo2(self.core, &v)
        cdef int64_t current_size = <int64_t>v.maxFramebufferSize
        current_size = (current_size + 1024 * 1024 - 1) // <int64_t>(1024 * 1024)
        return current_size

    @max_cache_size.setter
    @cython.critical_section
    def max_cache_size(self, int mb):
        self.ensure_valid()
        if mb <= 0:
            raise ValueError("Maximum cache size must be a positive number")
        cdef int64_t new_size = mb
        new_size = new_size * 1024 * 1024
        self.funcs.setMaxCacheSize(new_size, self.core)

    @property
    @cython.critical_section
    def used_cache_size(self):
        self.ensure_valid()
        cdef VSCoreInfo2 v
        self.funcs.getCoreInfo2(self.core, &v)
        return v.usedFramebufferSize

    def set_vulkan_device(self, int index = -1):
        """Selects the Vulkan device, only before the first GPU filter; -1 picks the most powerful one."""
        self.ensure_valid()
        cdef const VSVULKANAPI *vk = self.funcs.getVulkanAPI()
        cdef char err[512]
        cdef int failed
        # released gil: device creation is slow and serialized
        with _CoreCall(self):
            with nogil:
                failed = vk.setVulkanDevice(self.core, index, err, 512)
        if failed:
            raise Error(err.decode('utf-8', 'backslashreplace'))

    @property
    @cython.critical_section
    def max_vram_cache_size(self):
        """The VRAM limit GPU frame caching works against, in megabytes, mirroring
        max_cache_size. Zero until the Vulkan device is created, since that is when the
        default is derived from the driver's budget; setting it beforehand is respected."""
        self.ensure_valid()
        cdef int64_t current_size = self.funcs.getVulkanAPI().setMaxVRAMUse(0, self.core)
        current_size = (current_size + 1024 * 1024 - 1) // <int64_t>(1024 * 1024)
        return current_size

    @max_vram_cache_size.setter
    @cython.critical_section
    def max_vram_cache_size(self, int mb):
        self.ensure_valid()
        if mb <= 0:
            raise ValueError("Maximum VRAM cache size must be a positive number")
        cdef int64_t new_size = mb
        new_size = new_size * 1024 * 1024
        self.funcs.getVulkanAPI().setMaxVRAMUse(new_size, self.core)

    @property
    def vulkan_devices(self):
        """Every Vulkan physical device; the list index is exactly what set_vulkan_device takes.
        Unusable devices are listed with the reason and may still be selected, which fails with it."""
        self.ensure_valid()
        cdef const VSVULKANAPI *vk = self.funcs.getVulkanAPI()
        cdef char err[512]
        # Sized by a first call so the device count can never truncate the list; the
        # docstring's index promise only holds if every device is present.
        cdef int count
        # released gil: enumeration brings up the loader and a temporary instance, which is
        # long enough to matter even though it touches no core lock.
        with nogil:
            count = vk.enumerateVulkanDevices(NULL, 0, err, 512)
        if count < 0:
            raise Error(err.decode('utf-8', 'backslashreplace'))
        if count == 0:
            return []
        cdef VSVulkanDeviceListEntry *entries = <VSVulkanDeviceListEntry *> malloc(count * sizeof(VSVulkanDeviceListEntry))
        if entries == NULL:
            raise MemoryError()
        cdef int fetched
        type_names = {0: 'other', 1: 'integrated', 2: 'discrete', 3: 'virtual', 4: 'cpu'}
        result = []
        try:
            with nogil:
                fetched = vk.enumerateVulkanDevices(entries, count, err, 512)
            if fetched < 0:
                raise Error(err.decode('utf-8', 'backslashreplace'))
            for i in range(min(count, fetched)):
                result.append({
                    'index': i,
                    'name': (<bytes>(<char *>entries[i].deviceName)).decode('utf-8'),
                    'api_version': (entries[i].apiVersion >> 22, (entries[i].apiVersion >> 12) & 0x3ff, entries[i].apiVersion & 0xfff),
                    'type': type_names.get(entries[i].deviceType, 'other'),
                    'device_memory': entries[i].deviceMemory,
                    'usable': bool(entries[i].usable),
                    'reason': (<bytes>(<char *>entries[i].unusableReason)).decode('utf-8'),
                    'uuid': bytes(entries[i].deviceUUID[:16]).hex(),
                })
            return result
        finally:
            free(entries)

    @property
    def vulkan_device_info(self):
        """Name and memory state of the Vulkan device; initializes the device on first access."""
        self.ensure_valid()
        cdef const VSVULKANAPI *vk = self.funcs.getVulkanAPI()
        cdef VSVulkanCoreInfo info
        cdef VSVulkanCoreHandles handles
        cdef VkPhysicalDeviceProperties2 properties
        cdef const char *const *extensions
        cdef int num_extensions
        cdef char err[512]
        cdef int failed
        properties.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2
        properties.pNext = NULL
        # released gil: this initializes the device on first access, or waits for the thread
        # doing so; see set_vulkan_device. Nothing after the first call can fail, the device is up.
        with _CoreCall(self):
            with nogil:
                failed = vk.getVulkanCoreInfo(self.core, &info, err, 512)
                if not failed:
                    vk.getVulkanHandles(self.core, &handles, err, 512)
                    vk.getVulkanFunctions(self.core, err, 512).vkGetPhysicalDeviceProperties2(handles.physicalDevice, &properties)
                    extensions = vk.getVulkanExtensions(self.core, &num_extensions, err, 512)
            # these strings are the core's
            extension_names = tuple([extensions[i].decode('ascii') for i in range(num_extensions if not failed else 0)])
        if failed:
            raise Error(err.decode('utf-8', 'backslashreplace'))
        return { 'name': (<bytes>(<char *>info.deviceName)).decode('utf-8'),
                 'vendor_id': properties.properties.vendorID,
                 'device_memory': info.deviceMemory, 'budget': info.budget,
                 'allocated': info.allocated, 'limit': info.limit,
                 'uuid': bytes(info.deviceUUID[:16]).hex(),
                 'export_handle_type': info.exportHandleType,
                 'semaphore_export_handle_type': info.semaphoreExportHandleType,
                 'unified_memory': bool(info.unifiedMemory),
                 'extensions': extension_names }

    @property
    def flags(self):
        self.ensure_valid()
        return self.creationFlags

    def __getattr__(self, name):
        # protocol probes (object.__dir__ asks for __dict__) expect AttributeError, on
        # an invalidated core as well
        if name.startswith('__') and name.endswith('__'):
            raise AttributeError(name)
        cdef VSPlugin *plugin
        tname = name.encode('utf-8')
        cdef const char *cname = tname
        with cython.critical_section(self):
            self.ensure_valid()
            plugin = self.funcs.getPluginByNamespace(cname, self.core)
            if plugin:
                return createPlugin(plugin, self.funcs, self)
        raise AttributeError('No attribute with the name ' + name + ' exists. Did you mistype a plugin namespace or forget to install a plugin?')

    @cython.critical_section
    def plugins(self):
        # snapshotted: a generator walking the core's list would keep reading it after a
        # teardown during iteration
        self.ensure_valid()
        cdef VSPlugin *plugin = self.funcs.getNextPlugin(NULL, self.core)
        result = []
        while plugin:
            result.append(createPlugin(plugin, self.funcs, self))
            plugin = self.funcs.getNextPlugin(plugin, self.core)
        return iter(result)

    @cython.critical_section
    def query_video_format(self, int color_family, int sample_type, int bits_per_sample, int subsampling_w = 0, int subsampling_h = 0):
        self.ensure_valid()
        cdef VSVideoFormat fmt
        if not self.funcs.queryVideoFormat(&fmt, color_family, sample_type, bits_per_sample, subsampling_w, subsampling_h, self.core):
            raise Error('Invalid format specified')
        return createVideoFormat(&fmt, self.funcs, self.core)

    @cython.critical_section
    def get_video_format(self, uint32_t id):
        self.ensure_valid()
        cdef VSVideoFormat fmt
        if not self.funcs.getVideoFormatByID(&fmt, id, self.core):
            raise Error('Invalid format id specified')
        else:
            return createVideoFormat(&fmt, self.funcs, self.core)

    @cython.critical_section
    def create_video_frame(self, int format, int width, int height):
        self.ensure_valid()
        cdef VSVideoFormat fmt
        # id 0 decodes to the undefined format of variable format clips, which a frame can't have
        if not self.funcs.getVideoFormatByID(&fmt, format, self.core) or fmt.colorFamily == cfUndefined:
            raise Error('Invalid format id specified')
        # an undefined format and sizes that are zero, negative or not a multiple of the
        # subsampling are fatal errors in the core, so they are refused before the core sees them
        if width <= 0 or height <= 0:
            raise ValueError('Frame dimensions must be positive')
        if width % (1 << fmt.subSamplingW) or height % (1 << fmt.subSamplingH):
            raise ValueError('Frame dimensions must be a multiple of the subsampling factor')

        cdef VSFrame* ref = self.funcs.newVideoFrame(&fmt, width, height, NULL, self.core)
        return createVideoFrame(ref, self.funcs, self)

    def log_message(self, int message_type, str message):
        self.ensure_valid()
        # backslashreplace for the reason publicFunctionImpl gives
        cdef bytes message_bytes = message.encode('utf-8', 'backslashreplace')
        if self.closing_thread == get_ident():
            # From something the teardown lets go of. The core goes after that, on this thread.
            self.funcs.logMessage(message_type, message_bytes, self.core)
            return
        # no critical section, which would keep others from using the core while the handlers run
        with _CoreCall(self):
            self.funcs.logMessage(message_type, message_bytes, self.core)

    def add_log_handler(self, handler_func):
        self.ensure_valid()
        handler_func(mtDebug, 'New message handler installed from python')
        cdef LogHandle lh = createLogHandle(handler_func)
        # other threads ran during that first call and may have destroyed the environment
        with _CoreCall(self):
            Py_INCREF(lh)
            lh.handle = self.funcs.addLogHandler(log_handler_wrapper, log_handler_free, <void *>lh, self.core)
        return lh

    def remove_log_handler(self, LogHandle handle):
        self.ensure_valid()
        cdef VSLogHandle *h = handle.handle
        cdef bint result
        if h == NULL:
            return False
        # released gil, see _unset_logger
        with _CoreCall(self):
            with nogil:
                result = self.funcs.removeLogHandler(h, self.core)
        return result

    def clear_cache(self):
        self.ensure_valid()
        # Frees every cached frame and then hands idle GPU memory back to the driver
        # (releaseGPUMemory), all through the GPU allocator's mutex, so the GIL goes for the
        # reason RawFrame.close gives.
        with _CoreCall(self):
            with nogil:
                self.funcs.clearCoreCaches(self.core)

    @property
    @cython.critical_section
    def core_version(self):
        self.ensure_valid()
        cdef VSCoreInfo2 v
        self.funcs.getCoreInfo2(self.core, &v)

        return VapourSynthVersion(v.coreVersion, 0)

    @property
    @cython.critical_section
    def api_version(self):
        self.ensure_valid()
        cdef VSCoreInfo2 v
        self.funcs.getCoreInfo2(self.core, &v)

        api_major = (v.apiVersion >> 16)
        api_minor = v.apiVersion - (api_major << 16)

        return VapourSynthAPIVersion(api_major, api_minor)

    def version(self):
        warnings.warn('core.version() is deprecated, use str(core)!', DeprecationWarning)
        return str(self)

    def version_number(self):
        warnings.warn('core.version_number() is deprecated, use core.core_version.release_major!', DeprecationWarning)
        return self.core_version.release_major

    def __dir__(self):
        if self.core == NULL:
            return super(Core, self).__dir__()
        plugins = []
        for plugin in self.plugins():
            plugins.append(plugin.namespace)
        return super(Core, self).__dir__() + plugins

    def __repr__(self):
        if self.core == NULL:
            return '<vapoursynth.Core (invalidated)>'
        return _construct_repr(
            self, core_version=self.core_version, api_version=self.api_version,
            num_threads=self.num_threads, max_cache_size=self.max_cache_size,
            used_cache_size=self.used_cache_size
        )

    def __str__(self):
        cdef VSCoreInfo2 v
        with cython.critical_section(self):
            if self.core == NULL:
                return 'Core (invalidated)\n'
            self.funcs.getCoreInfo2(self.core, &v)

        versionString = (<const char *>v.versionString).decode('utf-8')

        version_lines = [x.strip() for x in versionString.splitlines()]
        copyright = '\n'.join(version_lines[:2])
        version = '\n\t'.join(version_lines[2:])

        return (
            f'{copyright}\n'
            f'\t{version}\n'
            f'\tNumber of Threads: {self.num_threads:d}\n'
            f'\tMax Cache Size: {self.max_cache_size:d}\n'
        )

cdef object createNode(VSNode *node, const VSAPI *funcs, Core core):
    if funcs.getNodeType(node) == mtVideo:
        return createVideoNode(node, funcs, core)
    else:
        return createAudioNode(node, funcs, core)

cdef object createConstFrame(const VSFrame *f, const VSAPI *funcs, Core core):
    if funcs.getFrameType(f) == mtVideo:
        return createConstVideoFrame(f, funcs, core)
    else:
        return createConstAudioFrame(f, funcs, core)

# The core of an environment, for the given VSCore or a new one when that is NULL. No Python code in
# here, it is called in a critical section of the environment.
cdef Core createCore(EnvironmentData env, VSCore *core):
    cdef Core instance = Core.__new__(Core)
    cdef VSCoreInfo2 v
    instance.owner_env = weakref.ref(env)
    instance.funcs = getVapourSynthAPI(VAPOURSYNTH_API_VERSION)
    if instance.funcs == NULL:
        raise Error('Failed to obtain VapourSynth API pointer. Is the Python module and loaded core library mismatched?')
    instance.core = core if core != NULL else instance.funcs.createCore(env.coreCreationFlags)
    instance.funcs.getCoreInfo2(instance.core, &v)
    instance.creationFlags = v.creationFlags
    instance.timings = createCoreTimings(instance)
    if v.coreVersion != VS_CURRENT_RELEASE:
        instance.log_message(mtWarning, f'Version mismatch: The VapourSynth Python module version is R{VS_CURRENT_RELEASE:d} but the VapourSynth core library is R{v.coreVersion:d}. This usually indicates a broken install.')
    return instance

cdef Core _get_core():
    env = _env_current()
    if env is None:
        raise Error('No environment is currently activated. Please activate an environment. (Hint: get_current_environment().use() allows you to temporary select an environment of your choice.)')

    return vsscript_get_core_internal(env)

cdef Core vsscript_get_core_internal(EnvironmentData env):
    cdef Core core
    with cython.critical_section(env):
        core = env.core
        if core is None and env.alive and not env.destroying:
            core = env.core = createCore(env, NULL)
    if core is None:
        raise Error('Cannot access or create core on a destroyed environment.')
    return core

cdef class _CoreProxy(object):

    def __init__(self):
        raise Error('Class cannot be instantiated directly')

    @property
    def core(self):
        return _get_core()

    @property
    def core_version(self):
        return __version__

    @property
    def api_version(self):
        return __api_version__

    def version(self):
        warnings.warn('core.version() is deprecated, use str(core)!', DeprecationWarning)
        return str(self)

    def version_number(self):
        warnings.warn('core.version_number() is deprecated, use core.core_version.release_major!', DeprecationWarning)
        return self.core_version.release_major

    def __dir__(self):
        # completion must work without an environment too, __repr__ already does
        try:
            d = dir(self.core)
        except Error:
            d = super(_CoreProxy, self).__dir__()
        if 'core' not in d:
            d += ['core']

        return d

    def __getattr__(self, name):
        # protocol probes expect AttributeError, not a complaint about environments
        if name.startswith('__') and name.endswith('__'):
            raise AttributeError(name)
        return getattr(self.core, name)

    def __setattr__(self, name, value):
        setattr(self.core, name, value)

    def __repr__(self):
        if _env_current() is None:
            core_repr = None
        else:
            core_repr = repr(self.core)

        return _construct_repr(self, core=core_repr)

    def __str__(self):
        if _env_current() is None:
            return (
                'Uninitialized Environment:\n'
                f'\tCore {__version__!s}\n'
                f'\tAPI {__api_version__!s}\n'
                '\tOptions: Unknown\n'
                '\tNumber of Threads: Unknown\n'
                '\tMax Cache Size: Unknown\n'
            )

        return str(self.core)

core = _CoreProxy.__new__(_CoreProxy)

class PluginVersion(typing.NamedTuple):
    major: int
    minor: int

cdef class Plugin(object):
    cdef Core core
    cdef VSPlugin *plugin
    cdef const VSAPI *funcs
    cdef object injected_arg
    cdef readonly str identifier
    cdef readonly str namespace
    cdef readonly str name

    def __init__(self):
        raise Error('Class cannot be instantiated directly')

    def __getattr__(self, name):
        if name.startswith('__') and name.endswith('__'):
            raise AttributeError(name)
        tname = name.encode('utf-8')
        cdef const char *cname = tname
        cdef VSPluginFunction *func
        with cython.critical_section(self.core):
            self.core.ensure_valid()
            func = self.funcs.getPluginFunctionByName(cname, self.plugin)
            if func:
                return createFunction(func, self, self.funcs)
        raise AttributeError('There is no function named ' + name)

    def functions(self):
        # snapshotted for the same reason as Core.plugins
        cdef VSPluginFunction *func
        result = []
        with cython.critical_section(self.core):
            self.core.ensure_valid()
            func = self.funcs.getNextPluginFunction(NULL, self.plugin)
            while func:
                result.append(createFunction(func, self, self.funcs))
                func = self.funcs.getNextPluginFunction(func, self.plugin)
        return iter(result)

    @property
    def version(self):
        with cython.critical_section(self.core):
            self.core.ensure_valid()
            ver = self.funcs.getPluginVersion(self.plugin)

        ver_major = (ver >> 16)
        ver_minor = (ver_major > -1) and (ver - (ver_major << 16)) or 0

        return PluginVersion(ver_major, ver_minor)

    @property
    def plugin_path(self):
        cdef const char *ppath
        with cython.critical_section(self.core):
            self.core.ensure_valid()
            ppath = self.funcs.getPluginPath(self.plugin)
            return ppath.decode('utf-8') if ppath else None

    def __dir__(self):
        if self.core.core == NULL:
            return []
        attrs = []
        if isinstance(self.injected_arg, VideoNode):
            for func in self.functions():
                if (<Function>func).is_video_injectable():
                    attrs.append(func.name)
        elif isinstance(self.injected_arg, AudioNode):
            for func in self.functions():
                if (<Function>func).is_audio_injectable():
                    attrs.append(func.name)
        else:
            for func in self.functions():
                attrs.append(func.name)
        return attrs

    cdef is_video_injectable(self):
        for func in self.functions():
            if (<Function>func).is_video_injectable():
                return True
        return False

    cdef is_audio_injectable(self):
        for func in self.functions():
            if (<Function>func).is_audio_injectable():
                return True
        return False

    def __repr__(self):
        if self.core.core == NULL:
            return '<vapoursynth.Plugin (invalidated)>'
        return _construct_repr(
            self, version=self.version,
            bound=(Core if self.injected_arg is None else type(self.injected_arg)).__name__
        )

cdef Plugin createPlugin(VSPlugin *plugin, const VSAPI *funcs, Core core):
    cdef Plugin instance = Plugin.__new__(Plugin)
    instance.core = core
    instance.plugin = plugin
    instance.funcs = funcs
    instance.injected_arg = None
    instance.identifier = funcs.getPluginID(plugin).decode('utf-8')
    instance.namespace = funcs.getPluginNamespace(plugin).decode('utf-8')
    instance.name = funcs.getPluginName(plugin).decode('utf-8')
    return instance

cdef class Function(object):
    cdef const VSAPI *funcs
    cdef const VSPluginFunction *func
    cdef readonly Plugin plugin
    cdef readonly str name
    cdef readonly str signature
    cdef readonly str return_signature

    @property
    def __signature__(self):
        return construct_signature(
            self.signature, self.return_signature,
            name=f'{self.plugin.namespace}_{self.name}',
            injected=self.plugin.injected_arg
        )

    def __init__(self):
        raise Error('Class cannot be instantiated directly')

    cdef is_video_injectable(self):
        first_arg_i = self.signature.find(':')
        return first_arg_i > 0 and self.signature.find(':vnode') == first_arg_i

    cdef is_audio_injectable(self):
        first_arg_i = self.signature.find(':')
        return first_arg_i > 0 and self.signature.find(':anode') == first_arg_i

    def __call__(self, *args, **kwargs):
        cdef VSMap *inm
        cdef VSMap *outm
        cdef char *cname
        cdef EnvironmentData env = self.plugin.core.environment()
        self.plugin.core.ensure_valid()
        # filters are only made inside an environment, as with vs.core; checked before anything is
        # created that could be left behind
        if _env_current() is None:
            raise Error('No environment is currently activated. Please activate an environment. (Hint: get_current_environment().use() allows you to temporary select an environment of your choice.)')
        arglist = list(args)
        if self.plugin.injected_arg is not None:
            arglist.insert(0, self.plugin.injected_arg)
        ndict = {}
        processed = {}
        atypes = {}
        # remove _ from all args
        for key in kwargs:
            # PEP8 tells us single_trailing_underscore_ for collisions with Python-keywords.
            if key[-1] == "_":
                nkey = key[:-1]
            else:
                nkey = key
            ndict[nkey] = kwargs[key]

        # match up unnamed arguments to the first unused name in order
        sigs = self.signature.split(';')
        any = False

        for sig in sigs:
            if sig == 'any':
                any = True
                continue
            elif sig == '':
                continue
            parts = sig.split(':')
            # store away the types for later use
            key = parts[0]
            atypes[key] = parts[1]

            # the name has already been specified
            if key in ndict:
                processed[key] = ndict[key]
                del ndict[key]
            else:
            # fill in with the first unnamed arg until they run out
                if len(arglist) > 0:
                    processed[key] = arglist[0]
                    del arglist[0]

        if len(arglist) > 0:
            raise Error(self.name + ': Too many unnamed arguments specified')

        if (len(ndict) > 0) and not any:
            raise Error(self.name + ': Function does not take argument(s) named ' + ', '.join(ndict.keys()))

        filterAllInts = (self.name == 'SetFrameProp') and ('prop' in processed) and (processed['prop'] == '_ColorRange') and ('intval' in atypes)

        if (filterAllInts or ((self.name == 'SetFrameProps') and ('_ColorRange' in ndict))):
            warnings.warn('The _ColorRange frame property has been deprecated, use _Range instead', DeprecationWarning)
        inm = self.funcs.createMap()

        dtomsuccess = True
        dtomexceptmsg = ''
        try:
            typedDictToMap(processed, atypes, inm, self.plugin.core.core, self.funcs, filterAllInts, env)
            if any:
                dictToMap(ndict, inm, self.plugin.core.core, self.funcs, env)
        except Error as e:
            self.funcs.freeMap(inm)
            dtomsuccess = False
            dtomexceptmsg = str(e)
        except BaseException:
            self.funcs.freeMap(inm)
            raise

        if dtomsuccess == False:
            raise Error(self.name + ': ' + dtomexceptmsg)

        tname = self.name.encode('utf-8')
        cname = tname
        try:
            with _CoreCall(self.plugin.core):
                with nogil:
                    outm = self.funcs.invoke(self.plugin.plugin, cname, inm)
        finally:
            self.funcs.freeMap(inm)
        cdef const char *err = self.funcs.mapGetError(outm)
        cdef bytes emsg

        if err:
            emsg = err
            self.funcs.freeMap(outm)
            msg_str = emsg.decode('utf-8', 'backslashreplace')
            py_exc = env.retrieve_exception(msg_str) if env is not None else None
            raise py_exc or Error(msg_str)

        try:
            return mapToDict(outm, True, self.plugin.core)
        finally:
            self.funcs.freeMap(outm)

    def __repr__(self):
        sig = self.__signature__

        parameters = ", ".join(map(str, sig.parameters.values()))
        signature = f'({parameters}) -> {inspect.formatannotation(sig.return_annotation)}'
        signature = signature.replace('vapoursynth.', '')

        return _construct_repr(
            self, bound=(Core if self.plugin.injected_arg is None else type(self.plugin.injected_arg)).__name__,
            signature=signature
        )


cdef Function createFunction(VSPluginFunction *func, Plugin plugin, const VSAPI *funcs):
    cdef Function instance = Function.__new__(Function)
    instance.name = funcs.getPluginFunctionName(func).decode('utf-8')
    instance.signature = funcs.getPluginFunctionArguments(func).decode('utf-8')
    instance.return_signature = funcs.getPluginFunctionReturnType(func).decode('utf-8')
    instance.plugin = plugin
    instance.funcs = funcs
    instance.func = func
    return instance



# for python functions being executed by vs

_warnings_showwarning = None
def _showwarning(message, category, filename, lineno, file=None, line=None):
    """
    Implementation of showwarnings which redirects to vapoursynth core logging.

    Note: This is apparently how python-logging does this.
    """
    if file is not None:
        if _warnings_showwarning is not None:
            _warnings_showwarning(message, category, filename, lineno, file, line)
    else:
        env = _env_current()
        if env is None:
            if _warnings_showwarning is not None:
                _warnings_showwarning(message, category, filename, lineno, file, line)
            return

        s = warnings.formatwarning(message, category, filename, lineno, line)
        try:
            core = vsscript_get_core_internal(env)
            if core is not None:
                core.log_message(mtWarning, s)
                return
        except:
            pass
        if _warnings_showwarning is not None:
            _warnings_showwarning(message, category, filename, lineno, file, line)

class PythonVSScriptLoggingBridge(logging.Handler):
    def __init__(self, parent, level=logging.NOTSET):
        super().__init__(level)
        self._parent = parent

    def emit(self, record):
        env = _env_current()
        if env is None:
            self._parent.handle(record)
            return
        try:
            core = vsscript_get_core_internal(env)
        except Exception:
            core = None
        if core is None:
            self._parent.handle(record)
            return

        message = self.format(record)

        if record.levelno < logging.INFO:
            mt = MessageType.MESSAGE_TYPE_DEBUG
        elif record.levelno < logging.WARN:
            mt = MessageType.MESSAGE_TYPE_INFORMATION
        elif record.levelno < logging.ERROR:
            mt = MessageType.MESSAGE_TYPE_WARNING
        elif record.levelno < logging.FATAL:
            mt = MessageType.MESSAGE_TYPE_CRITICAL
        else:
            mt = MessageType.MESSAGE_TYPE_CRITICAL
            message = "Fatal: " + message

        try:
            core.log_message(mt, message)
        except Error:
            # its environment is being destroyed
            self._parent.handle(record)

cdef void __stdcall freeFunc(void *pobj) noexcept nogil:
    with gil:
        fobj = <FuncData>pobj
        Py_DECREF(fobj)
        fobj = None


# see _call_log_handler
cdef void publicFunctionImpl(const VSMap *inm, VSMap *outm, void *userData, VSCore *core, const VSAPI *vsapi) noexcept:
    d = <FuncData>userData
    try:
        with use_environment(d.env).use():
            m = mapToDict(inm, False)
            ret = d(**m)
            if not isinstance(ret, dict):
                if ret is None:
                    ret = 0
                ret = {'val':ret}
            dictToMap(ret, outm, core, vsapi)
    except BaseException as e:
        emsg = '\n' + ''.join(traceback.format_exception(type(e), e, e.__traceback__))
        if (isinstance(e, BaseException) and not isinstance(e, Exception)) or isinstance(e, FutureCancelledError):
            exc_id = d.env.store_exception(e) if d.env is not None else 0
            emsg = f"[VS_PY_EXC_ID:{exc_id}]" + emsg
        # backslashreplace, since file names that aren't valid text have characters utf-8 can't encode
        encoded = emsg.encode('utf-8', 'backslashreplace')
        vsapi.mapSetError(outm, encoded)


cdef void __stdcall publicFunction(const VSMap *inm, VSMap *outm, void *userData, VSCore *core, const VSAPI *vsapi) noexcept nogil:
    with gil:
        publicFunctionImpl(inm, outm, userData, core, vsapi)


@cython.final
cdef class VSScriptEnvironmentPolicy:
    cdef SynchronizedDict _env_map

    cdef object _stack
    cdef EnvironmentPolicyAPI _api

    cdef object __weakref__

    def __init__(self):
        raise RuntimeError("Cannot instantiate this class directly.")

    def on_policy_registered(self, policy_api):
        global _warnings_showwarning

        self._stack = ThreadLocal()
        self._api = policy_api
        self._env_map = SynchronizedDict()

        # Redirect warnings to the parent application.
        _warnings_showwarning = warnings.showwarning
        warnings.showwarning = _showwarning
        warnings.filterwarnings("always", module="__vapoursynth__")
        warnings.filterwarnings("always", module="vapoursynth")

        # Redirect logging to the parent application.
        logging.basicConfig(level=logging.NOTSET, format="%(message)s", handlers=[
            PythonVSScriptLoggingBridge(logging.StreamHandler(sys.stderr)),
        ])

    def on_policy_cleared(self):
        global _warnings_showwarning

        if self._env_map is not None:
            self._env_map.clear()
            self._env_map = None
        self._stack = None

        # Reset the warnings from the parent application
        warnings.showwarning = _warnings_showwarning
        _warnings_showwarning = None
        warnings.resetwarnings()

        # Reset the logging to only use sys.stderr
        for handler in logging.root.handlers[:]:
            logging.root.removeHandler(handler)
        logging.basicConfig(level=logging.WARN, format="%(message)s", handlers=[logging.StreamHandler(sys.stderr)])

        # Restore sys.stderr and sys.stdout
        sys.stderr = sys.__stderr__
        sys.stdout = sys.__stdout__

    cdef EnvironmentData get_environment(self, id):
        if self._env_map is None:
            return None
        return self._env_map.get(id, None)

    def get_current_environment(self):
        if self._stack is None:
            return None
        return getattr(self._stack, "stack", None)

    def set_environment(self, environment):
        if not self.is_alive(environment):
            environment = None

        if self._stack is None:
            return None
        previous = getattr(self._stack, "stack", None)
        self._stack.stack = environment
        return previous

    cdef EnvironmentData _make_environment(self, int script_id, VSScript *se):
        cdef EnvironmentData env = self._api.create_environment()

        if se and se.core:
            env.core = createCore(env, se.core)
            se.core = NULL # unset the core to indicate it's been used

        if self._env_map is not None:
            self._env_map[script_id] = env
        return env

    cdef has_environment(self, int script_id):
        return self._env_map is not None and script_id in self._env_map

    cdef _free_environment(self, int script_id):
        cdef EnvironmentData env = None
        if self._env_map is not None:
            env = self._env_map.pop(script_id, None)
        if env is not None:
            # a script may have closed or replaced the standard streams; that must not
            # keep its environment from being destroyed
            for stream in (sys.stdout, sys.stderr):
                with contextlib.suppress(Exception):
                    stream.flush()
            self._api.destroy_environment(env)

    def is_alive(self, EnvironmentData environment):
        if environment is None:
            return False
        return environment.alive


cdef VSScriptEnvironmentPolicy _get_vsscript_policy():
    cdef object policy = _policy_snapshot()
    if not isinstance(policy, VSScriptEnvironmentPolicy):
        raise RuntimeError("This is not a VSScript-Policy.")
    return <VSScriptEnvironmentPolicy>policy


cdef object _vsscript_use_or_create_environment2(int id, VSScript *se):
    cdef VSScriptEnvironmentPolicy policy = _get_vsscript_policy()
    if not policy.has_environment(id):
        policy._make_environment(id, se)
    return use_environment(policy.get_environment(id))


@contextlib.contextmanager
def __chdir(filename, flags):
    if ((flags&1) == 0) or (filename is None) or (filename.startswith("<") and filename.endswith(">")):
        return (yield)

    origpath = os.getcwd()
    newpath = os.path.dirname(os.path.abspath(filename))

    try:
        os.chdir(newpath)
    except OSError as e:
        raise RuntimeError(f"Could not switch the working directory to the script's directory {newpath}: {e}") from e

    try:
        yield
    finally:
        os.chdir(origpath)


cdef void _vpy_replace_pyenvdict(VSScript *se, dict pyenvdict):
    if se.pyenvdict:
        Py_DECREF(<dict>se.pyenvdict)
        se.pyenvdict = NULL

    if pyenvdict is not None:
        Py_INCREF(pyenvdict)
        se.pyenvdict = <void*>pyenvdict


cdef void _vpy_clear_error(VSScript *se) noexcept:
    if se.errstr:
        errstr = <bytes>se.errstr
        se.errstr = NULL
        Py_DECREF(errstr)
        errstr = None


cdef void _vpy_set_error(VSScript *se, str message):
    # the same handle can fail again, so a message still held from before is released first
    _vpy_clear_error(se)
    # backslashreplace for the reason publicFunctionImpl gives
    errstr = message.encode('utf-8', 'backslashreplace')
    Py_INCREF(errstr)
    se.errstr = <void *>errstr


cdef int _vpy_evaluate(VSScript *se, bytes script, str filename):
    try:
        pyenvdict = {}
        if se.pyenvdict:
            pyenvdict = <dict>se.pyenvdict
        else:
            _vpy_replace_pyenvdict(se, pyenvdict)

        pyenvdict["__name__"] = "__vapoursynth__"

        if filename is None or (filename.startswith("<") and filename.endswith(">")):
            filename = "<string>"
            pyenvdict.pop("__file__", None)
        else:
            pyenvdict["__file__"] = filename

        code = compile(script, filename=filename, dont_inherit=True, mode="exec")

        _vpy_clear_error(se)

        with _vsscript_use_or_create_environment2(se.id, se).use():
            exec(code, pyenvdict, pyenvdict)

    except SystemExit as e:
        try:
            se.exitCode = e.code if isinstance(e.code, int) else (0 if e.code is None else 1)
        except OverflowError:
            se.exitCode = 1
        _vpy_set_error(se, 'Python exit with code ' + str(e.code) + '\n')
        return 3
    except BaseException as e:
        _vpy_set_error(se, 'Python exception: ' + str(e) + '\n\n' + traceback.format_exc())
        return 2


cdef public api int vpy4_createScript(VSScript *se) nogil:
    with gil:
        try:
            _vpy_replace_pyenvdict(se, {})
            _get_vsscript_policy()._make_environment(<int>se.id, se)

        except:
            # the host deletes the handle without freeing it when creation fails and has
            # no way to read an error string from it, so release the dict and report
            # the failure to stderr instead of parking it on the handle
            traceback.print_exc()
            _vpy_replace_pyenvdict(se, None)
            return 1
        return 0

cdef public api int vpy4_evaluateBuffer(VSScript *se, const char *buffer, const char *scriptFilename) nogil:
    with gil:
        try:
            if not se.pyenvdict:
                _vpy_replace_pyenvdict(se, {})

            if buffer == NULL:
                raise RuntimeError("NULL buffer passed.")

            fn = None
            if scriptFilename:
                fn = scriptFilename.decode('utf-8')

            if se.setCWD:
                with __chdir(fn, 1):
                    return _vpy_evaluate(se, buffer, fn)
            else:
                return _vpy_evaluate(se, buffer, fn)

        except BaseException as e:
            _vpy_set_error(se, 'Script evaluation exception:\n' + str(e))
            return 2

cdef public api int vpy4_evaluateFile(VSScript *se, const char *scriptFilename) nogil:
    with gil:
        try:
            if scriptFilename == NULL:
                raise RuntimeError("NULL scriptFilename passed.")

            with open(scriptFilename.decode('utf-8'), 'rb') as f:
                script = f.read(1024 * 1024 * 16 + 1)
            if len(script) > 1024 * 1024 * 16:
                raise RuntimeError("The script is larger than 16 MiB, refusing to evaluate a truncated copy of it")
            return vpy4_evaluateBuffer(se, script, scriptFilename)
        except BaseException as e:
            _vpy_set_error(se, 'File reading exception:\n' + str(e))
            return 2

cdef public api void vpy4_freeScript(VSScript *se) noexcept nogil:
    with gil:
        if se.pyenvdict:
            pyenvdict = <dict>se.pyenvdict
            for key in pyenvdict:
                pyenvdict[key] = None
            pyenvdict.clear()

            se.pyenvdict = NULL
            Py_DECREF(pyenvdict)
            pyenvdict = None

        _vpy_clear_error(se)

        try:
            _get_vsscript_policy()._free_environment(se.id)
        except:
            pass

        gc.collect()

cdef public api const char *vpy4_getError(VSScript *se) nogil:
    if not se.errstr:
        return NULL
    with gil:
        errstr = <bytes>se.errstr
        return errstr

cdef public api VSNode *vpy4_getOutput(VSScript *se, int index) nogil:
    with gil:
        node = None
        try:
            env = _get_vsscript_policy().get_environment(se.id)
            if env is None:
                return NULL
            node = env.outputs.get(index, None)
        except:
            return NULL

        if isinstance(node, VideoOutputTuple):
            node = node[0]

        if isinstance(node, RawNode):
            return (<RawNode>node).funcs.addNodeRef((<RawNode>node).node)
        else:
            return NULL

cdef public api VSNode *vpy4_getAlphaOutput(VSScript *se, int index) nogil:
    with gil:
        node = None
        try:
            env = _get_vsscript_policy().get_environment(se.id)
            if env is None:
                return NULL
            node = env.outputs.get(index, None)
        except:
            return NULL

        if isinstance(node, VideoOutputTuple):
            node = node[1]
            if isinstance(node, RawNode):
                return (<RawNode>node).funcs.addNodeRef((<RawNode>node).node)
        return NULL

cdef public api int vpy4_getAltOutputMode(VSScript *se, int index) nogil:
    with gil:
        output = None
        try:
            env = _get_vsscript_policy().get_environment(se.id)
            if env is None:
                return 0
            output = env.outputs.get(index, None)
        except:
            return 0

        if isinstance(output, VideoOutputTuple):
            return output[2]
        return 0

cdef public api int vpy4_getAvailableOutputNodes(VSScript *se, int size, int *dst) nogil:
    cdef int dstidx = 0
    with gil:
        keys = None
        try:
            env = _get_vsscript_policy().get_environment(se.id)
            if env is None:
                return 0
            keys = env.outputs.keys()
        except:
            return 0

        if size > 0 and keys is not None:
            for key in keys:
                dst[dstidx] = key
                dstidx = dstidx + 1
                if size - dstidx <= 0:
                    break

        return len(keys) if keys is not None else 0

cdef public api VSCore *vpy4_getCore(VSScript *se) nogil:
    with gil:
        try:
            env = _get_vsscript_policy().get_environment(se.id)
            if env is None:
                return NULL
            core = vsscript_get_core_internal(env)
            if core is not None and (<Core>core).core != NULL:
                return (<Core>core).core
            else:
                return NULL
        except:
            return NULL

cdef public api const VSAPI *vpy4_getVSAPI(int version) nogil:
    return getVapourSynthAPI(version)

cdef inline const VSAPI *getVSAPIInternal() nogil:
    return _vsapi

cdef public api int vpy4_getVariable(VSScript *se, const char *name, VSMap *dst) nogil:
    with gil:
        try:
            env = _get_vsscript_policy().get_environment(se.id)
            with use_environment(env).use():
                pyenvdict = <dict>se.pyenvdict
                dname = name.decode('utf-8')
                read_var = { dname: pyenvdict[dname] }
                core = vsscript_get_core_internal(env)
                if core is None or (<Core>core).core == NULL:
                    return 1
                dictToMap(read_var, dst, (<Core>core).core, (<Core>core).funcs)
                return 0
        except:
            return 1

cdef public api int vpy4_setVariables(VSScript *se, const VSMap *vars) nogil:
    with gil:
        try:
            env = _get_vsscript_policy().get_environment(se.id)
            with use_environment(env).use():
                pyenvdict = <dict>se.pyenvdict
                pyenvdict.update(mapToDict(vars, False))
                return 0
        except:
            return 1

cdef public api int vpy4_initVSScript() nogil:
    with gil:
        if getVSAPIInternal() == NULL:
            return 1
        if has_policy():
            return 1

        vsscript = VSScriptEnvironmentPolicy.__new__(VSScriptEnvironmentPolicy)
        register_policy(vsscript)
        return 0
