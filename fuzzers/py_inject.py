"""Makes something happen at every point inside every call of the Python binding.

Reviews and random stress find what goes wrong in the middle of a call one case at a time. This goes
through them all. Every public call is made once per point inside it (in long ones at a few hundred,
spread evenly), and at that point one of these happens, each of which can happen there:

    destroy     another thread destroys the environment, or closes the frame
    other       another thread uses the same objects, in another way each time
    destructor  an object that is let go of has a destructor that uses the module in many ways
    gc          the garbage collector runs such a destructor
    interrupt   Ctrl+C raises its exception
    states      nothing, but another environment is the current one, one that was destroyed, or none

The process has to survive, nothing may hang, only errors that make sense may come out, and after an
interrupted call everything has to work still. What a call makes has to go with its own environment, and
nothing may be left behind.

    python py_inject.py [kinds...] [--calls names...] [--workers n] [--gpu]

It takes a minute or two for all kinds and prints what is wrong, with the source line or function where it
happened when it is known. The exit code is 1 when anything is.

On any build the points are the Python functions called inside a call. Those in the module's own code
need one that was built from a copy with hooks, as a regular build and not for the limited API:

    python py_inject.py --instrument <directory>        writes vapoursynth.pyx there

With that also every place that releases the GIL is a point, every statement on a free-threaded Python,
where others can run at any of them, and for destructors every place that lets go of an object. It also
counts the maps, nodes, frames, functions and memory the module has to give back, where other builds only
show filters that outlive their core.
Run it on both kinds of Python after a change to src/cython/vapoursynth.pyx, whose rules on threads are
described at SynchronizedDict.
"""
import argparse
import collections
import faulthandler
import gc
import io
import logging
import os
import re
import subprocess
import sys
import threading
import time
import warnings
from concurrent.futures import ThreadPoolExecutor

KINDS = ("states", "destructor", "gc", "interrupt", "destroy", "other")
HANG = 6            # seconds a single call may take
MOST_POINTS = 150   # of one call, spread evenly when it has more
MOST_ATTEMPTS = 900 # of one call with other threads

# ---- the copy of the module with hooks

HOOKS = r'''
cdef extern from *:
    """
    #include <atomic>
    #include <chrono>
    #include <cstdlib>
    #include <thread>
    static std::atomic<unsigned long> injectThread{0};  // the one whose points count, 0 when nothing is armed
    static std::atomic<int> injectMode{0};              // see Points
    static std::atomic<long> injectCount{0}, injectTarget{-1}, injectLimit{0};
    static std::atomic<int> injectState{0};             // 1 at the point, 2 the other thread is done, 3 never got there
    static std::atomic<int> injectLine{0};
    static PyObject *injectCallback = nullptr;

    static void injectCall(int line) {
    #if PY_VERSION_HEX >= 0x030D0000
        if (!PyThreadState_GetUnchecked()) return;
    #else
        if (!PyGILState_Check()) return;
    #endif
        unsigned long thread = injectThread.exchange(0);
        injectLine = line;
        PyObject *pending = PyErr_GetRaisedException(), *result = PyObject_CallNoArgs(injectCallback);
        if (result) Py_DECREF(result); else PyErr_Print();
        if (pending) PyErr_SetRaisedException(pending);
        unsigned long none = 0;
        if (injectMode) injectThread.compare_exchange_strong(none, thread);
    }

    static thread_local int injectLast = 0;

    static void _inject_point(int line, int releases) noexcept {
        injectLast = line;
        unsigned long thread = injectThread.load(std::memory_order_relaxed);
        if (!thread || thread != PyThread_get_thread_ident()) return;
        int mode = injectMode.load(std::memory_order_relaxed);
        if (mode == 2 && releases) injectCall(line);
        if (mode != 1 || injectCount.fetch_add(1) != injectTarget.load()) return;
        injectLine = line;
        injectState = 1;
        auto until = std::chrono::steady_clock::now() + std::chrono::microseconds(injectLimit.load());
        while (injectState != 2 && std::chrono::steady_clock::now() < until) std::this_thread::yield();
    }

    // Whether letting go of this can run the destructor of something: when it is the last reference, or
    // without a GIL when it belongs to another thread, which may have more waiting to go.
    static void injectRelease(PyObject *op) {
        unsigned long thread = injectThread.load(std::memory_order_relaxed);
        if (!thread || injectMode != 3 || thread != PyThread_get_thread_ident()) return;
        if (PyLong_CheckExact(op) || PyUnicode_CheckExact(op) || PyBytes_CheckExact(op) || PyFloat_CheckExact(op) || PyType_Check(op) || op == Py_None) return;
    #ifdef Py_GIL_DISABLED
        if (_Py_IsImmortal(op)) return;
        Py_ssize_t shared = op->ob_ref_shared;
        bool merged = (shared & _Py_REF_SHARED_FLAG_MASK) == _Py_REF_MERGED;
        if (op->ob_tid == _Py_ThreadId() ? op->ob_ref_local == 1 : (shared >> _Py_REF_SHARED_SHIFT) <= (merged ? 1 : 0)) injectCall(injectLast);
    #else
        if (Py_REFCNT(op) == 1) injectCall(injectLast);
    #endif
    }

    static inline void inject_DECREF(PyObject *op) { injectRelease(op); Py_DECREF(op); }
    static inline void inject_XDECREF(PyObject *op) { if (op) inject_DECREF(op); }
    static inline int inject_SetItem(PyObject *d, PyObject *k, PyObject *v) {
        PyObject *old = PyDict_GetItemWithError(d, k);
        Py_XINCREF(old);
        int result = PyDict_SetItem(d, k, v);
        inject_XDECREF(old);
        return result;
    }
    static inline void inject_Clear(PyObject *d) { PyObject *old = PyDict_Copy(d); PyDict_Clear(d); inject_XDECREF(old); }
    #undef Py_DECREF
    #undef Py_XDECREF
    #define Py_DECREF(op) inject_DECREF(_PyObject_CAST(op))
    #define Py_XDECREF(op) inject_XDECREF(_PyObject_CAST(op))
    #define PyDict_SetItem(d, k, v) inject_SetItem(d, k, v)
    #define PyDict_Clear(d) inject_Clear(d)

    // What the module has got and not given back yet, by kind.
    enum { injectMaps, injectNodes, injectFrames, injectFunctions, injectMemory, injectKinds };
    static std::atomic<long> injectHeld[injectKinds];
    static const VSAPI *injectReal = nullptr;

    struct InjectRequest { VSFrameDoneCallback callback; void *data; };
    static void VS_CC injectFrameDone(void *data, const VSFrame *f, int n, VSNode *node, const char *error) {
        InjectRequest request = *static_cast<InjectRequest *>(data);
        delete static_cast<InjectRequest *>(data);
        if (f) ++injectHeld[injectFrames];
        request.callback(request.data, f, n, node, error);
    }

    // the api with everything counted that hands out references or takes them back
    static const VSAPI *injectApi(const VSAPI *api) {
        static VSAPI counting;
        if (api && !injectReal) {
            counting = *api;
            injectReal = api;
    #define INJECT_GIVES(kind, name, type, parameters, ...) counting.name = [] parameters noexcept -> type { type r = injectReal->name(__VA_ARGS__); if (r) ++injectHeld[kind]; return r; }
    #define INJECT_TAKES(kind, name, type) counting.name = [](type r) noexcept { if (r) --injectHeld[kind]; injectReal->name(r); }
            INJECT_GIVES(injectMaps, createMap, VSMap *, ());
            INJECT_GIVES(injectMaps, invoke, VSMap *, (VSPlugin *plugin, const char *name, const VSMap *args), plugin, name, args);
            INJECT_GIVES(injectMaps, getTiledPlan, VSMap *, (VSNode *node, int n), node, n);
            INJECT_GIVES(injectMaps, getNodeUnitMembers, VSMap *, (VSNode *node), node);
            INJECT_TAKES(injectMaps, freeMap, VSMap *);
            INJECT_GIVES(injectNodes, addNodeRef, VSNode *, (VSNode *node), node);
            INJECT_GIVES(injectNodes, mapGetNode, VSNode *, (const VSMap *map, const char *key, int i, int *error), map, key, i, error);
            INJECT_TAKES(injectNodes, freeNode, VSNode *);
            INJECT_GIVES(injectFrames, getFrame, const VSFrame *, (int n, VSNode *node, char *error, int size), n, node, error, size);
            INJECT_GIVES(injectFrames, addFrameRef, const VSFrame *, (const VSFrame *f), f);
            INJECT_GIVES(injectFrames, copyFrame, VSFrame *, (const VSFrame *f, VSCore *core), f, core);
            INJECT_GIVES(injectFrames, newVideoFrame, VSFrame *, (const VSVideoFormat *format, int w, int h, const VSFrame *props, VSCore *core), format, w, h, props, core);
            INJECT_GIVES(injectFrames, mapGetFrame, const VSFrame *, (const VSMap *map, const char *key, int i, int *error), map, key, i, error);
            INJECT_TAKES(injectFrames, freeFrame, const VSFrame *);
            INJECT_GIVES(injectFunctions, createFunction, VSFunction *, (VSPublicFunction func, void *data, VSFreeFunctionData free, VSCore *core), func, data, free, core);
            INJECT_GIVES(injectFunctions, mapGetFunction, VSFunction *, (const VSMap *map, const char *key, int i, int *error), map, key, i, error);
            INJECT_TAKES(injectFunctions, freeFunction, VSFunction *);
            counting.getFrameAsync = [](int n, VSNode *node, VSFrameDoneCallback callback, void *data) noexcept {
                injectReal->getFrameAsync(n, node, injectFrameDone, new InjectRequest{callback, data});
            };
        }
        return api == injectReal ? &counting : api;
    }

    static void *inject_malloc(size_t size) { void *p = malloc(size); if (p) ++injectHeld[injectMemory]; return p; }
    static void *inject_realloc(void *old, size_t size) { void *p = realloc(old, size); if (p && !old) ++injectHeld[injectMemory]; return p; }
    static void inject_free(void *p) { if (p) --injectHeld[injectMemory]; free(p); }
    #define getVapourSynthAPI(version) injectApi(getVapourSynthAPI(version))
    #define malloc(size) inject_malloc(size)
    #define realloc(old, size) inject_realloc(old, size)
    #define free(p) inject_free(p)

    static long injectCountHeld(int kind) { return injectHeld[kind]; }
    static void injectArm(int mode, long target, long limit, void *callback) {
        injectThread = 0; injectMode = mode; injectCount = 0; injectTarget = target; injectLimit = limit; injectState = 0;
        injectCallback = static_cast<PyObject *>(callback); // kept by the caller
        injectThread = PyThread_get_thread_ident();
    }
    static long injectDisarm() { injectMode = 0; injectThread = 0; int none = 0; injectState.compare_exchange_strong(none, 3); return injectCount; }
    static int injectWait() { while (!injectState) std::this_thread::yield(); return injectState; }
    static void injectDone() { injectState = 2; }
    static int injectWhere() { return injectLine; }
    """
    void _inject_point(int line, bint releases) noexcept nogil
    void injectArm(int mode, long target, long limit, void *callback)
    long injectDisarm()
    int injectWait() nogil
    void injectDone()
    int injectWhere()
    long injectCountHeld(int kind)


def _inject_held():
    return [injectCountHeld(kind) for kind in range(5)]


def _inject_arm(int mode, long target, long limit, callback):
    injectArm(mode, target, limit, <void *>callback)


def _inject_disarm():
    return injectDisarm()


def _inject_wait():
    cdef int state
    with nogil:
        state = injectWait()
    return state


def _inject_done():
    injectDone()


def _inject_line():
    return injectWhere()


'''


def brackets_after(line, depth, quotes):
    # the bracket depth and the open triple quotes after a line
    i = 0
    while i < len(line):
        if quotes:
            end = line.find(quotes, i)
            if end < 0:
                break
            i, quotes = end + 3, None
        elif line.startswith(('"""', "'''"), i):
            quotes = line[i:i + 3]
            i += 3
        elif line[i] in "\"'":
            end = i + 1
            while end < len(line) and line[end] != line[i]:
                end += 2 if line[end] == "\\" else 1
            i = end + 1
        elif line[i] == "#":
            break
        else:
            depth += (line[i] in "([{") - (line[i] in ")]}")
            i += 1
    return depth, quotes


def instrument(directory):
    # calls a hook before every statement of every function
    source = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "src", "cython", "vapoursynth.pyx")
    with open(source, encoding="utf-8") as f:
        lines = f.read().split("\n")
    out = []
    count = depth = 0
    quotes = skipped = None     # inside this indentation nothing can be put in
    function = None             # the indentation of the function we are in
    joined = False
    for number, line in enumerate(lines, 1):
        text = line.strip()
        indent = len(line) - len(line.lstrip(" "))
        if text and not text.startswith("#") and depth == 0 and not quotes and not joined:
            if function is not None and indent <= function:
                function = None
            if skipped is not None and indent <= skipped:
                skipped = None
            starts = re.match(r"(async )?(def|cdef|cpdef)\b[^=]*\(", text) and not re.match(r"cdef class\b", text)
            if function is None:
                if starts and (text.split("#")[0].rstrip().endswith(":") or text.count("(") > text.count(")")):
                    function = indent
                    if " inline " in line or "__cinit__" in text:
                        skipped = indent
            elif skipped is None:
                if text.startswith("cdef:"):
                    skipped = indent
                elif not re.match(r'(else|elif|except|finally|global|nonlocal)\b|@|"""', text):
                    out.append(f"{' ' * indent}_inject_point({number}, {int(text.startswith('with nogil'))})")
                    count += 1
        out.append(line)
        depth, quotes = brackets_after(line, depth, quotes)
        joined = line.rstrip().endswith("\\") and not quotes
    at = out.index("# Internal holder of the current policy.")
    out.insert(at, HOOKS.strip("\n") + "\n\n")
    os.makedirs(directory, exist_ok=True)
    with open(os.path.join(directory, "vapoursynth.pyx"), "w", encoding="utf-8", newline="\n") as f:
        f.write("\n".join(out))
    print(f"{count} statements, {os.path.join(directory, 'vapoursynth.pyx')}")


# ---- the calls, made with the Objects below

class Index:
    def __index__(self):
        return 0


class Number:
    def __float__(self):
        return 0.5


class Outputs:
    # the function of a filter that is an output, whose destructor uses the outputs
    def __init__(self, c):
        self.clip = c.node

    def __call__(self, n):
        return self.clip

    def __del__(self):
        if policy.current.env is not None:
            vs.clear_output(5)


def generate(*values):
    yield from values


def same(x):
    return x


def handler(level, message):
    pass


def raising_handler(level, message):
    if message == "from a worker":
        raise ValueError("from the handler")


def fails(n):
    # this can't be encoded
    raise ValueError("no file \udcff")


def drain(frames):
    for frame in frames:
        pass


def log_from_worker(c):
    c.core.add_log_handler(raising_handler)

    def function(n):
        c.core.log_message(vs.MESSAGE_TYPE_DEBUG, "from a worker")
        return c.node
    c.std.FrameEval(c.node, function).get_frame(0)


def set_filter_output(c):
    c.std.FrameEval(c.node, Outputs(c)).set_output(4)


CALLS = dict(
    # the core
    num_threads=lambda c: c.core.num_threads,
    set_num_threads=lambda c: setattr(c.core, "num_threads", 2),
    max_cache_size=lambda c: c.core.max_cache_size,
    set_max_cache_size=lambda c: setattr(c.core, "max_cache_size", 100),
    used_cache_size=lambda c: c.core.used_cache_size,
    max_vram=lambda c: c.core.max_vram_cache_size,
    set_max_vram=lambda c: setattr(c.core, "max_vram_cache_size", 100),
    vulkan_devices=lambda c: c.core.vulkan_devices,
    vulkan_device_info=lambda c: c.core.vulkan_device_info,
    set_vulkan_device=lambda c: c.core.set_vulkan_device(0),
    flags=lambda c: c.core.flags,
    namespace=lambda c: c.core.std,
    plugins=lambda c: list(c.core.plugins()),
    query_video_format=lambda c: c.core.query_video_format(vs.YUV, vs.INTEGER, 8, 1, 1),
    get_video_format=lambda c: c.core.get_video_format(vs.YUV420P8),
    create_video_frame=lambda c: c.core.create_video_frame(vs.YUV420P8, 64, 64),
    log_message=lambda c: c.core.log_message(vs.MESSAGE_TYPE_WARNING, "hello"),
    add_log_handler=lambda c: c.core.add_log_handler(handler),
    remove_log_handler=lambda c: c.core.remove_log_handler(c.core.add_log_handler(handler)),
    log_from_worker=log_from_worker,
    clear_cache=lambda c: c.core.clear_cache(),
    versions=lambda c: (c.core.core_version, c.core.api_version, c.core.version(), c.core.version_number()),
    core_text=lambda c: (dir(c.core), repr(c.core), str(c.core)),
    timings=lambda c: (c.core.timings.enabled, c.core.timings.freed_nodes, str(c.core.timings)),
    set_timings=lambda c: (setattr(c.core.timings, "enabled", True), setattr(c.core.timings, "freed_nodes", 0)),
    # the module and the policy's side
    proxy=lambda c: (vs.core.core, vs.core.std),
    proxy_text=lambda c: (dir(vs.core), repr(vs.core), str(vs.core)),
    proxy_set=lambda c: setattr(vs.core, "num_threads", 2),
    get_outputs=lambda c: dict(vs.get_outputs()),
    get_output=lambda c: vs.get_output(0),
    clear_output=lambda c: vs.clear_output(0),
    clear_outputs=lambda c: (set_filter_output(c), vs.clear_outputs()),
    construct_signature=lambda c: vs.construct_signature("clip:vnode;planes:int[]:opt;", "clip:vnode;"),
    register_on_destroy=lambda c: vs.register_on_destroy(handler),
    current_environment=lambda c: vs.get_current_environment().env(),
    use_environment=lambda c: vs.get_current_environment().use().__enter__(),
    set_logger=lambda c: (policy.api.set_logger(c.env, handler), policy.api.set_logger(c.env, handler)),
    get_core_ptr=lambda c: policy.api.get_core_ptr(c.env),
    wrap_environment=lambda c: policy.api.wrap_environment(c.env).use().__enter__(),
    destroy_environment=lambda c: policy.api.destroy_environment(c.env),
    # plugins and functions
    plugin=lambda c: (c.std.BlankClip, list(c.std.functions()), c.std.version, c.std.plugin_path),
    plugin_text=lambda c: (dir(c.std), repr(c.std), dir(c.node.std), repr(c.node.std)),
    function_text=lambda c: (c.std.BlankClip.__signature__, repr(c.std.BlankClip)),
    invoke=lambda c: c.std.BlankClip(width=64),
    invoke_node=lambda c: c.std.Invert(c.node),
    invoke_bound=lambda c: c.node.std.Invert(),
    invoke_list=lambda c: c.std.SplitPlanes(c.node),
    invoke_generator=lambda c: c.std.Expr(generate(c.node, c.node), generate("x y +")),
    invoke_error=lambda c: c.std.Trim(c.node, 5, 1),
    invoke_float=lambda c: c.std.BlankClip(c.node, color=[Number(), 1, 1]),
    invoke_lut=lambda c: c.std.Lut(c.gray, function=same),
    invoke_frame_eval=lambda c: c.std.FrameEval(c.node, lambda n: c.node),
    invoke_modify_frame=lambda c: c.std.ModifyFrame(c.node, c.node, lambda n, f: f),
    invoke_props=lambda c: c.std.SetFrameProps(c.node, a=1, b=[1.5, 2.5], c="x", d=[b"x", b"y"], e=[1, 2]),
    invoke_color_range=lambda c: (c.std.SetFrameProps(c.node, _ColorRange=vs.RANGE_FULL),
                                  c.std.SetFrameProp(c.node, "_ColorRange", intval=vs.RANGE_FULL)),
    load_plugin=lambda c: c.std.LoadPlugin("/none"),
    resize=lambda c: c.core.resize.Bicubic(c.node, 32, 32),
    call_function=lambda c: c.evaluated._inputs["eval"](n=1),
    # nodes
    get_frame=lambda c: c.node.get_frame(1),
    get_frame_error=lambda c: c.failing.get_frame(0),
    get_frame_eval=lambda c: c.evaluated.get_frame(1),
    get_frame_async=lambda c: c.node.get_frame_async(1).result(10),
    get_frame_async_callback=lambda c: c.node.get_frame_async(1, lambda frame, error: None),
    frames=lambda c: drain(c.node.frames()),
    frames_close=lambda c: drain(c.fresh.frames(close=True)),
    frames_dropped=lambda c: next(c.node.frames()).close(),
    frames_together=lambda c: drain(zip(c.node.frames(prefetch=2), c.fresh.frames())),
    set_output=lambda c: (set_filter_output(c), c.node.set_output(4)),
    set_output_alpha=lambda c: c.node.set_output(1, c.alpha),
    output=lambda c: c.node.output(io.BytesIO()),
    output_y4m=lambda c: c.node.output(io.BytesIO(), y4m=True),
    output_alpha=lambda c: c.with_alpha.output(io.BytesIO()),
    clear_node_cache=lambda c: c.node.clear_cache(),
    node_name=lambda c: (c.node.node_name, c.node.mode, c.node.gpu_resident, c.node.is_inspectable(0)),
    node_origin=lambda c: (c.node._name, c.node._plugin_id, c.node._plugin_ns),
    node_timings=lambda c: (c.node.timings, setattr(c.node, "timings", 0)),
    dependencies=lambda c: c.many.dependencies,
    inputs=lambda c: c.many._inputs,
    inputs_function=lambda c: c.evaluated._inputs,
    node_add=lambda c: c.node + c.node,
    node_multiply=lambda c: c.node * 2,
    node_index=lambda c: c.node[1],
    node_slice=lambda c: c.node[1:3],
    node_step=lambda c: c.node[::2],
    node_reverse=lambda c: c.node[::-1],
    node_compare=lambda c: (c.node == c.fresh, hash(c.node), len(c.node)),
    node_text=lambda c: (dir(c.node), repr(c.node), str(c.node)),
    tiled_plan=lambda c: c.node.tiled_plan(0),
    use_plan=lambda c: (str(c.plan), c.node in c.plan, c.plan.reason(c.fresh)),
    unit_members=lambda c: c.node.unit_members,
    format=lambda c: (c.node.format.replace(bits_per_sample=10), repr(c.node.format), str(c.node.format)),
    # audio
    audio_get_frame=lambda c: c.audio.get_frame(0),
    audio_frames=lambda c: drain(c.audio.frames()),
    audio_output=lambda c: c.audio.output(io.BytesIO()),
    audio_slices=lambda c: (c.audio[5:500], c.audio[::-1], c.audio[3]),
    audio_arithmetic=lambda c: (c.audio + c.audio, c.audio * 2),
    audio_text=lambda c: (dir(c.audio), repr(c.audio), str(c.audio), list(c.audio.channels)),
    audio_set_output=lambda c: c.audio.set_output(3),
    audio_dependencies=lambda c: (c.audio.dependencies, c.audio._inputs),
)

FRAME_CALLS = dict(
    copy=lambda f: f.copy(),
    props=lambda f: f.props,
    get_prop=lambda f: f.props["a"],
    get_props=lambda f: (f.props["l"], f.props["s"], f.props["d"], f.props["_Range"]),
    get_color_range=lambda f: f.props["_ColorRange"],
    find_prop=lambda f: ("a" in f.props, len(f.props), f.props.get("a")),
    list_props=lambda f: (list(f.props), list(f.props.keys())),
    all_props=lambda f: (dict(f.props), list(f.props.items()), list(f.props.values())),
    props_text=lambda f: (dir(f.props), repr(f.props)),
    prop_attribute=lambda f: f.props.a,
    plane=lambda f: bytes(f[0]),
    plane_index=lambda f: f[Index()],
    pointers=lambda f: (f.get_read_ptr(0), f.get_stride(0)),
    frame_text=lambda f: (len(f), repr(f), str(f), f.closed, f.gpu_resident, f.readonly),
    close=lambda f: f.close(),
)

WRITABLE_FRAME_CALLS = dict(
    set_prop=lambda f: setattr(f.props, "n", 5),
    set_props=lambda f: (f.props.__setitem__("n", [1, 2, 3]), f.props.__setitem__("n", "x"),
                         f.props.__setitem__("n", generate(1, 2))),
    set_frame_prop=lambda f: f.props.__setitem__("n", objects.frame),
    get_frame_prop=lambda f: f.props["f"],
    get_frame_props=lambda f: f.props["ff"],
    set_color_range=lambda f: f.props.__setitem__("_ColorRange", vs.RANGE_FULL),
    delete_prop=lambda f: f.props.__delitem__("a"),
    pop_prop=lambda f: f.props.pop("a", None),
    pop_item=lambda f: f.props.popitem(),
    set_default_prop=lambda f: f.props.setdefault("a", 5),
    update_props=lambda f: f.props.update(a=5, z=1),
    clear_props=lambda f: f.props.clear(),
    replace_props=lambda f: setattr(f, "props", {"a": 1}),
    write_pointer=lambda f: f.get_write_ptr(0),
)

for attribute, functions in dict(frame=FRAME_CALLS, writable=FRAME_CALLS | WRITABLE_FRAME_CALLS,
                                 audio_frame=FRAME_CALLS, writable_audio=FRAME_CALLS | WRITABLE_FRAME_CALLS).items():
    for name, function in functions.items():
        CALLS[f"{attribute}.{name}"] = lambda c, attribute=attribute, function=function: function(getattr(c, attribute))
CALLS["frame.readchunks"] = lambda c: [bytes(chunk) for chunk in c.frame.readchunks()]
CALLS["audio_frame.channels"] = lambda c: list(c.audio_frame.channels)

GPU_CALLS = {
    "gpu.get_frame": lambda c: c.gpu.get_frame(1),
    "gpu.get_downloaded": lambda c: c.downloaded.get_frame(1),
    "gpu.frames": lambda c: drain(c.gpu.frames(close=True)),
    "gpu.output": lambda c: c.gpu.output(io.BytesIO()),
    "gpu.invoke": lambda c: c.gpu.std.Invert(),
    "gpu.dependencies": lambda c: c.gpu.dependencies,
    "gpu.clear_cache": lambda c: (c.gpu.clear_cache(), c.core.clear_cache()),
    "gpu.device": lambda c: (c.core.vulkan_device_info, c.core.vulkan_devices, c.core.max_vram_cache_size),
    "gpu.frame": lambda c: (c.gpu_frame.gpu_resident, dict(c.gpu_frame.props), c.gpu_frame.copy()),
    "gpu.close": lambda c: c.gpu_frame.close(),
    "gpu.set_prop": lambda c: c.writable.props.__setitem__("g", c.gpu_frame),
}


class Objects:
    def __init__(self, gpu=False):
        self.env = policy.current.env = policy.api.create_environment(int(vs.CoreCreationFlags.ENABLE_GRAPH_INSPECTION))
        self.core = vs.core.core
        self.core.add_log_handler(note)
        self.core.num_threads = 2
        std = self.std = self.core.std
        base = std.BlankClip(width=64, height=48, format=vs.YUV420P8, length=4, keep=True)
        self.node = std.Invert(std.Crop(base, left=2))
        self.gray = std.BlankClip(base, format=vs.GRAY8)
        self.fresh = std.Levels(base, max_in=200)
        self.alpha = std.BlankClip(self.node, format=vs.GRAY8)
        self.with_alpha = std.ClipToProp(self.node, self.alpha, prop="_Alpha")
        self.failing = std.FrameEval(base, fails)
        self.evaluated = std.FrameEval(base, lambda n: base)
        self.plan = self.node.tiled_plan(0)
        self.audio = std.AudioGain(std.BlankAudio(length=9000), 0.5)
        self.node.set_output(0)
        self.many = std.StackVertical([self.node, std.Invert(self.node), std.Levels(self.node, max_in=9)])
        self.frame = std.SetFrameProps(self.node, a=1, l=[1, 2, 3], s="text", d=["x", "y"], _Range=[0, 1, 0]).get_frame(0)
        self.writable = self.frame.copy()
        self.audio_frame = self.audio.get_frame(0)
        self.writable_audio = self.audio_frame.copy()
        for frame in (self.writable, self.writable_audio):
            frame.props.update(a=1, l=[1, 2, 3], s="text", d=[b"\x00\xff", "text"], _Range=[0, 1, 0])
            frame.props.update(f=self.node.get_frame(0), ff=[self.node.get_frame(0), self.node.get_frame(1)])
        if gpu:
            self.gpu = std.Invert(std.GPUUpload(self.node))
            self.downloaded = std.GPUDownload(self.gpu)
            self.gpu_frame = self.gpu.get_frame(0)
        self.iterators = []


# ---- what happens in the middle of the calls

def use_local(c):
    local.node = c.node
    local.node
    del local.node


def register_and_unregister(c):
    vs.register_on_destroy(handler)
    vs.unregister_on_destroy(handler)


def drop_iterator(c):
    # frames for it are still being made
    if c.iterators:
        c.iterators.pop()


# How destructors and other threads use the objects. None waits for frames that are requested
# asynchronously, whose delivery what is interrupted may be holding up.
USES = dict(
    get_frame=lambda c: c.node.get_frame(0).close(),
    get_frame_async=lambda c: c.node.get_frame_async(1, lambda frame, error: None),
    make_filter=lambda c: c.std.Invert(c.node),
    copy_frame=lambda c: c.writable.copy().close(),
    read_props=lambda c: dict(c.writable.props),
    write_props=lambda c: (c.writable.props.__setitem__("w", 1), c.writable.props.pop("w", None)),
    delete_prop=lambda c: c.writable.props.pop("a", None),
    outputs=lambda c: (c.node.set_output(7), dict(vs.get_outputs()), vs.clear_output(7)),
    core=lambda c: (vs.core.core.num_threads, c.core.std, c.core.max_cache_size),
    on_destroy=register_and_unregister,
    log=lambda c: c.core.log_message(vs.MESSAGE_TYPE_DEBUG, "x"),
    log_handler=lambda c: c.core.remove_log_handler(c.core.add_log_handler(handler)),
    local=use_local,
    iterator=drop_iterator,
    clear_cache=lambda c: c.core.clear_cache(),
    inspect=lambda c: (c.node.tiled_plan(0), c.node.dependencies, c.node._inputs),
)


def use(c, name):
    try:
        USES[name](c)
    except (vs.Error, RuntimeError, AttributeError, KeyError, ValueError):
        pass


# What may come out of a call besides what comes out of it when nothing happens: the environment or the
# frame is gone, or one of the properties USES deletes, or the output.
GONE = re.compile(r"invalidated|destroyed|already been released|not inspectable|not running inside|No attribute")
DELETED = {"KeyError: 'No key named a exists'", "KeyError: 'No key named w exists'", "KeyError: ", "KeyError: 0",
           "AttributeError: "}
# which these don't raise, as they have something else to do
WITH_DEFAULT = ("find_prop", "pop_prop", "pop_item", "set_default_prop", "clear_props")
HELD = ("maps", "nodes", "frames", "functions", "blocks of memory")


def held():
    return hooks._inject_held() if hooks else []


def left_behind(before):
    # what the module got since then and has not given back, once other threads and the garbage collector are done
    for wait in (0, 0.01, 0.1, 0.5):
        time.sleep(wait)
        if held() == before:
            break
        gc.collect()
    return [f"{now - then} {name} left behind" for name, then, now in zip(HELD, before, held()) if now != then] + outliving


def note(level, message):
    if "filter instance" in message:
        outliving.append(message)


# functions in here that the module calls, which are points like those elsewhere
CALLED_BACK = ("generate", "same", "__index__", "__float__")


class Points:
    """Counts the points of a call on this thread, and makes it happen at the one numbered target."""

    def __init__(self, kind, target, happen):
        self.count = 0
        self.target = target
        self.happen = happen
        self.fired = False
        self.where = ""
        # Without a GIL another thread can run at any statement. This one waits for it there, without
        # letting go of anything it holds.
        self.waits = kind in ("destroy", "other") and hooks and not gil
        # what the hooks are for: 1 every statement, 2 where the GIL is released, 3 where an object is
        # let go of, 0 nothing
        self.mode = 0 if not hooks or kind in ("gc", "interrupt") else 1 if self.waits else 3 if kind == "destructor" else 2
        self.functions = self.mode in (0, 2)

    def arm(self):
        self.callback = self.hit
        hooks._inject_arm(self.mode, -1 if self.target is None else self.target, 1500, self.callback)

    def hit(self, where=None):
        self.count += 1
        if self.count - 1 == self.target:
            self.fired = True
            self.where = where or f"line {hooks._inject_line()}"
            sys.setprofile(None)
            try:
                self.happen()
            finally:
                if self.functions:
                    sys.setprofile(self.profile)

    def profile(self, frame, event, arg):
        if event == "call" and (frame.f_code.co_filename != __file__ or frame.f_code.co_name in CALLED_BACK):
            self.hit(frame.f_code.co_name)

    def __enter__(self):
        if self.mode:
            self.arm()
        if self.functions:
            sys.setprofile(self.profile)
        return self

    def __exit__(self, *exc_info):
        sys.setprofile(None)
        if self.mode:
            count = hooks._inject_disarm()
            if self.waits:
                self.count = count
                if self.target is not None and count > self.target:
                    self.where = f"line {hooks._inject_line()}"


def outcome_of(call, c):
    try:
        return "returned", call(c)
    except KeyboardInterrupt:
        return "KeyboardInterrupt", None
    except Exception as e:
        lines = str(e).strip().split("\n") or [""]
        # what a function called by a filter raises comes with its traceback
        return f"{type(e).__name__}: {lines[-1 if 'Traceback' in lines[0] else 0][:90]}", None


def attempt(name, kind, target, extra=0):
    """Makes the call once and returns how many points it has, what came out of it and what is wrong."""
    global objects
    faulthandler.dump_traceback_later(HANG, exit=True)
    name, closed, _ = name.partition(" closed")
    before = held()
    c = objects = Objects(args.gpu)
    env = c.env
    wrapped = policy.api.wrap_environment(env)
    frame = getattr(c, name.split(".")[0]) if closed else None
    if kind != "destroy":
        c.iterators = [c.node.frames(prefetch=2) for _ in range(2)]
        for frames in c.iterators:
            next(frames)
    wrong = []
    order = list(USES)

    def destroy():
        if frame is not None:
            frame.close()
        else:
            policy.api.destroy_environment(env)

    def another_use():
        policy.current.env = env
        use(c, order[((target or 0) + extra) % len(order)])
        policy.current.env = None

    def all_uses():
        for u in order:
            # Future.result holds a lock that the delivery of its frame needs, so nothing can wait for one in there
            if u != "get_frame" or name != "get_frame_async":
                print("  ", points.where, u, flush=True)
                use(c, u)

    def interrupt():
        raise KeyboardInterrupt

    elsewhere = {"destroy": destroy, "other": another_use}.get(kind)
    go, done = threading.Event(), threading.Event()

    def let_others():
        go.set()
        done.wait(0.02)

    def on_other_thread():
        if points.waits:
            go.set()
            if hooks._inject_wait() == 1:
                elsewhere()
                hooks._inject_done()
        else:
            go.wait()
            if points.fired:
                elsewhere()
                done.set()

    points = Points(kind, target, let_others if elsewhere else interrupt if kind == "interrupt" else all_uses)
    thread = None
    if elsewhere and target is not None:
        thread = threading.Thread(target=on_other_thread, daemon=True)
        if points.waits:
            # the other thread is there already when the call begins, and must not see the last one's state
            points.arm()
            thread.start()
            go.wait()
        else:
            thread.start()
    with points:
        outcome = outcome_of(CALLS[name], c)[0]
    go.set()
    if thread:
        thread.join(HANG)
        if thread.is_alive():
            print("AT", name, f"point {target}, where the other thread never ended", sep="\t", flush=True)
            faulthandler.dump_traceback()
            os._exit(9)
    if kind == "interrupt" and points.fired:
        if name == "destroy_environment":
            if wrapped.alive:
                wrong.append("the environment is still alive")
        else:
            policy.current.env = env
            for u in order:
                try:
                    USES[u](c)
                except KeyError:
                    pass
                except Exception as e:
                    wrong.append(f"then {u} raises {type(e).__name__}: {e}"[:120])
    c.iterators.clear()
    policy.current.env = None
    if kind != "destroy" and name != "destroy_environment":
        # when nothing is in the middle of something, no filter may outlive its core
        outliving.clear()
    policy.api.destroy_environment(env)
    if wrapped.alive:
        wrong.append("the environment can't be destroyed")
    if kind == "destroy" or name == "destroy_environment":
        outliving.clear()
    objects = frame = None
    vars(c).clear()
    wrong.extend(left_behind(before))
    faulthandler.cancel_dump_traceback_later()
    return points.count, outcome, wrong, points.where


def acceptable(name, kind, outcome, usual):
    return (outcome == usual or kind == "interrupt" and outcome == "KeyboardInterrupt"
            or outcome in DELETED and not name.endswith(WITH_DEFAULT)
            or kind == "destroy" and GONE.search(outcome) is not None)


# from calls that are about the current environment
NOT_ITS_FAULT = re.compile("No environment|environment id|not running inside|KeyError: 0|has already been destroyed|"
                           "a destroyed environment|already being destroyed")


def works(made):
    # None when it is neither a node nor a frame
    if isinstance(made, (vs.VideoNode, vs.AudioNode)):
        return outcome_of(lambda c: made.node_name, None)[0] == "returned"
    if isinstance(made, (vs.VideoFrame, vs.AudioFrame)):
        return not made.closed
    return None


def try_states(name):
    # what is made belongs to the environment of its core, whichever is current
    wrong = []
    for state in ("its own", "another", "a destroyed one", "none"):
        global objects
        print("AT", name, f"with {state} being current", sep="\t", flush=True)
        faulthandler.dump_traceback_later(HANG, exit=True)
        before = held()
        c = objects = Objects(args.gpu)
        other = policy.current.env = policy.api.create_environment()
        vs.core.std.BlankClip(length=1)
        if state == "a destroyed one":
            policy.api.destroy_environment(other)
        policy.current.env = {"its own": c.env, "none": None}.get(state, other)
        outcome, made = outcome_of(CALLS[name], c)
        policy.current.env = None
        policy.api.destroy_environment(other)
        if state == "its own":
            usual = outcome
        elif outcome != usual and not NOT_ITS_FAULT.search(outcome):
            wrong.append(f"with {state} being current: {outcome}")
        if works(made) is False:
            wrong.append(f"with {state} being current: what it made went with the other environment")
        policy.api.destroy_environment(c.env)
        if works(made):
            wrong.append(f"with {state} being current: what it made outlives its environment")
        objects = made = None
        vars(c).clear()
        outliving.clear()
        wrong.extend(f"with {state} being current: {left}" for left in left_behind(before))
        faulthandler.cancel_dump_traceback_later()
    return 4, wrong


def try_points(name, kind):
    print("AT", name, "when nothing happens", sep="\t", flush=True)
    count, usual, wrong, _ = attempt(name, kind, None)
    wrong = collections.Counter(wrong)
    # short calls get all the USES at every point, in long ones three in turn
    passes = min(len(USES), max(3, MOST_ATTEMPTS // max(count, 1))) if kind == "other" else 1
    for extra in range(passes):
        for target in range(0, count, max(1, count // MOST_POINTS)):
            print("AT", name, f"point {target} of {count}", sep="\t", flush=True)
            _, outcome, now_wrong, where = attempt(name, kind, target, extra)
            wrong.update(f"{w} after {where}" for w in now_wrong)
            if not acceptable(name, kind, outcome, usual):
                wrong[f"{outcome} after {where or f'point {target}'}"] += 1
    return count * passes, [f"{w} ({n}x)" if n > 1 else w for w, n in wrong.items()]


def child():
    # makes the calls it is given and says where it is, so that a crash or a hang has a place
    global vs, policy, local, hooks, gil, outliving
    logging.disable(logging.CRITICAL)
    import vapoursynth as vs
    warnings.simplefilter("ignore")
    hooks = sys.modules.get("vapoursynth.vapoursynth", vs)
    if not hasattr(hooks, "_inject_arm"):
        hooks = None
    gil = getattr(sys, "_is_gil_enabled", lambda: True)()
    outliving = []      # what the core says about filters that are left when it is freed

    class Policy(vs.EnvironmentPolicy):
        current = threading.local()

        def on_policy_registered(self, api):
            self.api = api

        def get_current_environment(self):
            return getattr(self.current, "env", None)

        def set_environment(self, env):
            previous = self.get_current_environment()
            self.current.env = env
            return previous

    policy = Policy()
    policy.current.env = None
    vs.register_policy(policy)
    local = vs.Local()
    for name in args.calls:
        count, wrong = try_states(name) if args.kinds[0] == "states" else try_points(name, args.kinds[0])
        for w in wrong:
            print("WRONG", name, w, sep="\t")
        print("DONE", name, count, sep="\t", flush=True)


def run(kind, names, environment):
    # a batch goes on in a new process after a crash or a hang, without the call it happened in
    points = 0
    wrong = []
    names = list(names)
    while names:
        command = [sys.executable, os.path.abspath(__file__), "--child", kind, *(["--gpu"] if args.gpu else []), "--calls", *names]
        p = subprocess.run(command, capture_output=True, text=True, errors="replace", env=environment,
                           creationflags=getattr(subprocess, "BELOW_NORMAL_PRIORITY_CLASS", 0))
        place = f"{names[0]}, at the start"
        for line in p.stdout.splitlines():
            what, *rest = line.split("\t")
            if what == "DONE":
                points += int(rest[1])
                names.remove(rest[0])
                place = f"{names[0]}, before it" if names else ""
            elif what == "WRONG":
                wrong.append(": ".join(rest))
            elif what == "AT":
                place = ", ".join(rest)
            else:
                # which use of the objects is running
                place = place.split(" in ")[0] + f" in {line.strip()}"
        if not names and p.returncode:
            wrong.append(f"the process ends with {p.returncode & 0xffffffff:#x} after its last call")
        if names:
            how = "hangs" if "Timeout (" in p.stderr or p.returncode == 9 else f"ends the process with {p.returncode & 0xffffffff:#x}"
            stack = [line.strip() for line in p.stderr.splitlines() if line.strip()]
            wrong.append(f"{place} {how}" + "".join(f"\n        {line}" for line in stack[:args.stack]))
            names.remove(place.split(", ")[0])
    return points, wrong


def main():
    global args
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("kinds", nargs="*", help=", ".join(KINDS))
    parser.add_argument("--calls", nargs="+", help="only these, or those that begin with one of these and a dot")
    parser.add_argument("--workers", type=int, default=max(1, (os.cpu_count() or 2) * 3 // 4))
    parser.add_argument("--gpu", action="store_true", help="the calls that need one, with three workers")
    parser.add_argument("--stack", type=int, default=12, help="how many lines of a crash or hang to print")
    parser.add_argument("--instrument", metavar="DIRECTORY")
    parser.add_argument("--child", action="store_true", help=argparse.SUPPRESS)
    args = parser.parse_args()
    if args.gpu:
        CALLS.clear()
        CALLS.update(GPU_CALLS)
    if args.instrument:
        return instrument(args.instrument)
    if args.child:
        return child()
    unknown = [kind for kind in args.kinds if kind not in KINDS]
    if unknown:
        parser.error(f"there is no {unknown[0]}, only {', '.join(KINDS)}")
    environment = dict(os.environ, PYTHONDONTWRITEBYTECODE="1")
    workers = min(args.workers, 3) if args.gpu else args.workers
    if not args.gpu:
        environment.update(VK_DRIVER_FILES="/none", VK_ICD_FILENAMES="/none")
    failed = False
    for kind in args.kinds or KINDS:
        names = [name for name in CALLS if not args.calls or name in args.calls or name.split(".")[0] in args.calls]
        if kind == "destroy":
            of_frames = [n for n in names if n.split(".")[0] in ("frame", "writable", "audio_frame", "writable_audio")]
            names = [n for n in names if n != "destroy_environment"] + [n + " closed" for n in of_frames]
        start = time.monotonic()
        with ThreadPoolExecutor(workers) as pool:
            batches = [names[i::workers * 2] for i in range(workers * 2)]
            results = list(pool.map(lambda batch: run(kind, batch, environment), batches))
        wrong = sorted(w for _, ws in results for w in ws)
        points = sum(n for n, _ in results)
        print(f"{kind}: {len(names)} calls, {points} points, {len(wrong)} wrong, {time.monotonic() - start:.0f} s", flush=True)
        for w in wrong:
            print("   ", w, flush=True)
        failed = failed or bool(wrong)
    return int(failed)


if __name__ == "__main__":
    sys.exit(main())
