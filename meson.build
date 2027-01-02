project('VapourSynth', 'c', 'cpp', 'cython',
    default_options: ['buildtype=release', 'b_lto=true', 'b_ndebug=if-release', 'c_std=c11', 'cpp_std=c++20'],
    license: 'LGPL-2.1-or-later',
    license_files: 'COPYING.LESSER',
    meson_version: '>=1.3.0',
    version: '83rc1',
)

enable_guard_pattern = get_option('enable_guard_pattern')
enable_x86_asm = get_option('enable_x86_asm')
enable_arm_asm = get_option('enable_arm_asm')

cxx = meson.get_compiler('cpp')

if cxx.get_argument_syntax() == 'gcc'
    avx2_args = '-march=x86-64-v3'
    avx512_args = '-march=x86-64-v4'
    znver4_args = ['-march=znver4', '-mno-sse4a', '-mno-avx512bf16']
    math_errno_args = ['-fno-math-errno']
elif cxx.get_id() == 'clang-cl'
    avx2_args = '/clang:-march=x86-64-v3'
    avx512_args = '/clang:-march=x86-64-v4'
    znver4_args = ['/clang:-march=znver4', '/clang:-mno-sse4a', '/clang:-mno-avx512bf16']
    math_errno_args = ['/clang:-fno-math-errno']
else
    avx2_args = '/arch:AVX2'
    avx512_args = '/arch:AVX512'
    znver4_args = ['/arch:AVX512']  # MSVC has no znver4 target; fall back to AVX-512
    math_errno_args = []
endif

# Applied project-wide: lets the compiler lower math calls (e.g. averageframesfilter's
# lrintf) to vector converts instead of libcalls. Safe -- no VapourSynth code reads
# math errno (the only errno reads are fwrite error handling in vspipe, which this
# does not affect).
if math_errno_args.length() > 0
    add_project_arguments(math_errno_args, language: ['c', 'cpp'])
endif

# Lets GCC vectorize float selects (e.g. in MaskedMerge), as Clang does by default. Safe --
# no VapourSynth code unmasks floating point exceptions or reads their flags.
if cxx.get_argument_syntax() == 'gcc'
    add_project_arguments('-fno-trapping-math', language: ['c', 'cpp'])
endif

# Disable C++20 char8_t project-wide. The code predates char8_t and treats
# std::filesystem u8string()/u8path() as std::string throughout; keeping char8_t off
# preserves that behaviour under C++20 without any source changes.
if cxx.get_argument_syntax() == 'gcc'
    add_project_arguments('-fno-char8_t', language: 'cpp')
else
    add_project_arguments('/Zc:char8_t-', language: 'cpp')
endif

host_system = host_machine.system()
host_cpu_family = host_machine.cpu_family()
is_win = host_system in ['cygwin', 'windows']

if is_win
    dl_dep = dependency('', required: false)
    libp2p_dep = dependency('libp2p')
else
    dl_dep = dependency('dl')
endif

if host_cpu_family.startswith('riscv')
    add_project_arguments('-DVS_TARGET_CPU_RISCV', language: ['c', 'cpp'])
endif

if not host_cpu_family.startswith('x86')
    enable_x86_asm = false
endif

if host_cpu_family != 'aarch64'
    enable_arm_asm = false
endif

incdir = include_directories('include')

py = import('python').find_installation(pure: false)
py_dep = py.dependency(version: is_win ? '>=3.14' : '>=3.12')  # Py_NO_LINK_LIB was introduced in 3.14

install_dir = py.get_install_dir() / 'vapoursynth'

# The release number and its optional pre-release suffix live in VAPOURSYNTH_VERSION and
# VAPOURSYNTH_VERSION_EXTRA, which version.h includes, setmsvcvars.bat turns into
# $(CurrentVersion) and doc/conf.py reads. project() cannot read them -- it must be the first
# statement, so nothing may run before it -- so the version is necessarily written twice and
# the check below is what keeps the copies honest.
version_probe = run_command(
    py,
    '-c',
    '''import os
print(open("VAPOURSYNTH_VERSION").read().split()[2].split("-")[0])
print(open("VAPOURSYNTH_VERSION_EXTRA").read().split('"')[1].lower() if os.path.exists("VAPOURSYNTH_VERSION_EXTRA") else "")
''',
    check: true,
).stdout().strip().split('\n')

vs_current_release = version_probe[0].strip()
# An absent or empty VAPOURSYNTH_VERSION_EXTRA means a final release, so the suffix is empty
# and the two spellings collapse to the bare number.
vs_release_extra = version_probe.length() > 1 ? version_probe[1].strip() : ''
vs_expected_version = vs_current_release + vs_release_extra

if meson.project_version() != vs_expected_version
    error(
        'version mismatch: project() says @0@ but VAPOURSYNTH_VERSION and VAPOURSYNTH_VERSION_EXTRA say @1@ (release @2@, extra "@3@"). '.format(
            meson.project_version(), vs_expected_version, vs_current_release, vs_release_extra) +
        'These have to agree -- the first names the wheel, the second is what the core reports at runtime -- so update whichever is stale. ' +
        'A deliberately different wheel version, such as a .postN re-upload, needs this check relaxed rather than worked around.',
    )
endif

if get_option('buildtype') == 'release'
    if cxx.get_id() == 'clang-cl'
        add_project_arguments('/clang:-flto', '/clang:-O3', language: ['c', 'cpp'])
    endif
endif

add_project_arguments(
    cxx.get_supported_arguments(
        '-D_CRT_SECURE_NO_WARNINGS',
        '-DNOMINMAX',
        '-DVS_CURRENT_RELEASE=@0@'.format(vs_current_release),
        '-DVS_GRAPH_API',
        '-DVS_USE_LATEST_API',
        '-DVSSCRIPT_USE_LATEST_API',
        '-Wno-ignored-attributes',
    ),
    language: ['c', 'cpp'],
)

if is_win
    add_project_arguments('-DVS_TARGET_OS_WINDOWS', '-D_UNICODE', '-DUNICODE', language: ['c', 'cpp'])
elif host_system == 'darwin'
    add_project_arguments('-DVS_TARGET_OS_DARWIN', language: ['c', 'cpp'])
elif host_system in ['dragonfly', 'freebsd', 'gnu', 'linux', 'netbsd', 'openbsd']
    add_project_arguments('-DVS_TARGET_OS_LINUX', language: ['c', 'cpp'])
else
    warning('Unknown host OS')
endif

# Apple silicon only for the GPU paths. They assume unified memory everywhere on Apple -- that a
# frame plane's memory is host visible and cached, so uploads write it and downloads read it
# directly instead of staging -- and an Intel Mac's discrete card provides none of that. Keeping
# a second policy for machines nothing can test any more buys less than it costs, so GPU support
# is compiled out there and the GPU filters report what they report with no Vulkan driver.
if host_system == 'darwin' and host_cpu_family != 'aarch64'
    add_project_arguments('-DVS_NO_GPU_SUPPORT', language: ['c', 'cpp'])
    message('macOS on @0@: GPU support disabled, Apple silicon only'.format(host_cpu_family))
endif

if not is_win
    add_project_arguments('-D_FILE_OFFSET_BITS=64', language: ['c', 'cpp'])
endif

if enable_guard_pattern
    add_project_arguments('-DVS_FRAME_GUARD', language: ['c', 'cpp'])
endif

if host_system not in ['cygwin', 'windows']
    code = '''
#define _GNU_SOURCE
#include <sched.h>

int main() {
    cpu_set_t affinity;
    sched_getaffinity(0, sizeof(cpu_set_t), &affinity);
    int count = CPU_COUNT(&affinity);
}
'''

    if cxx.links(code, name: 'sched_getaffinity')
        add_project_arguments('-DHAVE_SCHED_GETAFFINITY', language: ['c', 'cpp'])
    endif

    code = '''
#include <sys/param.h>
#include <sys/_cpuset.h>
#include <sys/cpuset.h>

int main() {
    cpuset_t affinity;
    cpuset_getaffinity(CPU_LEVEL_WHICH, CPU_WHICH_PID, -1, sizeof(cpuset_t), &affinity);
    int count = CPU_COUNT(&affinity);
}
'''

    if cxx.links(code, name: 'cpuset_getaffinity')
        add_project_arguments('-DHAVE_CPUSET_GETAFFINITY', language: ['c', 'cpp'])
    endif
endif

threads_dep = dependency('threads')
deps = [
    dl_dep,
    threads_dep,
    dependency('zimg', version: '>=3.0.5'),
]

# 32-bit targets without 8 byte atomic instructions, such as 32-bit PowerPC and RISC-V or x86 before
# the Pentium, make every 64-bit std::atomic operation a call to __atomic_*_8, which only libatomic
# provides, and the compiler drivers don't link it on their own. The core's timings, memory
# counters and GPU timeline values are 64 bits wide on every target, so it links libatomic there.
code = '''
#include <atomic>
#include <cstdint>

std::atomic<std::int64_t> value{ 0 };

int main() {
    std::int64_t expected = value.fetch_add(1);
    value.compare_exchange_strong(expected, value.exchange(2));
    value.store(value.load() - value.fetch_sub(1));
    return static_cast<int>(value.load());
}
'''

if not cxx.links(code, name: '64-bit atomics without libatomic')
    atomic_dep = cxx.find_library('atomic', required: false)
    if not atomic_dep.found() or not cxx.links(code, dependencies: atomic_dep, name: '64-bit atomics with libatomic')
        error('64-bit std::atomic operations need libatomic on this target, and linking with it failed')
    endif
    deps += atomic_dep
endif

# Runtime GLSL to SPIR-V compilation: glslang is embedded statically and always present,
# taken from the wrap rather than the system so the accepted dialect stays a pinned
# platform property instead of following whatever glslang the machine happens to have.
glslang_dep = subproject('glslang').get_variable('glslang_dep')

soversion = is_win ? '' : run_command(
    'grep',
    '-m',
    '1',
    'VAPOURSYNTH_API_MAJOR',
    'include/VapourSynth4.h',
    check: true,
).stdout().strip().split()[2]

if enable_x86_asm
    add_project_arguments('-DVS_TARGET_CPU_X86', language: ['c', 'cpp'])
endif

# --- AArch64 SIMD kernels ----------------------------------------------------
# NEON is the AArch64 baseline and its kernels ride along with the plain filter
# sources. fp16fml/i8mm kernels get their own TUs with a raised -march; they are
# runtime-dispatched.
arm_have_i8mm = false
arm_have_fhm = false
if enable_arm_asm
    add_project_arguments('-DVS_TARGET_CPU_ARM64', language: ['c', 'cpp'])

    arm_i8mm_args = ['-march=armv8.2-a+i8mm']
    arm_fhm_args = ['-march=armv8.2-a+fp16+fp16fml']

    arm_have_i8mm = cxx.compiles('''
#include <arm_neon.h>
int32x4_t f(int32x4_t a, uint8x16_t b, int8x16_t c) { return vusdotq_s32(a, b, c); }
''',
        args: arm_i8mm_args,
        name: 'AArch64 i8mm usdot intrinsics',
    )

    arm_have_fhm = cxx.compiles('''
#include <arm_neon.h>
float32x4_t f(float32x4_t r, float16x8_t a, float16x8_t b) { return vfmlalq_low_f16(r, a, b); }
''',
        args: arm_fhm_args,
        name: 'AArch64 fp16fml (FEAT_FHM) intrinsics',
    )

    if arm_have_i8mm
        add_project_arguments('-DVS_TARGET_ARM_I8MM', language: ['c', 'cpp'])
    endif
    if arm_have_fhm
        add_project_arguments('-DVS_TARGET_ARM_FHM', language: ['c', 'cpp'])
    endif
endif

# The Vulkan headers are a hard build requirement on every platform; the runtime stays fully
# optional since the loader is dlopened on demand and nothing links against it. Whatever the
# machine already has wins — the system vulkan dependency on most platforms, the SDK's include
# directory on Windows — and the pinned header only subproject fills in otherwise, so no build
# host has to install anything for a declaration-only dependency.
#
# The core names every extension it enables, the newest of them from 1.4.370, and doesn't build
# with older headers (see vsvulkan.h). Those count as missing here, so that the subproject takes
# over instead.
#
# The include directory of another dependency, such as zimg's, can hold older ones as well. So these
# come before the other dependencies of a target, and aren't marked as system headers, which the
# compiler would search last whatever their order.
vulkan_headers_check = '''#include <vulkan/vulkan_core.h>
#if VK_HEADER_VERSION < 370
#error "Vulkan headers older than 1.4.370"
#endif
'''
vulkan_headers = dependency('vulkan', required: false)
if vulkan_headers.found()
    vulkan_headers = vulkan_headers.partial_dependency(compile_args: true, includes: true)
elif is_win
    vulkan_sdk = run_command(py, '-c', 'import os; print(os.environ.get("VULKAN_SDK", ""))', check: true).stdout().strip()
    if vulkan_sdk != ''
        vulkan_headers = declare_dependency(include_directories: include_directories(vulkan_sdk / 'Include'))
    endif
endif
if not cxx.compiles(vulkan_headers_check, dependencies: vulkan_headers, name: 'Vulkan headers 1.4.370 or newer')
    vulkan_headers = subproject('vulkan-headers').get_variable('vulkan_headers_dep')
    if not cxx.compiles(vulkan_headers_check, dependencies: vulkan_headers, name: 'bundled Vulkan headers 1.4.370 or newer')
        error('Vulkan headers 1.4.370 or newer not found and the bundled fallback did not provide them. Run "meson subprojects update --reset vulkan-headers glslang" if it was fetched for an older version, install a current vulkan-headers package or set VULKAN_SDK on Windows; no Vulkan runtime or driver is needed at build or load time.')
    endif
endif

libvapoursynth = library('libvapoursynth',
    files(
        'src/core/cpucache.cpp',
        'src/core/cpufeatures.cpp',
        'src/core/gpuresize.cpp',
        'src/core/internalfilters.cpp',
        'src/core/lockorder.cpp',
        'src/core/zimg/blue.cpp',
        'src/core/zimg/colorspace_param.cpp',
        'src/core/zimg/matrix3.cpp',
        'src/core/kernel/cpulevel.cpp',
        'src/core/memoryuse.cpp',
        'src/core/textfilter.cpp',
        'src/core/vsapi.cpp',
        'src/core/vscore.cpp',
        'src/core/vsresize.cpp',
        'src/core/vsthreadpool.cpp',
        'src/core/vstiled.cpp',
        'src/core/vsvulkan.cpp',
        'src/core/vsvulkanalloc.cpp',
        'src/core/vsvulkanexec.cpp',
        'src/core/vsvulkanframe.cpp',
        'src/core/vsvulkanshader.cpp',
    ),
    c_args: '-DVS_CORE_EXPORTS',
    cpp_args: '-DVS_CORE_EXPORTS',
    dependencies: [vulkan_headers] + deps + [glslang_dep],
    gnu_symbol_visibility: 'hidden',
    include_directories: incdir,
    install: true,
    install_dir: install_dir,
    name_prefix: '',
    soversion: soversion,
)

vapoursynth_dep = declare_dependency(
    include_directories: incdir,
    link_with: libvapoursynth,
)

is_freethreaded = py.get_variable('Py_GIL_DISABLED', 0) == 1 or py.get_variable('ABIFLAGS', '').contains('t')
py_limited_api = is_freethreaded ? '' : '3.12'

py.extension_module('vapoursynth',
    files('src/common/wave.cpp', 'src/cython/vapoursynth.pyx'),
    cython_args: ['-X', 'freethreading_compatible=True'],
    dependencies: [py_dep, vapoursynth_dep, vulkan_headers],
    install: true,
    install_rpath: '$ORIGIN',
    limited_api: py_limited_api,
    override_options: 'cython_language=cpp',
    subdir: 'vapoursynth',
)

py.install_sources(
    files(
        'src/py/__init__.py',
        'src/py/__main__.py',
        'src/py/_cli.py',
        'src/py/_shell.py',
        'src/py/_utils.py',
        'src/py/vapoursynth.pyi',
    ),
    subdir: 'vapoursynth',
)

libvsscript = library('vsscript',
    files('src/vsscript/vsscript.cpp'),
    cpp_args: ['-DPy_NO_LINK_LIB', '-DVS_CORE_EXPORTS'] + (is_freethreaded ? ['-DPy_GIL_DISABLED=1'] : []),
    dependencies: [dl_dep, py_dep, threads_dep],
    gnu_symbol_visibility: 'hidden',
    include_directories: incdir,
    install: true,
    install_dir: install_dir,
)

vsscript_dep = declare_dependency(
    include_directories: incdir,
    link_with: libvsscript,
)

link_args = []

if cxx.get_argument_syntax() == 'gcc' and is_win
    link_args += '-municode'
elif cxx.get_argument_syntax() == 'msvc'
    link_args += ['/MANIFEST:EMBED', '/MANIFESTINPUT:' + (meson.project_source_root() / 'src/vspipe/vspipe.manifest')]
endif

executable('vspipe',
    files(
        'src/common/wave.cpp',
        'src/vspipe/ebml.cpp',
        'src/vspipe/matroska.cpp',
        'src/vspipe/printgraph.cpp',
        'src/vspipe/vsjson.cpp',
        'src/vspipe/vspipe.cpp',
    ),
    dependencies: vsscript_dep,
    gnu_symbol_visibility: 'hidden',
    install: true,
    install_dir: install_dir,
    install_rpath: '$ORIGIN',
    link_args: link_args,
)

if cxx.get_argument_syntax() == 'msvc'
    vsvfw = library('vsvfw',
        files(
            'src/common/fourcc.cpp',
            'src/common/wave.cpp',
            'src/vfw/vsvfw.cpp',
        ),
        dependencies: [libp2p_dep, vsscript_dep],
        gnu_symbol_visibility: 'hidden',
        install: true,
        install_dir: install_dir,
        vs_module_defs: 'src/vfw/vsvfw.def',
    )

    avscompat = shared_module('avscompat',
        files(
            'src/avisynth/avisynth_compat.cpp',
            'src/avisynth/interface.cpp',
            'src/core/cpufeatures.cpp',
        ),
        cpp_args: '-DBUILDING_AVSCORE',
        dependencies: libp2p_dep,
        gnu_symbol_visibility: 'hidden',
        include_directories: [incdir, include_directories('src/avisynth')],
        install: true,
        install_dir: install_dir / 'plugins',
    )
endif

# --- libvapoursynthfilters -------------------------------------------------
# The standard filters ship as a standalone plugin. On x86 it is built in several
# whole-program ISA variants: every variant still
# contains the runtime-dispatched AVX2/AVX-512 kernels, but the rest of the plugin is
# compiled for a progressively higher CPU baseline.

# Cross-platform sources (the kernel/*.{c,cpp} dispatchers carry scalar fallbacks).
filters_sources = files(
    'src/core/audiofilters.cpp',
    'src/core/audioresampling.cpp',
    'src/core/averageframesfilter.cpp',
    'src/core/boxblurfilter.cpp',
    'src/core/coreplugins.cpp',
    'src/core/cpufeatures.cpp',
    'src/core/exprfilter.cpp',
    'src/core/expr/expr.cpp',
    'src/core/expr/jitcompiler.cpp',
    'src/core/genericfilters.cpp',
    'src/core/kernel/cpulevel.cpp',
    'src/core/kernel/generic.cpp',
    'src/core/kernel/merge.cpp',
    'src/core/kernel/planestats.cpp',
    'src/core/kernel/transpose.cpp',
    'src/core/lutfilters.cpp',
    'src/core/mergefilters.cpp',
    'src/core/reorderfilters.cpp',
    'src/core/simplefilters.cpp',
)

if enable_x86_asm
    # Per-ISA hand-written kernels. They are runtime-dispatched, so even a baseline
    # build contains them. SSE2 is the x86-64 baseline and rides along with the main
    # sources; the AVX2/AVX-512 kernels go into their own per-variant static libs.
    sse2_kernel_sources = files(
        'src/core/expr/jitcompiler_x86.cpp',
        'src/core/kernel/x86/convolution_sse2.cpp',
        'src/core/kernel/x86/generic_sse2.cpp',
        'src/core/kernel/x86/merge_sse2.cpp',
        'src/core/kernel/x86/planestats_sse2.cpp',
        'src/core/kernel/x86/transpose_sse2.cpp',
    )
    avx2_kernel_sources = files(
        'src/core/kernel/x86/convolution_avx2.cpp',
        'src/core/kernel/x86/generic_avx2.cpp',
        'src/core/kernel/x86/merge_avx2.cpp',
        'src/core/kernel/x86/planestats_avx2.cpp',
    )
    avx512_kernel_sources = files(
        'src/core/kernel/x86/convolution_avx512.cpp',
        'src/core/kernel/x86/generic_avx512.cpp',
        'src/core/kernel/x86/lut_avx512.cpp',
        'src/core/kernel/x86/merge_avx512.cpp',
    )

    # ISA ladder. The effective -march of a translation unit is the HIGHEST of (its
    # own minimum level, the variant's level).
    march_levels = {
        '0': [],             # baseline (generic x86-64, SSE2)
        '1': [avx2_args],    # AVX2    (x86-64-v3)
        '2': [avx512_args],  # AVX-512 (x86-64-v4)
        '3': znver4_args,    # Zen4 whole-program, highest level
    }
    avx2_min_level = 1
    avx512_min_level = 2

    # All variants are always compiled and installed alongside libvapoursynth.
    # They share the com.vapoursynth.std plugin id; the core picks the one matching
    # the running CPU and ignores the rest.
    variants = [
        { 'name': 'libvapoursynthfilters',        'tag': 'baseline', 'level': 0 },
        { 'name': 'libvapoursynthfilters_avx2',   'tag': 'avx2',     'level': 1 },
        { 'name': 'libvapoursynthfilters_zn4',    'tag': 'znver4',   'level': 3 },
    ]

    foreach v : variants
        g = v['level']
        tag = v['tag']

        avx2_level = (avx2_min_level > g) ? avx2_min_level : g
        avx512_level = (avx512_min_level > g) ? avx512_min_level : g

        vlibs = []

        vlibs += static_library('vsfilters_avx2_' + tag,
            avx2_kernel_sources,
            c_args: march_levels[avx2_level.to_string()],
            cpp_args: march_levels[avx2_level.to_string()],
            gnu_symbol_visibility: 'hidden',
            include_directories: incdir,
        )

        vlibs += static_library('vsfilters_avx512_' + tag,
            avx512_kernel_sources,
            c_args: march_levels[avx512_level.to_string()],
            cpp_args: march_levels[avx512_level.to_string()],
            gnu_symbol_visibility: 'hidden',
            include_directories: incdir,
        )

        shared_module(v['name'],
            filters_sources + sse2_kernel_sources,
            c_args: march_levels[g.to_string()],
            cpp_args: march_levels[g.to_string()],
            # The GPU filter paths include VSVulkan4.h, which needs vulkan_core.h. Only the
            # kernel static libraries above are free of it. Invisible wherever the headers
            # already sit on the default include path and fatal wherever they come from the
            # bundled subproject instead, which is why it can pass locally and fail in CI.
            dependencies: vulkan_headers,
            gnu_symbol_visibility: 'hidden',
            include_directories: incdir,
            link_with: vlibs,
            name_prefix: '',
            install: true,
            install_dir: install_dir,
        )
    endforeach
else
    arm_filter_sources = []
    arm_vlibs = []
    if enable_arm_asm
        # NEON is the AArch64 baseline; its kernels ride with the plugin proper.
        arm_filter_sources += files(
            'src/core/kernel/arm/convolution_neon.cpp',
            'src/core/kernel/arm/generic_neon.cpp',
            'src/core/kernel/arm/lut_neon.cpp',
            'src/core/kernel/arm/square_neon.cpp',
        )
        if arm_have_i8mm
            # usdot byte square conv. Its own TU so the NEON baseline sources are
            # never built with +i8mm.
            arm_vlibs += static_library('vsfilters_i8mm',
                files('src/core/kernel/arm/square_dot_neon.cpp'),
                cpp_args: arm_i8mm_args,
                gnu_symbol_visibility: 'hidden',
                include_directories: incdir,
            )
        endif
        if arm_have_fhm
            # fmlal widening f16 MAC kernels. Separated so NEON baseline
            # sources aren't built with +fp16fml.
            # Kept out of LTO deliberately. Under gcc 13 + -flto, growing this
            # unit changes how the link re-optimises the UNTOUCHED half
            # scanlines in convolution_neon.cpp: adding the 1D kernels below
            # cost half nof16 h25 -10..-13% and hv9 -14..-17% on V1/V2/V3, on
            # a function whose source never changed (verified in the
            # disassembly: same source, different codegen). Compiling to real
            # object code keeps it out of the LTO partition and the regression
            # disappears (nof16 back to +-0%). It costs the fhm kernels
            # themselves almost nothing; the squares measure identical to the
            # LTO build. Only f16 h25 gives up ~3% because they're
            # self-contained with header inlines as helpers.
            arm_vlibs += static_library('vsfilters_fhm',
                files('src/core/kernel/arm/convolution_fhm_neon.cpp',
                      'src/core/kernel/arm/generic_fp16_neon.cpp'),
                cpp_args: arm_fhm_args,
                gnu_symbol_visibility: 'hidden',
                include_directories: incdir,
                override_options: ['b_lto=false'],
            )
        endif
    endif

    shared_module('libvapoursynthfilters',
        filters_sources + arm_filter_sources,
        dependencies: vulkan_headers, # the GPU filter paths include VSVulkan4.h
        gnu_symbol_visibility: 'hidden',
        include_directories: incdir,
        link_with: arm_vlibs,
        name_prefix: '',
        install: true,
        install_dir: install_dir,
    )
endif

install_subdir(
    'include',
    exclude_directories: 'cython',
    install_dir: install_dir,
)

pc_data = configuration_data()
pc_data.set('version', meson.project_version())
configure_file(
    configuration: pc_data,
    input: 'vapoursynth.pc.in',
    install: true,
    install_dir: install_dir / 'pkgconfig',
    output: 'vapoursynth.pc',
)
