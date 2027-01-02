# fuzzers

Randomized stress, as opposed to the targeted probes in `../linux_tests/`. Each draws random
operations from the documented-legal API surface on several threads at once, so the interleavings
it reaches are ones nobody designed a test for -- which is how `api_fuzz` found a use-after-free in
`gpuExecWritesPlane` on its first run. A seed reproduces any run and is printed on failure.

| file | drives | invariants |
|---|---|---|
| `api_fuzz.c` | the plugin-facing GPU C API: contexts, retentions, frames, buffers and memory handed to contexts, timelines, exports, the shader cache, reservations, private pools; since the third round also real dispatches, frames shared across threads, waits on any thread's submitted value, the VRAM limit moved under load, the queue-lock bracket, buffer lifetimes and second cores | every retention released exactly once; no leaked descriptor; watchdog on progress |
| `py_fuzz.py` | the Python binding around GPU frames: frames across threads, close/with misuse, abandoned generators and futures, GC from anywhere, cache and thread churn; since the third round also mixed-residency graphs, upload/download ping-pong, the residency mismatches that must be refused, GPU frame copies, the VRAM limit moved under load, 1080p float frames, ModifyFrame and FrameEval callbacks and the device list | process survives; no stall; no teardown leak warning; GPU allocation plateaus |
| `py_inject.py` | the Python binding again, but systematically instead of at random: every public call is made once per point inside it, and there another thread destroys the environment or uses the same objects, a destructor or the garbage collector runs, or Ctrl+C comes; also with other environments being current; needs no GPU, `--gpu` runs the calls that do | process survives; no hang; only errors that make sense; everything works and can be destroyed afterwards; what is made goes with the environment it was made from; nothing is left behind |
| `tiled_fuzz.cpp` | the filters that run together (API 4.4), made as a plugin makes them: random graphs through `createTiledVideoFilter`, `createFrameMapVideoFilter` and `createPlaneMapVideoFilter`, with parts of clips cut out, moved and pasted back as scripts do; needs no GPU | the same frames as a copy of the graph that makes whole frames; the callbacks get the frames, rows, buffers and frame states `VapourSynth4.h` promises them (what it says about properties and clips of varying format or size isn't checked); frame states and filters all given back; invalid descriptions refused; planning never takes a second |
| `expr_fuzz.cpp` | the compiler behind `std.Expr`, for the CPU and the GPU, by itself: random expressions compiled with and without optimizing, both computed for a few values of the clips; no core, no threads and no GPU | the same result from both; the optimizer never gives up on an expression that can be computed |

Build the C and C++ ones with the probes -- `linux_tests/build_probes.sh <prefix>` puts them in
`linux_tests/bin/` -- and run all of them plain, under ASan and under ThreadSanitizer; the
preload recipes are in section 1 of `../linux_tests.md`, the write-ups for the first two are L22
and L23 there.
Two more modes are worth a run after any change to the GPU core: `api_fuzz 40 <seed> 8 20`
injects an infinite dispatch 20 s in and measures the reset under random load (one GPU reset;
run it from a TTY as section 3 describes, and reboot rather than suspend afterwards), and the two
GPU fuzzers with `VS_VULKAN_VALIDATION=1 VK_LAYER_SETTINGS_PATH=linux_tests/vk_layer_settings.txt`
put the validation layer with synchronization validation under them. Its messages go to stderr,
not to the core log the C fuzzer reports by level, and the settings file also has the layer write
them to `/tmp/vk_validation.log`, which should stay empty. The layer keeps one descriptor per
instance open until exit; the fuzzer's descriptor count excludes those and names the rest.
`linux_tests/run_all.sh` runs them all, and `check_lock_order.sh` runs `api_fuzz` and `tiled_fuzz`
under the lock-order instrumentation.

`py_inject.py` is the one to run after any change to `src/cython/vapoursynth.pyx`, with a normal and a
free-threaded Python. It works with any build, but only an instrumented one has the points inside the
module's own code: `py_inject.py --instrument <copy of the tree>/src/cython` replaces the module in a
copy, which is then installed with
`pip install . --config-settings=setup-args=-Dpython.allow_limited_api=false`. All of it takes a minute
or two.

`tiled_fuzz` is the one to run after any change to `src/core/vstiled.cpp`. It works with the smallest
bands of rows by default, as rings that are too small hardly ever show with larger ones.

`expr_fuzz` is the one to run after any change to `src/core/expr/expr.cpp`. A rule that is wrong shows
within seconds, and what it prints can be given to `std.Expr` as it is. It doesn't need the library:
`c++ -std=c++20 -O2 -I../include expr_fuzz.cpp -o expr_fuzz`.

One measurement worth knowing before reading `py_fuzz.py`'s output: `vulkan_device_info["allocated"]`
is what the allocator retains, not live frames. It ratchets up in 128 MB blocks as new peaks are
found and trims back when `max_vram_cache_size` is lowered, which the third round does under load,
so the settled series moves both ways. A leak lifts its floor: the verdict is that the second
half's lowest settled value stays within a block of the first half's highest, and the exact check
is the core's own "still allocated" warning at teardown.

When extending `api_fuzz.c`: anything one thread hands to another that the core will touch goes
under `probe_mutex` from `../linux_tests/probe_compat.h`, not a spin lock built on `Interlocked*`.
The fuzzer is built uninstrumented and run against the instrumented core, so ThreadSanitizer sees
only the synchronization it intercepts; a spin lock of the fuzzer's own is invisible to it and
every object passed through one is reported as a race against its own allocation.
