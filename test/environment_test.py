import contextlib
import copy
import ctypes
import gc
import io
import multiprocessing
import pickle
import signal
import sys
import threading
import time
import traceback
import types
import unittest
import unittest.mock
import weakref
from threading import Lock

import vapoursynth as vs


class StubPolicy(vs.EnvironmentPolicy):
    # The current environment is kept per thread, as the policy contract describes it and as
    # VSScript's policy keeps it. The module switches environments around every callback it runs
    # on a worker thread, restoring what it found there afterwards. With one environment shared
    # by all threads, a worker that entered while the main thread was still inside a use() block
    # saved that environment, and restored it after the main thread had left: the policy then
    # held a strong reference past teardown, and the collection checks failed at random.
    def __init__(self) -> None:
        self._local = threading.local()
        self._api = None

    def on_policy_registered(self, special_api):
        self._api = special_api
        self._local = threading.local()

    def on_policy_cleared(self):
        assert self._api is not None
        self._local = threading.local()

    def get_current_environment(self):
        return getattr(self._local, "current", None)

    def set_environment(self, environment):
        previous = getattr(self._local, "current", None)
        self._local.current = environment
        return previous


@contextlib.contextmanager
def _with_policy():
    pol = StubPolicy()
    vs.register_policy(pol)
    try:
        yield pol
    finally:
        pol._api.unregister_policy()


@contextlib.contextmanager
def _holding(lock, *threads):
    # For tests that hold the lock a frame request blocks on. However the block exits, the lock
    # is released and the threads that were started are joined. A failed check that left it held
    # would hang the run instead of failing it: the blocked request never completes, and neither
    # does a teardown waiting for it, nor the test process.
    lock.acquire()
    try:
        yield
    finally:
        lock.release()
        for thread in threads:
            if thread.ident is not None:
                thread.join()


test_functions = {}
counter = 0


def _wrap_with(ident):
    func = test_functions[ident]
    return func(EnvironmentTest())


# How long one test may run in its process, and how long that process then gets to exit. Every
# test takes seconds at most; the margins are for slow CI runners.
SUBPROCESS_TEST_TIMEOUT = 120
SUBPROCESS_EXIT_TIMEOUT = 30


def rounds(most, least=1, seconds=5):
    # numbers rounds that start threads, which can take a hundred times as long on a busy machine
    end = time.monotonic() + seconds
    for n in range(most):
        if n >= least and time.monotonic() > end:
            break
        yield n


class _RemoteTraceback(Exception):
    # The test process's traceback, attached as the cause of the exception raised here again, the
    # way concurrent.futures shows one.
    def __str__(self):
        return self.args[0]


def _run_in_subprocess(ident, conn):
    try:
        _wrap_with(ident)
        outcome = None
    except BaseException as e:
        remote = "".join(traceback.format_exception(e))
        try:
            pickle.dumps(e)
        except Exception:
            e = RuntimeError(f"{type(e).__name__}: {e}")
        outcome = (e, remote)
    conn.send(outcome)
    conn.close()


def subprocess_runner(func):
    global counter
    my_counter = counter
    counter += 1
    test_functions[my_counter] = func

    def _wrapper(self):
        # Each test runs in a fresh process, against a deadline: a hang, whether a deadlock in
        # VapourSynth or a thread left waiting for good, fails the test instead of stalling the
        # whole run. A process that misses its deadline, or does not exit after reporting, is
        # killed rather than waited for. What the test raised is raised here again, so failures,
        # errors and skips are reported as before.
        ctx = multiprocessing.get_context("spawn")
        receiver, sender = ctx.Pipe(duplex=False)
        proc = ctx.Process(target=_run_in_subprocess, args=(my_counter, sender), daemon=True)
        proc.start()
        sender.close()
        outcome = None
        finished = reported = False
        try:
            # True once the result arrives, or the process dies without sending one
            finished = receiver.poll(SUBPROCESS_TEST_TIMEOUT)
            if finished:
                try:
                    outcome = receiver.recv()
                    reported = True
                except EOFError:
                    pass
                proc.join(SUBPROCESS_EXIT_TIMEOUT)
        finally:
            lingering = proc.is_alive()
            if lingering:
                proc.kill()
            proc.join()
            receiver.close()

        if not finished:
            self.fail(f"did not finish within {SUBPROCESS_TEST_TIMEOUT} s, its process was killed")
        if not reported:
            self.fail(f"its process exited with code {proc.exitcode} before reporting a result")
        if outcome is not None:
            exc, remote = outcome
            raise exc from _RemoteTraceback(remote)
        if lingering:
            self.fail(f"passed, but its process did not exit within {SUBPROCESS_EXIT_TIMEOUT} s and was killed")

    return _wrapper


class AnObject:
    pass


class EnvironmentTest(unittest.TestCase):
    @subprocess_runner
    def test_environment_can_retrieve_api(self):
        with _with_policy() as pol:
            _version = vs.__api_version__
            self.assertIsNotNone(pol._api.get_vapoursynth_api((_version.api_major << 16) | _version.api_minor))

    @subprocess_runner
    def test_environment_can_retrieve_core_ptr(self):
        with _with_policy() as pol:
            env = pol._api.create_environment()
            # the core is created on demand by this call, and the pointer must be the
            # live core's, stable across calls and usable right away
            ptr = pol._api.get_core_ptr(env)
            self.assertNotEqual(ptr.value, 0)
            self.assertEqual(ptr.value, pol._api.get_core_ptr(env).value)
            with pol._api.wrap_environment(env).use():
                vs.core.std.BlankClip(width=16, height=16, length=1).get_frame(0)

    @subprocess_runner
    def test_environment_use_unsets_environment_on_exit(self):
        with _with_policy() as pol:
            env = pol._api.create_environment()
            wrapped = pol._api.wrap_environment(env)

            with self.assertRaises(RuntimeError):
                vs.get_current_environment()

            # comparisons and dunder probes answer per protocol, no environment needed
            self.assertNotEqual(wrapped, None)
            self.assertFalse(hasattr(vs.Local(), "__deepcopy__"))
            self.assertFalse(hasattr(vs.core, "__deepcopy__"))
            self.assertIn("core", dir(vs.core))

            with wrapped.use():
                self.assertEqual(vs.get_current_environment(), wrapped)

            with self.assertRaises(RuntimeError):
                vs.get_current_environment()

    @subprocess_runner
    def test_environment_use_restores_environment_on_exit(self):
        with _with_policy() as pol:
            env1 = pol._api.create_environment()
            wrapped1 = pol._api.wrap_environment(env1)

            env2 = pol._api.create_environment()
            wrapped2 = pol._api.wrap_environment(env2)

            with wrapped1.use():
                ce1 = vs.get_current_environment()

                with wrapped2.use():
                    self.assertNotEqual(ce1, vs.get_current_environment())

                self.assertEqual(ce1, vs.get_current_environment())

    @subprocess_runner
    def test_policy_clearing_runs_callbacks(self):
        f1_run = [False]

        def f1():
            f1_run[0] = True

        f2_run = [False]

        def f2():
            f2_run[0] = True

        with _with_policy() as pol:
            env = pol._api.create_environment()
            wrapped = pol._api.wrap_environment(env)

            with wrapped.use():
                vs.register_on_destroy(f1)
                vs.register_on_destroy(f2)
                vs.unregister_on_destroy(f1)

        self.assertFalse(f1_run[0])
        self.assertTrue(f2_run[0])

        f1_run = [False]
        f2_run = [False]

        with _with_policy() as pol:
            env = pol._api.create_environment()
            wrapped = pol._api.wrap_environment(env)

            with wrapped.use():
                vs.register_on_destroy(f1)

        self.assertTrue(f1_run[0])
        self.assertFalse(f2_run[0])

    @subprocess_runner
    def test_environment_destruction_runs_callbacks(self):
        f1_run = [False]

        def f1():
            f1_run[0] = True

        f2_run = [False]

        def f2():
            f2_run[0] = True

        with _with_policy() as pol:
            env = pol._api.create_environment()
            wrapped = pol._api.wrap_environment(env)

            with wrapped.use():
                vs.register_on_destroy(f1)
                vs.register_on_destroy(f2)
                vs.unregister_on_destroy(f1)

            pol._api.destroy_environment(env)

            self.assertFalse(f1_run[0])
            self.assertTrue(f2_run[0])

            f1_run = [False]
            f2_run = [False]

            env = pol._api.create_environment()
            wrapped = pol._api.wrap_environment(env)

            with wrapped.use():
                vs.register_on_destroy(f1)

            pol._api.destroy_environment(env)

            self.assertTrue(f1_run[0])
            self.assertFalse(f2_run[0])

    @subprocess_runner
    def test_environment_warns_against_resource_leaks(self):
        with _with_policy() as pol:
            env = pol._api.create_environment()

            with self.assertWarnsRegex(RuntimeWarning, "An environment is getting collected"):
                env = None
                gc.collect()

    @subprocess_runner
    def test_locals_store_data_between_envs(self):
        local = vs.Local()

        with _with_policy() as pol:
            env1 = pol._api.create_environment()
            wrapped1 = pol._api.wrap_environment(env1)

            env2 = pol._api.create_environment()
            wrapped2 = pol._api.wrap_environment(env2)

            with wrapped1.use():
                with self.assertRaises(AttributeError):
                    local.hello

            with wrapped2.use():
                local.hello = 5

            with wrapped1.use():
                local.hello = 1

            with wrapped2.use():
                self.assertEqual(local.hello, 5)

            with wrapped1.use():
                self.assertEqual(local.hello, 1)

            with wrapped1.use():
                del local.hello

            with wrapped2.use():
                self.assertEqual(local.hello, 5)

            with wrapped1.use():
                with self.assertRaises(AttributeError):
                    local.hello

    @subprocess_runner
    def test_locals_differ_from_each_other(self):
        local1 = vs.Local()
        local2 = vs.Local()

        with _with_policy() as pol:
            env = pol._api.create_environment()
            wrapped = pol._api.wrap_environment(env)

            with wrapped.use():
                local1.a = 5
                local2.a = 6

                self.assertEqual(local1.a, 5)
                self.assertEqual(local2.a, 6)

    @subprocess_runner
    def test_locals_store_data_between_envs(self):
        local = vs.Local()
        o = AnObject()

        with _with_policy() as pol:
            env = pol._api.create_environment()
            wrapped = pol._api.wrap_environment(env)

            with wrapped.use():
                local.obj = o

            wr = weakref.ref(o)
            del o

            with wrapped.use():
                self.assertIsNotNone(wr())

            pol._api.destroy_environment(env)
            gc.collect()
            gc.collect()
            gc.collect()

            self.assertIsNone(wr())

    @subprocess_runner
    def test_exception_tunneling_and_no_leak(self):
        class CustomException(BaseException):
            pass

        with _with_policy() as pol:
            env = pol._api.create_environment()
            wrapped = pol._api.wrap_environment(env)

            with wrapped.use():
                clip = vs.core.std.BlankClip(width=16, height=16, length=2)

                exc = CustomException("Tunnel test")
                exc_ref = weakref.ref(exc)

                def callback(n, f):
                    raise exc

                modified = clip.std.ModifyFrame(clip, callback)

                with self.assertRaises(CustomException) as ctx:
                    modified.get_frame(0)

                self.assertEqual(str(ctx.exception), "Tunnel test")

                # Clear all references that might hold the exception
                del ctx
                del callback
                del modified
                del clip
                del exc
                gc.collect()
                gc.collect()
                gc.collect()

                self.assertIsNone(exc_ref())

    @subprocess_runner
    def test_environment_invalidation_releases_nodes_and_core(self):
        def modify_func(n, f):
            return f.copy()

        hold_strong_refs = []

        with _with_policy() as pol:
            env = pol._api.create_environment()
            wrapped = pol._api.wrap_environment(env)

            with wrapped.use():
                core = vs.core.core
                clip = core.std.BlankClip(width=16, height=16, length=2)
                clip = core.std.ModifyFrame(clip, clip, modify_func)
                frame = clip.get_frame(0)
                hold_strong_refs.append(core)
                hold_strong_refs.append(clip)
                hold_strong_refs.append(frame)
                blank_clip = core.std.BlankClip
                std_plugin = core.std
                plugin_iter = core.plugins()
                func_iter = std_plugin.functions()

                # Track weak references to verify garbage collection later
                core_ref = weakref.ref(core)
                clip_ref = weakref.ref(clip)
                frame_ref = weakref.ref(frame)

                self.assertIsNotNone(core_ref())
                self.assertIsNotNone(clip_ref())
                self.assertIsNotNone(frame_ref())

            # Now, destroy the environment
            pol._api.destroy_environment(env)
            del env

            # Any subsequent access to core or clip should raise vs.Error
            with self.assertRaises(vs.Error) as ctx1:
                clip.get_frame(0)
            self.assertIn("Use of invalidated VideoNode", str(ctx1.exception))

            with self.assertRaisesRegex(AttributeError, "Use of invalidated VideoNode"):
                clip.std

            # comparisons and hashing fall back to identity instead of raising
            self.assertEqual(hash(clip), hash(clip))
            self.assertIn(clip, [clip])
            self.assertNotEqual(clip, frame)

            # every accessor that reaches the core must refuse the same way, never crash
            for access in (lambda: list(core.plugins()), lambda: core.core_version,
                           lambda: clip.node_name, lambda: clip.timings, lambda: clip.dependencies,
                           lambda: next(clip.frames()), lambda: clip[0], lambda: clip[::-1],
                           lambda: clip + clip, lambda: clip * 2,
                           lambda: blank_clip(width=16, height=16, length=1)):
                with self.assertRaises(vs.Error):
                    access()

            # representations and completion degrade instead of raising
            self.assertIn("invalidated", repr(core))
            self.assertIn("invalidated", str(core))
            self.assertIn("invalidated", repr(std_plugin))
            self.assertEqual(dir(std_plugin), [])
            self.assertIsInstance(dir(core), list)
            self.assertIsInstance(dir(clip), list)

            # listings taken before the teardown were snapshotted and still iterate
            self.assertTrue(list(plugin_iter))
            self.assertTrue(list(func_iter))

            # invalidated objects handed to a live core are refused by the argument
            # conversion instead of reaching the core as NULL
            env2 = pol._api.create_environment()
            with pol._api.wrap_environment(env2).use():
                with self.assertRaisesRegex(vs.Error, "Use of invalidated VideoNode"):
                    vs.core.std.Crop(clip, left=1)
                writable = vs.core.std.BlankClip(width=16, height=16, length=1).get_frame(0).copy()
                with self.assertRaisesRegex(RuntimeError, "already been released"):
                    writable.props["_Alpha"] = frame
            pol._api.destroy_environment(env2)

            with self.assertRaises(vs.Error) as ctx2:
                core.num_threads
            self.assertIn("Use of invalidated Core", str(ctx2.exception))

            gc.collect()
            gc.collect()
            gc.collect()

            self.assertIsNone(wrapped.env())
            self.assertIsNotNone(core_ref())
            self.assertIsNotNone(clip_ref())
            self.assertIsNotNone(frame_ref())

    @subprocess_runner
    def test_environment_waits_for_futures(self):
        lock = Lock()
        running = False

        def check_running(func):
            def wrapper(n, f):
                nonlocal running
                running = True
                r = func(n, f)
                running = False
                return r
            return wrapper

        @check_running
        def modify_func(n, f):
            with lock:
                return f

        with _with_policy() as pol:
            env = pol._api.create_environment()
            wrapped = pol._api.wrap_environment(env)
            thread = threading.Thread(target=lambda: pol._api.destroy_environment(env))

            with _holding(lock, thread):
                with wrapped.use():
                    core = vs.core.core
                    clip = core.std.BlankClip(width=16, height=16, length=2)
                    clip = core.std.ModifyFrame(clip, clip, modify_func)
                    fut = clip.get_frame_async(0)

                    fut_ref = weakref.ref(fut)
                    self.assertIsNotNone(fut_ref())

                thread.start()
                thread.join(0.25)

                gc.collect()
                gc.collect()
                gc.collect()

                # Environment should still be alive because wait_futures blocks destroy_environment
                # until the pending future resolves.
                self.assertIsNotNone(wrapped.env())
                self.assertTrue(running)

            # The future should have resolved successfully.
            self.assertFalse(running)
            self.assertIsNotNone(fut_ref())
            self.assertIsNone(fut_ref().exception())
            self.assertIsInstance(fut_ref().result(), vs.VideoFrame)

            del env
            gc.collect()
            gc.collect()
            gc.collect()

            self.assertIsNone(wrapped.env())

    @subprocess_runner
    def test_environment_refuses_requests_during_destruction(self):
        lock = Lock()

        def modify_func(n, f):
            with lock:
                return f

        with _with_policy() as pol:
            env = pol._api.create_environment()
            wrapped = pol._api.wrap_environment(env)
            thread = threading.Thread(target=lambda: pol._api.destroy_environment(env))

            with _holding(lock, thread):
                with wrapped.use():
                    core = vs.core.core
                    clip = core.std.BlankClip(width=16, height=16, length=2)
                    clip = core.std.ModifyFrame(clip, clip, modify_func)
                    tiled = core.std.Invert(clip)
                    fut = clip.get_frame_async(0)

                thread.start()
                thread.join(0.25)

                # destroy_environment is blocked waiting for the first request, and every
                # request made after it claimed the environment must be refused, keyed on
                # the environment owning the node even though none is current here; checked,
                # since the worker blocked in modify_func is inside an environment switch right
                # now. The asynchronous request goes first and with a timeout: both kinds share
                # one admission check, and a synchronous request it let through would block on
                # this lock for good instead of failing.
                self.assertIsNotNone(wrapped.env())
                self.assertIsNone(pol.get_current_environment())
                self.assertIsInstance(clip.get_frame_async(1).exception(timeout=10), vs.Error)
                with self.assertRaisesRegex(vs.Error, "being destroyed"):
                    clip.get_frame(1)
                # these use the node without the GIL as well, so teardown has to know of them too
                with self.assertRaisesRegex(vs.Error, "being destroyed"):
                    tiled.tiled_plan()
                with self.assertRaisesRegex(vs.Error, "being destroyed"):
                    tiled.unit_members

            self.assertIsInstance(fut.result(), vs.VideoFrame)

    @subprocess_runner
    def test_policy_unregistering_itself_during_registration(self):
        class SelfUnregisteringPolicy(StubPolicy):
            def on_policy_registered(self, special_api):
                super().on_policy_registered(special_api)
                special_api.unregister_policy()

        vs.register_policy(SelfUnregisteringPolicy())

        # the registration must end in the plain "no policy" state, from which the
        # standalone policy is still created on demand
        self.assertFalse(vs.has_policy())
        self.assertIsInstance(vs.core.num_threads, int)
        self.assertTrue(vs.has_policy())

    @subprocess_runner
    def test_failed_registration_leaves_no_policy(self):
        class ExplodingPolicy(StubPolicy):
            def on_policy_registered(self, special_api):
                super().on_policy_registered(special_api)
                raise RuntimeError("registration failed")

        class UnregisteringExplodingPolicy(StubPolicy):
            def on_policy_registered(self, special_api):
                super().on_policy_registered(special_api)
                special_api.unregister_policy()
                raise RuntimeError("registration failed")

        for policy_class in (ExplodingPolicy, UnregisteringExplodingPolicy):
            with self.assertRaisesRegex(RuntimeError, "registration failed"):
                vs.register_policy(policy_class())

            self.assertFalse(vs.has_policy())

            with _with_policy():
                self.assertTrue(vs.has_policy())
            self.assertFalse(vs.has_policy())

    @subprocess_runner
    def test_requests_without_current_environment_complete_and_track(self):
        with _with_policy() as pol:
            env = pol._api.create_environment()
            wrapped = pol._api.wrap_environment(env)

            with wrapped.use():
                clip = vs.core.std.BlankClip(width=16, height=16, length=2)

            # no environment is current here: the request is keyed on the node's own
            # environment, the callback simply runs without switching, and the frames
            # still belong to that environment's teardown
            fut = clip.get_frame_async(0)
            self.assertIsInstance(fut.result(timeout=10), vs.VideoFrame)
            frame = clip.get_frame(1)
            self.assertFalse(frame.closed)

            pol._api.destroy_environment(env)
            self.assertTrue(frame.closed)
            with self.assertRaises(RuntimeError):
                frame.copy()

    @subprocess_runner
    def test_current_environment_waits_for_foreign_requests(self):
        lock = Lock()

        def modify_func(n, f):
            with lock:
                return f

        with _with_policy() as pol:
            env_a = pol._api.create_environment()
            env_b = pol._api.create_environment()
            wrapped_a = pol._api.wrap_environment(env_a)
            wrapped_b = pol._api.wrap_environment(env_b)

            with wrapped_a.use():
                core = vs.core.core
                clip = core.std.BlankClip(width=16, height=16, length=2)
                clip = core.std.ModifyFrame(clip, clip, modify_func)

            thread = threading.Thread(target=lambda: pol._api.destroy_environment(env_b))
            with _holding(lock, thread):
                with wrapped_b.use():
                    fut = clip.get_frame_async(0)

                # the request was made from B on a node owned by A, so destroying B has to
                # wait for it just like destroying A would
                thread.start()
                thread.join(0.25)
                self.assertIsNotNone(wrapped_b.env())
                self.assertTrue(thread.is_alive())

            self.assertIsInstance(fut.result(), vs.VideoFrame)
            pol._api.destroy_environment(env_a)

    @subprocess_runner
    def test_failed_registration_destroys_created_environments(self):
        destroyed = [False]

        def on_destroy():
            destroyed[0] = True

        class CreatingExplodingPolicy(StubPolicy):
            def on_policy_registered(self, special_api):
                super().on_policy_registered(special_api)
                env = special_api.create_environment()
                with special_api.wrap_environment(env).use():
                    vs.register_on_destroy(on_destroy)
                raise RuntimeError("registration failed")

        with self.assertRaisesRegex(RuntimeError, "registration failed"):
            vs.register_policy(CreatingExplodingPolicy())

        self.assertTrue(destroyed[0])
        self.assertFalse(vs.has_policy())

    @subprocess_runner
    def test_invoking_without_environment_does_not_leak(self):
        messages = []

        with _with_policy() as pol:
            env = pol._api.create_environment()
            wrapped = pol._api.wrap_environment(env)

            with wrapped.use():
                core = vs.core.core
                core.add_log_handler(lambda level, msg: messages.append(msg))

            # invoking with no current environment cannot hand back a node and fails,
            # but the filter instance it created must still be released with the map
            with self.assertRaisesRegex(vs.Error, "No environment is currently activated"):
                core.std.BlankClip(width=16, height=16, length=1)
            self.assertIn("Uninitialized", str(vs.core))

            pol._api.destroy_environment(env)

        self.assertFalse([m for m in messages if "filter instance" in m], messages)

    @subprocess_runner
    def test_interrupted_arguments_are_let_go_of(self):
        def interrupted(error):
            # converted after the other arguments, which are in the map then
            yield clip
            raise error

        messages = []
        with _with_policy() as pol:
            for error in (KeyboardInterrupt, SystemExit, ValueError):
                env = pol._api.create_environment()
                with pol._api.wrap_environment(env).use():
                    core = vs.core.core
                    core.add_log_handler(lambda level, message: messages.append(message))
                    clip = core.std.BlankClip(width=16, height=16, length=1)
                    with self.assertRaises(error):
                        core.std.MaskedMerge(clip, clip, interrupted(error))
                pol._api.destroy_environment(env)
        self.assertEqual([m for m in messages if "filter instance" in m], [])

    @subprocess_runner
    def test_any_text_can_be_logged(self):
        messages = []
        with _with_policy() as pol:
            env = pol._api.create_environment()
            with pol._api.wrap_environment(env).use():
                vs.core.core.add_log_handler(lambda level, message: messages.append(message))
                # as in the name of a file that isn't valid text
                vs.core.log_message(vs.MESSAGE_TYPE_INFORMATION, "skipping \udcff.txt")
            pol._api.destroy_environment(env)
        self.assertIn("skipping \\udcff.txt", messages)

    @subprocess_runner
    def test_output_rejects_mismatched_alpha(self):
        with _with_policy() as pol:
            env = pol._api.create_environment()
            wrapped = pol._api.wrap_environment(env)

            with wrapped.use():
                clip = vs.core.std.BlankClip(width=16, height=16, length=1, format=vs.GRAY8)
                alpha = vs.core.std.BlankClip(width=16, height=16, length=1, format=vs.GRAY16)
                with self.assertRaisesRegex(ValueError, "same dimensions and bit depth"):
                    vs.core.std.ClipToProp(clip, alpha).output(io.BytesIO())

                alpha = vs.core.std.BlankClip(width=32, height=16, length=1, format=vs.GRAY8)
                with self.assertRaisesRegex(ValueError, "same dimensions and bit depth"):
                    vs.core.std.ClipToProp(clip, alpha).output(io.BytesIO())

                alpha = vs.core.std.BlankClip(width=16, height=16, length=1, format=vs.GRAY8)
                out = io.BytesIO()
                vs.core.std.ClipToProp(clip, alpha).output(out)
                self.assertEqual(len(out.getvalue()), 16 * 16 * 2)

    @subprocess_runner
    def test_frame_props_keep_embedded_nul(self):
        with _with_policy() as pol:
            env = pol._api.create_environment()
            with pol._api.wrap_environment(env).use():
                frame = vs.core.std.BlankClip(width=16, height=16, length=1).get_frame(0).copy()
                frame.props["text"] = "a\0b"
                self.assertEqual(frame.props["text"], "a\0b")
            pol._api.destroy_environment(env)

    @subprocess_runner
    def test_create_video_frame_validates_dimensions(self):
        with _with_policy() as pol:
            env = pol._api.create_environment()
            with pol._api.wrap_environment(env).use():
                # zero or negative sizes abort the process in the core and unaligned
                # ones yield frames no node may carry, so both are refused up front
                for width, height in ((0, 16), (16, -1), (15, 16), (16, 15)):
                    with self.assertRaises(ValueError):
                        vs.core.create_video_frame(vs.YUV420P8, width, height)
                frame = vs.core.create_video_frame(vs.YUV420P8, 16, 16)
                self.assertEqual((frame.width, frame.height), (16, 16))
            pol._api.destroy_environment(env)

    @subprocess_runner
    def test_frame_props_iteration_survives_close(self):
        with _with_policy() as pol:
            env = pol._api.create_environment()
            with pol._api.wrap_environment(env).use():
                frame = vs.core.std.BlankClip(width=16, height=16, length=1).get_frame(0).copy()
                frame.props["a"] = 1
                frame.props["b"] = 2
                expected = sorted(frame.props)
                keys = iter(frame.props)
                frame.close()
                self.assertEqual(sorted(keys), expected)
                self.assertLessEqual({"a", "b"}, set(expected))
            pol._api.destroy_environment(env)

    @subprocess_runner
    def test_frame_can_be_closed_while_others_read_it(self):
        # what is reading the frame keeps it until it is done, everything after that finds it closed
        def read(frame, started, ended):
            started.wait()
            try:
                while True:
                    self.assertEqual(bytes(frame[0]), b"\x07" * 1024)
                    self.assertEqual(frame.props["a"], [1, 2, 3])
                    self.assertEqual((len(frame), "b" in frame.props), (3, False))
            except RuntimeError as e:
                ended.append(str(e))

        sys.setswitchinterval(1e-5)
        with _with_policy() as pol:
            env = pol._api.create_environment()
            with pol._api.wrap_environment(env).use():
                clip = vs.core.std.BlankClip(format=vs.YUV444P8, width=32, height=32, length=100, color=[7] * 3).std.SetFrameProps(a=[1, 2, 3])
                for n in rounds(100):
                    frame, started, ended = clip.get_frame(n), threading.Barrier(4), []
                    threads = [threading.Thread(target=read, args=(frame, started, ended)) for _ in range(3)]
                    for thread in threads:
                        thread.start()
                    started.wait()
                    time.sleep(0.0002 * (n % 4))
                    frame.close()
                    for thread in threads:
                        thread.join()
                    self.assertEqual(ended, ["The Frame has already been released."] * 3)
            pol._api.destroy_environment(env)

    @subprocess_runner
    def test_frame_copies_do_not_get_later_writes(self):
        # a plane is only made the frame's own once, and what was got before that is still written to
        with _with_policy() as pol:
            env = pol._api.create_environment()
            with pol._api.wrap_environment(env).use():
                source = vs.core.std.BlankClip(format=vs.YUV420P8, width=16, height=16, length=1, color=[10, 20, 30]).get_frame(0)
                frame = source.copy()
                view = frame[0]
                view[0, 0] = 1
                next(frame.readchunks())
                pointer = ctypes.cast(frame.get_write_ptr(1), ctypes.POINTER(ctypes.c_uint8))
                copy = frame.copy()
                view[0, 0] = 2
                frame[0][1, 1] = 3
                pointer[0] = 4
                copy[2][0, 0] = 5
                self.assertEqual((copy[0][0, 0], copy[0][1, 1], copy[1][0, 0], copy[2][0, 0]), (1, 10, 20, 5))
                self.assertEqual((frame[0][0, 0], frame[0][1, 1], frame[1][0, 0], frame[2][0, 0]), (2, 3, 4, 30))
                self.assertEqual((source[0][0, 0], source[0][1, 1], source[1][0, 0], source[2][0, 0]), (10, 10, 20, 30))

                for write in (lambda frame, value: frame[0].__setitem__(0, value),
                              lambda frame, value: ctypes.cast(frame.get_write_ptr(0), ctypes.POINTER(ctypes.c_int16)).__setitem__(0, value)):
                    audio = vs.core.std.BlankAudio(length=100).get_frame(0).copy()
                    write(audio, 1)
                    channel = audio[1]
                    copy = audio.copy()
                    write(audio, 2)
                    channel[0] = 3
                    self.assertEqual((copy[0][0], copy[1][0], audio[0][0], audio[1][0]), (1, 0, 2, 3))
            pol._api.destroy_environment(env)

    @subprocess_runner
    def test_threads_can_write_to_one_plane_of_a_copy(self):
        # the first of them makes the plane the copy's own, which the others have to wait for
        with _with_policy() as pol:
            env = pol._api.create_environment()
            with pol._api.wrap_environment(env).use():
                source = vs.core.std.BlankClip(format=vs.GRAY8, width=256, height=256, length=1, color=7).get_frame(0)
            for _ in rounds(150):
                copy, started = source.copy(), threading.Barrier(4)

                def write(row, copy=copy, started=started):
                    started.wait()
                    if row == 0:
                        copy.get_write_ptr(0)
                    copy[0][row, 0] = row

                threads = [threading.Thread(target=write, args=(row,)) for row in range(4)]
                for thread in threads:
                    thread.start()
                for thread in threads:
                    thread.join()
                self.assertEqual([copy[0][row, 0] for row in range(5)], [0, 1, 2, 3, 7])
                self.assertEqual([source[0][row, 0] for row in range(5)], [7] * 5)
            pol._api.destroy_environment(env)

    @subprocess_runner
    def test_threads_can_use_the_properties_of_one_frame(self):
        # setting one used to change the others' map under them, also with a GIL, and two threads
        # setting the same one could end up with the values of both
        failed = []

        def repeat(use):
            try:
                while time.monotonic() < end:
                    use()
            except BaseException as e:
                failed.append(repr(e))

        def set_frames():
            props["frames"] = [inner, inner, inner]
            del props["frames"]

        def read():
            self.assertIn(props["value"], ([1, 2], "text"))
            self.assertEqual(props["fixed"], [1.5, 2.5])
            self.assertLessEqual(set(props), {"value", "fixed", "frames", "often", "_DurationNum", "_DurationDen"})
            with contextlib.suppress(KeyError):
                self.assertEqual(len(props["frames"]), 3)

        def look_up():
            # finding a property and reading it are two steps
            self.assertIn(props.get("often", 0), (0, 1))
            self.assertIn(props.pop("often", 0), (0, 1))
            self.assertEqual(props.setdefault("often", 1), 1)

        sys.setswitchinterval(1e-5)
        with _with_policy() as pol:
            env = pol._api.create_environment()
            with pol._api.wrap_environment(env).use():
                inner = vs.core.std.BlankClip(width=16, height=16, length=1).get_frame(0)
            props = inner.copy().props
            props["value"], props["fixed"] = [1, 2], [1.5, 2.5]
            end = time.monotonic() + 1
            others = inner.copy().props
            uses = (lambda: props.__setitem__("value", [1, 2]), lambda: props.__setitem__("value", "text"), set_frames, read, read, look_up, look_up,
                    others.clear, lambda: others.update(a=1, b=2), lambda: others.pop("a", None))
            threads = [threading.Thread(target=repeat, args=(use,)) for use in uses]
            for thread in threads:
                thread.start()
            for thread in threads:
                thread.join()
            del props, others, uses, inner
            pol._api.destroy_environment(env)
        self.assertEqual(failed, [])

    @subprocess_runner
    def test_log_handlers_do_not_keep_others_from_the_core(self):
        done = threading.Event()
        seen = []

        def handler(level, message):
            if message == "look":
                threading.Thread(target=lambda: (core.num_threads, done.set())).start()
                # not waited for, since that would let the thread go on whatever this one has locked
                end = time.monotonic() + 3
                while not done.is_set() and time.monotonic() < end:
                    pass
                seen.append(done.is_set())

        with _with_policy() as pol:
            env = pol._api.create_environment()
            with pol._api.wrap_environment(env).use():
                core = vs.core.core
                core.add_log_handler(handler)
                core.log_message(vs.MESSAGE_TYPE_INFORMATION, "look")
            pol._api.destroy_environment(env)
        self.assertEqual(seen, [True])

    @subprocess_runner
    def test_exceptions_in_callbacks_are_reported(self):
        # also on the core's own threads, which give up their Python state after each callback; with
        # this flag they log a message for every frame
        def handler(level, message):
            if message.startswith("FrameData"):
                raise ValueError("from the handler")

        def function(n):
            raise ValueError("no file \udcff")

        reported = []
        with _with_policy() as pol, unittest.mock.patch("sys.unraisablehook", lambda info: reported.append(repr(info.exc_value))):
            for install in (lambda: vs.core.core.add_log_handler(handler), lambda: pol._api.set_logger(env, handler)):
                env = pol._api.create_environment(int(vs.CoreCreationFlags.ENABLE_FRAME_REF_DEBUG))
                with pol._api.wrap_environment(env).use():
                    install()
                    clip = vs.core.std.BlankClip(width=16, height=16, length=1)
                    clip.get_frame(0).close()
                    # an error text that utf-8 has no encoding for
                    with self.assertRaisesRegex(vs.Error, r"ValueError: no file \\udcff"):
                        vs.core.std.FrameEval(clip, function).get_frame(0)
                pol._api.destroy_environment(env)
                self.assertEqual(set(reported), {repr(ValueError("from the handler"))})
                reported.clear()

    @subprocess_runner
    def test_objects_in_locals_can_use_the_module_when_they_go(self):
        # that is during the teardown, which must not hold a lock these need
        local = vs.Local()
        raised = []

        class User:
            def __init__(self, use):
                self.use = use

            def __del__(self):
                try:
                    self.use()
                except (vs.Error, AttributeError) as e:
                    raised.append(str(e))

        with _with_policy() as pol:
            env = pol._api.create_environment()
            with pol._api.wrap_environment(env).use():
                vs.core.std.BlankClip(width=16, height=16, length=1).set_output(0)
                local.users = [User(lambda: vs.clear_output(0)), User(lambda: local.other), User(lambda: vs.core.num_threads)]
                pol._api.destroy_environment(env)
        self.assertEqual(len(raised), 3)
        for message in raised:
            self.assertIn("destroyed", message)

    @subprocess_runner
    def test_objects_going_with_an_output_can_use_the_outputs(self):
        gone = []

        class Function:
            def __call__(self, n):
                return clip

            def __del__(self):
                vs.clear_output(5)
                gone.append(sorted(vs.get_outputs()))

        with _with_policy() as pol:
            env = pol._api.create_environment()
            with pol._api.wrap_environment(env).use():
                clip = vs.core.std.BlankClip(width=16, height=16, length=1)
                for replace in (lambda: clip.set_output(0), lambda: vs.clear_output(0), vs.clear_outputs):
                    clip.set_output(5)
                    vs.core.std.FrameEval(clip, Function()).set_output(0)
                    replace()
                del replace
            pol._api.destroy_environment(env)
        self.assertEqual(gone, [[0], [], []])

    @subprocess_runner
    def test_objects_going_with_the_environment_can_log(self):
        messages = []

        class Function:
            def __call__(self, n):
                return clip

            def __del__(self):
                core.log_message(vs.MESSAGE_TYPE_WARNING, "going")

        with _with_policy() as pol:
            env = pol._api.create_environment()
            with pol._api.wrap_environment(env).use():
                core = vs.core.core
                core.add_log_handler(lambda level, message: messages.append(message))
                clip = core.std.BlankClip(width=16, height=16, length=1)
                core.std.FrameEval(clip, Function()).set_output(0)
            pol._api.destroy_environment(env)
        self.assertIn("going", messages)

    @subprocess_runner
    def test_nothing_new_outlives_the_environment(self):
        # what another thread makes during the teardown is invalidated with the rest or refused
        makers = (lambda core, clip, frame: frame.copy(), lambda core, clip, frame: core.create_video_frame(vs.GRAY8, 16, 16),
                  lambda core, clip, frame: frame.props["frame"], lambda core, clip, frame: core.std.Invert(clip))
        with _with_policy() as pol:
            for n in rounds(120, len(makers)):
                env = pol._api.create_environment()
                wrapped = pol._api.wrap_environment(env)
                with wrapped.use():
                    core = vs.core.core
                    clip = core.std.BlankClip(width=16, height=16, length=1)
                    frame = clip.get_frame(0).copy()
                    frame.props["frame"] = clip.get_frame(0)
                started, made = threading.Barrier(2), [None]

                def make(make=makers[n % len(makers)], core=core, clip=clip, frame=frame, wrapped=wrapped, started=started, made=made):
                    with wrapped.use():
                        started.wait()
                        with contextlib.suppress(vs.Error, RuntimeError):
                            while True:
                                made[0] = make(core, clip, frame)

                thread = threading.Thread(target=make)
                thread.start()
                started.wait()
                time.sleep(0.0002 * (n % 5))
                pol._api.destroy_environment(env)
                thread.join()
                if isinstance(made[0], vs.VideoNode):
                    with self.assertRaisesRegex(vs.Error, "invalidated"):
                        made[0].node_name
                elif made[0] is not None:
                    self.assertTrue(made[0].closed)

    @subprocess_runner
    def test_everything_belongs_to_the_environment_of_its_core(self):
        # not to the one that happens to be current, which can also be one that is already destroyed
        def function(n):
            return vs.core.std.Invert(clip) if vs.core.core is core else None

        makers = (lambda: core.std.Invert(clip), lambda: core.std.FrameEval(clip, function), lambda: core.create_video_frame(vs.GRAY8, 16, 16),
                  lambda: frame.copy(), lambda: frame.props["frame"], lambda: clip.get_frame(0), lambda: clip.get_frame_async(0).result(),
                  lambda: next(clip.frames()), lambda: evaluated._inputs["eval"](n=0))
        with _with_policy() as pol:
            for state in ("another", "destroyed", "none"):
                for make in makers:
                    env, other = pol._api.create_environment(int(vs.CoreCreationFlags.ENABLE_GRAPH_INSPECTION)), pol._api.create_environment()
                    with pol._api.wrap_environment(env).use():
                        core = vs.core.core
                        clip = core.std.BlankClip(format=vs.GRAY8, width=16, height=16, length=2)
                        evaluated = core.std.FrameEval(clip, function)
                        frame = clip.get_frame(0).copy()
                        frame.props["frame"] = clip.get_frame(1)
                    if state == "none":
                        try:
                            made = make()
                        except vs.Error as e:
                            self.assertIn("No environment is currently activated", str(e))
                            made = None
                    else:
                        with pol._api.wrap_environment(other).use():
                            vs.core.std.BlankClip(width=16, height=16, length=1)
                            if state == "destroyed":
                                pol._api.destroy_environment(other)
                                # still the current one to this policy
                                pol.set_environment(other)
                            made = make()
                    pol._api.destroy_environment(other)
                    if isinstance(made, vs.VideoNode):
                        self.assertEqual(made.get_frame(0).width, 16)
                    elif made is not None:
                        self.assertFalse(made.closed)
                    pol._api.destroy_environment(env)
                    if isinstance(made, vs.VideoNode):
                        with self.assertRaisesRegex(vs.Error, "invalidated"):
                            made.node_name
                    elif made is not None:
                        self.assertTrue(made.closed)

    @subprocess_runner
    def test_frames_can_outlive_a_core_that_lists_them(self):
        with _with_policy() as pol:
            for _ in range(30):
                env = pol._api.create_environment(int(vs.CoreCreationFlags.ENABLE_FRAME_REF_DEBUG))
                with pol._api.wrap_environment(env).use():
                    view = vs.core.std.BlankClip(format=vs.GRAY8, width=16, height=16, length=1, color=3).get_frame(0)[0]
                pol._api.destroy_environment(env)
                self.assertEqual(view[0, 0], 3)
                del view

    @subprocess_runner
    def test_num_threads_below_one_means_automatic(self):
        with _with_policy() as pol:
            env = pol._api.create_environment()
            with pol._api.wrap_environment(env).use():
                core = vs.core.core
                core.num_threads = 0
                automatic = core.num_threads
                self.assertGreaterEqual(automatic, 1)
                core.num_threads = -5
                self.assertEqual(core.num_threads, automatic)
                self.assertEqual(len(list(core.std.BlankClip(width=16, height=16, length=3).frames())), 3)
            pol._api.destroy_environment(env)

    @subprocess_runner
    def test_output_releases_frames_on_error(self):
        messages = []

        def progress(done, total):
            if done == 2:
                raise RuntimeError("stop")

        with _with_policy() as pol:
            env = pol._api.create_environment()
            wrapped = pol._api.wrap_environment(env)

            with wrapped.use():
                core = vs.core.core
                core.add_log_handler(lambda level, msg: messages.append(msg))
                clip = core.std.BlankClip(width=16, height=16, length=16)
                with self.assertRaisesRegex(RuntimeError, "stop"):
                    clip.output(io.BytesIO(), progress_update=progress, prefetch=2)

            # the frames the interrupted output still had in flight were released with
            # its generator, so nothing is left allocated when the core goes away
            pol._api.destroy_environment(env)

        self.assertFalse([m for m in messages if "still allocated" in m or "filter instance" in m], messages)

    @subprocess_runner
    def test_functions_invoke_on_their_own_core(self):
        with _with_policy() as pol:
            env_a = pol._api.create_environment()
            env_b = pol._api.create_environment()
            with pol._api.wrap_environment(env_a).use():
                blank_a = vs.core.std.BlankClip

            with pol._api.wrap_environment(env_b).use():
                # a function captured in A invoked while B is current still runs on A's
                # core and hands back a node that can be used right away
                clip = blank_a(width=16, height=16, length=1)
                self.assertEqual((clip.width, clip.height), (16, 16))
                clip.get_frame(0)

            with self.assertRaisesRegex(vs.Error, "No environment is currently activated"):
                blank_a(width=16, height=16, length=1)

            pol._api.destroy_environment(env_a)
            pol._api.destroy_environment(env_b)

    @subprocess_runner
    def test_get_outputs_keeps_dict_semantics(self):
        with _with_policy() as pol:
            env = pol._api.create_environment()
            wrapped = pol._api.wrap_environment(env)

            with wrapped.use():
                clip = vs.core.std.BlankClip(width=16, height=16, length=1)
                outputs = vs.get_outputs()
                keys = outputs.keys()

                self.assertEqual(outputs, {})
                clip.set_output(3)

                # live views and dict equality, what a read-only view of a dict gives
                self.assertIn(3, keys)
                self.assertEqual(outputs, {3: vs.VideoOutputTuple(clip, None, 0)})
                self.assertIs(vs.get_output(3).clip, clip)
                with self.assertRaises(TypeError):
                    outputs[3] = clip

                vs.clear_output(3)
                self.assertNotIn(3, keys)
                self.assertEqual(vs.get_outputs(), {})


class ShortWriteSink(io.RawIOBase):
    """A raw stream that takes at most seven bytes per write, as a raw file may."""

    def __init__(self):
        super().__init__()
        self.data = bytearray()

    def writable(self):
        return True

    def write(self, b):
        b = bytes(b)[:7]
        self.data += b
        return len(b)


class OutputStreamTest(unittest.TestCase):
    def test_video_output_completes_short_writes(self):
        clip = vs.core.std.BlankClip(format=vs.GRAY8, width=8, height=8, length=2, color=[7])
        sink = ShortWriteSink()
        clip.output(sink)
        self.assertEqual(bytes(sink.data), bytes([7]) * 128)

    def test_audio_output_completes_short_writes(self):
        clip = vs.core.std.BlankAudio(channels=[vs.FRONT_LEFT, vs.FRONT_RIGHT], bits=16, length=16)
        sink = ShortWriteSink()
        clip.output(sink)
        self.assertEqual(len(sink.data), 16 * 2 * 2)


@contextlib.contextmanager
def _slow_clip(delay=0.02):
    # its frame function counts what is asked for and knows how many are being made
    made = types.SimpleNamespace(count=0, running=0)

    def function(n):
        made.count += 1
        made.running += 1
        time.sleep(delay)
        made.running -= 1
        if n == 5:
            raise ValueError("this one fails")
        return blank

    with _with_policy() as pol:
        env = pol._api.create_environment()
        with pol._api.wrap_environment(env).use():
            blank = vs.core.std.BlankClip(format=vs.GRAY8, width=16, height=16, length=200)
            yield vs.core.std.FrameEval(blank, function), made
        pol._api.destroy_environment(env)


class FramesTest(unittest.TestCase):
    @subprocess_runner
    def test_ends_with_the_iterator(self):
        # without waiting for the garbage collector, which used to keep the frames and filters
        gc.disable()
        with _slow_clip() as (clip, made):
            for _ in clip.frames(prefetch=2, backlog=50):
                break
            dropped = made.count
            before = None
            while made.running or made.count != before:
                before = made.count
                time.sleep(0.1)
            # the requests that were running may not have got to the function yet
            self.assertLessEqual(made.count - dropped, 2)

    @subprocess_runner
    def test_close_waits_for_what_is_running(self):
        with _slow_clip() as (clip, made):
            frames = clip.frames(prefetch=4)
            next(frames)
            frames.close()
            self.assertEqual(made.running, 0)
            self.assertEqual(list(frames), [])
            frames.close()
            # one that was never used has nothing to wait for
            clip.frames().close()
            with self.assertRaises(TypeError):
                copy.copy(clip.frames())

    @subprocess_runner
    def test_an_error_comes_after_the_frames_before_it(self):
        with _slow_clip(0) as (clip, made):
            frames = clip.frames(prefetch=4)
            for _ in range(5):
                self.assertIsInstance(next(frames), vs.VideoFrame)
            with self.assertRaisesRegex(vs.Error, "this one fails"):
                next(frames)
            self.assertEqual(list(frames), [])

    @subprocess_runner
    def test_close_argument_closes_the_previous_frame(self):
        with _slow_clip(0) as (clip, made):
            frames = clip.frames(close=True)
            first, second = next(frames), next(frames)
            self.assertEqual((first.closed, second.closed), (True, False))
            frames.close()
            self.assertTrue(second.closed)
            self.assertFalse(next(clip.frames()).closed)

    @subprocess_runner
    def test_limits_that_are_none(self):
        with _slow_clip(0) as (clip, made):
            for prefetch, backlog in ((None, None), (0, -1), (1, 0), (0.5, 1.5), (10 ** 12, float("inf"))):
                self.assertEqual(len(list(clip[:5].frames(prefetch, backlog))), 5)

    @subprocess_runner
    def test_threads_can_share_an_iterator(self):
        numbers = []

        def take():
            for frame in frames:
                numbers.append(frame.props["N"])

        sys.setswitchinterval(1e-5)
        with _with_policy() as pol:
            env = pol._api.create_environment()
            with pol._api.wrap_environment(env).use():
                blank = vs.core.std.BlankClip(format=vs.GRAY8, width=16, height=16, length=500)
                frames = vs.core.std.FrameEval(blank, lambda n: vs.core.std.SetFrameProps(blank, N=n)).frames()
            threads = [threading.Thread(target=take) for _ in range(4)]
            for thread in threads:
                thread.start()
            for thread in threads:
                thread.join()
            pol._api.destroy_environment(env)
        self.assertEqual(sorted(numbers), list(range(500)))


class DeferredDestroyTest(unittest.TestCase):
    @subprocess_runner
    def test_destroy_from_own_frame_callback(self):
        lock = Lock()

        def modify_func(n, f):
            with lock:
                return f

        with _with_policy() as pol:
            env = pol._api.create_environment()
            wrapped = pol._api.wrap_environment(env)

            seen_alive = []

            def dispose(f):
                # from inside the environment's own frame callback: the call returns at
                # once and hands the teardown to a helper thread
                pol._api.destroy_environment(env)
                seen_alive.append(wrapped.alive)

            with _holding(lock):
                with wrapped.use():
                    core = vs.core.core
                    clip = core.std.BlankClip(width=16, height=16, length=1)
                    clip = core.std.ModifyFrame(clip, clip, modify_func)
                    fut = clip.get_frame_async(0)
                    fut.add_done_callback(dispose)

            self.assertIsInstance(fut.result(timeout=10), vs.VideoFrame)

            for _ in range(200):
                if not wrapped.alive:
                    break
                time.sleep(0.05)
            self.assertFalse(wrapped.alive)
            self.assertEqual(seen_alive, [True])

    @subprocess_runner
    def test_destroy_caller_environment_from_frame_callback(self):
        # a node of one environment requested while another is current: the callback runs in
        # the caller's environment, and destroying that one from inside it must defer as well
        lock = Lock()

        def modify_func(n, f):
            with lock:
                return f

        with _with_policy() as pol:
            owner = pol._api.create_environment()
            caller = pol._api.create_environment()
            wrapped_caller = pol._api.wrap_environment(caller)

            with pol._api.wrap_environment(owner).use():
                core = vs.core.core
                clip = core.std.BlankClip(width=16, height=16, length=1)
                clip = core.std.ModifyFrame(clip, clip, modify_func)

            seen_alive = []

            def dispose(f):
                pol._api.destroy_environment(caller)
                seen_alive.append(wrapped_caller.alive)

            with _holding(lock):
                with wrapped_caller.use():
                    fut = clip.get_frame_async(0)
                    fut.add_done_callback(dispose)

            self.assertIsInstance(fut.result(timeout=10), vs.VideoFrame)

            for _ in range(200):
                if not wrapped_caller.alive:
                    break
                time.sleep(0.05)
            self.assertFalse(wrapped_caller.alive)
            self.assertEqual(seen_alive, [True])
            pol._api.destroy_environment(owner)


class DestroyCallbackTest(unittest.TestCase):
    @subprocess_runner
    def test_baseexception_from_a_destroy_callback_still_tears_down(self):
        # SystemExit and friends used to escape teardown, leaving the environment marked as
        # destroying with its nodes, frames and core alive and no way to finish the job
        def boom():
            raise SystemExit(7)

        with _with_policy() as pol:
            env = pol._api.create_environment()
            wrapped = pol._api.wrap_environment(env)
            with wrapped.use():
                core = vs.core.core
                clip = core.std.BlankClip(width=16, height=16, length=1)
                frame = clip.get_frame(0)
                vs.register_on_destroy(boom)

            with self.assertRaises(SystemExit):
                pol._api.destroy_environment(env)

            self.assertFalse(wrapped.alive)
            self.assertTrue(frame.closed)

    @subprocess_runner
    def test_interrupts_do_not_cut_the_teardown_short(self):
        # What Ctrl+C raises is raised once everything has gone. The teardown used to free the core
        # right away, with frames and filters still being made.
        def interrupted(n, claimed):
            # called on another thread, for a frame or while a filter is made
            if n == 0:
                ready.set()
                while True:
                    try:
                        claimed()
                    except vs.Error:
                        break
                    time.sleep(0.01)
                for _ in range(2):
                    if hasattr(signal, "pthread_kill"):
                        signal.pthread_kill(threading.main_thread().ident, signal.SIGINT)
                    else:
                        signal.raise_signal(signal.SIGINT)
                    time.sleep(0.1)
                ended.append(wrapped.alive)

        def frames():
            return [clip.std.FrameEval(lambda n: (interrupted(n, clip.tiled_plan), clip)[1]).get_frame_async(n) for n in range(4)]

        def lut():
            def make():
                with wrapped.use(), contextlib.suppress(vs.Error):
                    clip.std.Lut(function=lambda x: (interrupted(x, clip.clear_cache), x)[1])
            threading.Thread(target=make).start()

        with _with_policy() as pol:
            for start in (frames, lut):
                with self.subTest(start=start.__name__):
                    env = pol._api.create_environment()
                    wrapped = pol._api.wrap_environment(env)
                    ready, ended = threading.Event(), []
                    with wrapped.use():
                        clip = vs.core.std.BlankClip(format=vs.GRAY8, width=16, height=16, length=4)
                        running = start()
                    ready.wait()
                    with self.assertRaises(KeyboardInterrupt):
                        pol._api.destroy_environment(env)
                    self.assertEqual((ended, wrapped.alive), ([True], False))
                    with self.assertRaisesRegex(vs.Error, "invalidated"):
                        clip.node_name

    @subprocess_runner
    def test_callbacks_can_use_the_core(self):
        results = []
        with _with_policy() as pol:
            env = pol._api.create_environment()
            with pol._api.wrap_environment(env).use():
                clip = vs.core.std.BlankClip(width=16, height=16, length=3)

                def callback():
                    vs.core.clear_cache()
                    clip.clear_cache()
                    results.append(vs.core.std.Invert(clip).num_frames)
                vs.register_on_destroy(callback)
            pol._api.destroy_environment(env)
        self.assertEqual(results, [3])

    @subprocess_runner
    def test_nodes_got_from_a_node_go_with_its_environment(self):
        # Those dependencies, tiled_plan(), unit_members and _inputs hand out, also when another
        # environment is current or none, and when a wrapper of the same filter exists already,
        # which with graph inspection on compares equal. One that is missed keeps the filters and
        # the core alive.
        class Function:
            def __call__(self, n, f):
                return f

        for flags in (0, vs.CoreCreationFlags.ENABLE_GRAPH_INSPECTION):
            with self.subTest(flags=flags), _with_policy() as pol:
                env, other = pol._api.create_environment(int(flags)), pol._api.create_environment()
                wrapped, wrapped_other = pol._api.wrap_environment(env), pol._api.wrap_environment(other)
                function = Function()
                gone = weakref.ref(function)
                with wrapped.use():
                    vs.core.timings.enabled = True
                    clip = vs.core.std.BlankClip(width=64, height=64, length=2)
                    clip = vs.core.std.Invert(vs.core.std.ModifyFrame(clip, clip, function))
                    clip = vs.core.std.Median(clip)
                    clip.get_frame(0).close()

                def nodes_from(clip):
                    plan = clip.tiled_plan()
                    nodes = [*clip.dependencies, *(entry[0] for entry in (*plan.nodes, *plan.externals, *clip.unit_members))]
                    if clip.is_inspectable(0):
                        nodes.append(clip._inputs["clip"])
                    return nodes

                kept = nodes_from(clip)
                with wrapped.use():
                    kept += nodes_from(clip)
                with wrapped_other.use():
                    kept += nodes_from(clip)
                self.assertEqual(len(kept), 18 if flags else 15)
                del function, clip
                pol._api.destroy_environment(env)
                gc.collect()
                self.assertIsNone(gone())
                for node in kept:
                    with self.assertRaisesRegex(vs.Error, "invalidated"):
                        node.get_frame(0)
                pol._api.destroy_environment(other)

    @subprocess_runner
    def test_plan_knows_no_filters_after_its_environment(self):
        # filters made later can have the addresses of those that are gone
        plans = []
        with _with_policy() as pol:
            for _ in range(20):
                env = pol._api.create_environment()
                with pol._api.wrap_environment(env).use():
                    clips = [vs.core.std.BlankClip(format=vs.GRAY8, width=64, height=64, length=2)]
                    for name in ("Convolution", "Median", "Invert"):
                        clips.append(getattr(vs.core.std, name)(clips[-1], **({"matrix": [1] * 9} if name == "Convolution" else {})))
                    for plan in plans:
                        self.assertEqual([(clip in plan, plan.reason(clip)) for clip in clips], [(False, None)] * 4)
                    plan = clips[-1].tiled_plan()
                    self.assertEqual([(clip in plan, plan.reason(clip)) for clip in clips], [(False, "not_tiled")] + [(True, None)] * 3)
                    plans.append(plan)
                    del clips
                pol._api.destroy_environment(env)

    @subprocess_runner
    def test_core_being_freed_is_not_found(self):
        # Freeing the core lets go of its log handlers, so this one goes in the middle of that.
        seen = []

        class Handler:
            def __init__(self, core):
                self.core = core

            def __call__(self, level, message):
                pass

            def __del__(self):
                try:
                    seen.append(self.core.num_threads)
                except vs.Error as e:
                    seen.append(str(e))

        with _with_policy() as pol:
            env = pol._api.create_environment()
            with pol._api.wrap_environment(env).use():
                vs.core.core.add_log_handler(Handler(vs.core.core))
            pol._api.destroy_environment(env)
        self.assertEqual(len(seen), 1)
        self.assertIn("invalidated", str(seen[0]))

    @subprocess_runner
    def test_core_is_not_freed_during_a_call(self):
        # These use the core or a node of it while other threads can run. Destroying the environment
        # on another thread waits for the calls in progress, and any after that find the core gone,
        # where it used to be freed under them. The last two make a wrapper after the other, and only
        # let others run in between when a thread's turn is over, which the interval makes likely.
        # The four before them only read something, which others can't interrupt unless the build is
        # a free-threaded one.
        def read_local(core, clip):
            try:
                local.value
            except AttributeError:
                raise vs.Error("invalidated") from None

        local = vs.Local()
        calls = (lambda core, clip: core.clear_cache(), lambda core, clip: clip.clear_cache(), lambda core, clip: core.std.Invert(clip),
                 lambda core, clip: core.remove_log_handler(core.add_log_handler(lambda level, message: None)),
                 lambda core, clip: (core.num_threads, core.std.Invert), lambda core, clip: (clip.node_name, clip.mode),
                 lambda core, clip: vs.get_outputs(), read_local,
                 lambda core, clip: clip.dependencies, lambda core, clip: clip._inputs)
        sys.setswitchinterval(1e-5)
        with _with_policy() as pol:
            for n in rounds(300, len(calls)):
                env = pol._api.create_environment(int(vs.CoreCreationFlags.ENABLE_GRAPH_INSPECTION))
                wrapped = pol._api.wrap_environment(env)
                with wrapped.use():
                    core = vs.core.core
                    local.value = n
                    clip = core.std.BlankClip(width=320, height=240, length=8)
                    if n % len(calls) >= 8:
                        clip = core.std.Interleave([core.std.BlankClip(clip, length=1) for _ in range(200)])
                    else:
                        for frame in clip.frames():
                            frame.close()
                started = threading.Barrier(5)
                ended = []

                def run(call=calls[n % len(calls)], core=core, clip=clip, wrapped=wrapped, started=started, ended=ended):
                    with wrapped.use():
                        started.wait()
                        try:
                            while True:
                                call(core, clip)
                        except vs.Error as e:
                            ended.append(str(e))

                threads = [threading.Thread(target=run) for _ in range(4)]
                for thread in threads:
                    thread.start()
                started.wait()
                time.sleep(0.0003 * (n % 5))
                pol._api.destroy_environment(env)
                for thread in threads:
                    thread.join()
                # an invalidated node isn't inspectable, which is what _inputs says
                for message in ended:
                    self.assertRegex(message, "invalidated|not inspectable|been destroyed")
                self.assertEqual(len(ended), 4)

    @subprocess_runner
    def test_what_can_happen_during_any_call(self):
        # Whenever a call runs Python code other threads can run too, so what it checked before that
        # may be gone after it. The garbage collector can run destructors that use the module as well,
        # and Ctrl+C can raise its exception. Each of these is made once per Python function called
        # inside it (the first 12, where most checks are, and up to 12 over the rest), with one of
        # these things happening in that function, and has to finish or raise. Then the environment
        # is destroyed, which would wait for good if the call had been cut off without counting itself
        # out. The clip is also taken from another environment than the current one, which is
        # collected too. fuzzers/py_inject.py does this at every point of every call.
        class Index:
            def __index__(self):
                return 0

        def get_future(c):
            return c.clip.get_frame_async(0).result()

        calls = (
            lambda c: c.core.add_log_handler(lambda level, message: None),
            lambda c: c.core.std.FrameEval(c.clip, lambda n: c.clip),
            lambda c: [str(c.core), repr(c.core), dir(c.core), repr(c.clip.std)],
            lambda c: c.clip.get_frame(0),
            get_future,
            lambda c: list(c.clip.frames(close=True)),
            lambda c: c.clip.output(io.BytesIO()),
            lambda c: c.audio.output(io.BytesIO()),
            lambda c: [c.clip.dependencies, c.clip.unit_members, str(c.clip.tiled_plan())],
            lambda c: c.clip._inputs,
            lambda c: c.clip[::-1] + c.clip,
            lambda c: dict(c.frame.props),
            lambda c: c.frame.props.update(frames=[c.frame, c.frame], number=1),
            lambda c: [bytes(chunk) for chunk in c.frame.readchunks()],
            lambda c: c.frame[Index()],
            lambda c: next(c.clip.frames()),
            lambda c: c.clip.set_output(0),
            lambda c: c.frame.copy(),
        )

        def destructor(c):
            if not c.in_future:
                c.clip.get_frame(1)
            c.core.std.Invert(c.clip)
            c.frame.copy().props["frame"] = c.frame
            c.clip.set_output(1)
            vs.clear_output(1)
            c.core.log_message(vs.MESSAGE_TYPE_DEBUG, "going")
            vs.register_on_destroy(c.iterators.clear)
            if c.iterators:
                # frames are still being made for this one
                c.iterators.pop()

        def interrupt(c):
            raise KeyboardInterrupt

        flags = int(vs.CoreCreationFlags.ENABLE_GRAPH_INSPECTION | vs.CoreCreationFlags.DISABLE_AUTO_LOADING)

        def attempt(call, happens, foreign, point):
            # returns how many functions were called; it happens in the one numbered point, where None
            # is another thread destroying the environment
            envs = [pol._api.create_environment(flags)]
            current = pol._api.wrap_environment(envs[0])
            with current.use():
                # Future.result() holds a lock that the delivery of frames needs. Waiting for another
                # frame in there hangs once all threads are busy with that, which two are on any machine.
                c = types.SimpleNamespace(core=vs.core.core, in_future=call is get_future)
                c.core.num_threads = 2
                blank = c.core.std.BlankClip(format=vs.YUV420P8, width=64, height=64, length=3)
                c.clip = c.core.std.StackVertical([c.core.std.Invert(blank), blank, blank])
                c.audio = c.core.std.BlankAudio(length=9000)
                c.frame = c.clip.get_frame(0).copy()
                c.frame.props["frames"] = [blank.get_frame(0), blank.get_frame(1)]
                c.iterators = [c.clip.frames(prefetch=2) for _ in range(3)] if happens is destructor else []
                for frames in c.iterators:
                    next(frames)
            if foreign:
                current = pol._api.wrap_environment(other)
            destroyer = threading.Thread(target=lambda: pol._api.destroy_environment(envs.pop()))
            count = 0

            def called(frame, event, arg):
                nonlocal count
                if event == "call":
                    count += 1
                    if count - 1 == point:
                        sys.setprofile(None)
                        if happens is not None:
                            happens(c)
                        else:
                            destroyer.start()
                            # it waits for the calls that keep the environment meanwhile
                            destroyer.join(0.01)

            with current.use():
                sys.setprofile(called)
                try:
                    call(c)
                except (vs.Error, RuntimeError, AttributeError):
                    pass
                except KeyboardInterrupt:
                    self.assertIs(happens, interrupt)
                finally:
                    sys.setprofile(None)
                if happens is not None:
                    self.assertEqual(len(list(c.clip.frames(close=True))), 3)
            # how many functions run on this thread depends a little on timing
            if destroyer.ident is None:
                destroyer.start()
            destroyer.join()
            return count

        with _with_policy() as pol:
            other = pol._api.create_environment()
            end = time.monotonic() + 30
            for call in calls:
                for happens, foreign in ((None, False), (None, True), (destructor, False), (interrupt, False)):
                    count = attempt(call, happens, foreign, None)
                    for point in {*range(min(count, 12)), *range(0, count, count // 12 + 1)}:
                        if time.monotonic() < end:
                            attempt(call, happens, foreign, point)

    @subprocess_runner
    def test_rejected_filter_creation_does_not_strand_the_input(self):
        # resize hands its instance to the factory; a rejected VSVideoInfo used to leave the
        # instance, and the input node reference it holds, alive for the life of the process
        messages = []
        with _with_policy() as pol:
            env = pol._api.create_environment()
            wrapped = pol._api.wrap_environment(env)
            with wrapped.use():
                core = vs.core.core
                core.add_log_handler(lambda level, msg: messages.append(msg))
                clip = core.std.BlankClip(format=vs.GRAY8, width=16, height=16, length=1)
                with self.assertRaises(vs.Error):
                    core.resize.Point(clip, width=0)
                del clip
            pol._api.destroy_environment(env)
            self.assertFalse(wrapped.alive)
        self.assertEqual([m for m in messages if "still exist" in m], [])


if __name__ == "__main__":
    unittest.main()
