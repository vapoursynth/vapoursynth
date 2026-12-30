"""Finds out which memory limits suit tiled filters best on this computer, in about 5 minutes, more on slow ones.

Filters that run together work on a few rows at a time, so that the rows stay in the CPU's caches. Two limits decide
how that is done:

  band budget   What one band of rows may take in all the buffers of a plane together, 128 KiB. More gives higher
                bands, which take fewer calls but have to fit the L1 and L2 caches. VS_TILED_BAND_BUDGET replaces it.
  ring memory   What all the rows kept for the filters running together may take. Filters needing more are split up,
                with a whole frame between the parts. Every thread keeps such rows and together they have to fit the L3
                cache, so the core takes a part of the L3 there is for each thread, or 1 MiB when it can't tell how
                much that is. VS_TILED_RING_MEMORY replaces it.

This times chains of filters with a range of values for each limit and with what the core uses by itself, and tells
which are the fastest:

  python tiling_thresholds.py                    measures, and writes everything to a file
  python tiling_thresholds.py --compare *.json   shows the files of several computers side by side

It runs on Windows, Linux and macOS and needs nothing but VapourSynth R84 or later. The file can be copied anywhere.
Close other programs first and leave the computer alone meanwhile. What is written only says which CPU, operating system
and VapourSynth version was measured, and how long everything took."""
import argparse
import bisect
import contextlib
import glob
import json
import math
import os
import platform
import random
import re
import statistics
import struct
import subprocess
import sys
import threading
import time
from collections import namedtuple

KIB, MIB = 2**10, 2**20
# A value costing no more than this is as good as the fastest. Two runs on one computer differ by up to 2%.
CLOSE = 0.03

Limit = namedtuple('Limit', 'variable values')
BAND = Limit('VS_TILED_BAND_BUDGET', [kib * KIB for kib in (16, 32, 64, 128, 256, 512, 1024, 2048)])
RING = Limit('VS_TILED_RING_MEMORY', [int(mib * MIB) for mib in (0.25, 0.5, 0.75, 1, 1.5, 2, 3, 4, 5, 6, 8, 12, 16)])

# What is timed. In filters i is Invert, c a 3x3 Convolution, m Median and v a vertical blur of 25 rows, each followed
# by how many of them there are in a row.
Chain = namedtuple('Chain', 'name width height format filters')
BAND_CHAINS = [
    Chain('1080p 8 bit, 8 convolutions', 1920, 1080, 'YUV420P8', 'c8'),
    Chain('1080p 10 bit, 6 inverts', 1920, 1080, 'YUV420P10', 'i6'),
    Chain('1080p 10 bit, 16 mixed', 1920, 1080, 'YUV420P10', 'c6 m2 i2 c6'),
    Chain('1080p float, 4 convolutions', 1920, 1080, 'GRAYS', 'c4'),
    Chain('4K 8 bit, 8 inverts', 3840, 2160, 'YUV420P8', 'i8'),
    Chain('4K 10 bit, 6 mixed', 3840, 2160, 'YUV420P10', 'c2 m1 i1 c2'),
]
# The blur reads many rows at a time, which makes every filter running together with it keep more of them. How many
# bytes that takes depends on the width of the frames only, so some of these aren't as high as usual to save time.
RING_CHAINS = [
    Chain('blur among 16 filters, 1080p 8 bit', 1920, 1080, 'GRAY8', 'c8 v1 c8'),
    Chain('blur among 16 filters, 1080p 16 bit', 1920, 1080, 'GRAY16', 'c8 v1 c8'),
    Chain('blur among 16 filters, 4K 16 bit', 3840, 720, 'GRAY16', 'c8 v1 c8'),
    Chain('blur among 16 filters, 4K float', 3840, 720, 'GRAYS', 'c8 v1 c8'),
    Chain('blur among 32 filters, 4K float', 3840, 720, 'GRAYS', 'c16 v1 c16'),
    Chain('blur among 32 filters, 8K float', 7680, 540, 'GRAYS', 'c16 v1 c16'),
    Chain('62 convolutions, 4K 16 bit', 3840, 720, 'GRAY16', 'c62'),
    Chain('62 convolutions, 4K float', 3840, 720, 'GRAYS', 'c62'),
    Chain('62 convolutions, 8K float', 7680, 540, 'GRAYS', 'c62'),
]
# Closer to real scripts, to see what the values are worth there. The last would take 8 GB at its full height.
CHECKS = [
    Chain('masked sharpening, 1080p 10 bit', 1920, 1080, 'YUV420P10', 'sharpen'),
    Chain('masked sharpening, 4K 10 bit', 3840, 2160, 'YUV420P10', 'sharpen'),
    Chain('wide blur with a mask, 4K 16 bit', 3840, 2160, 'YUV420P16', 'blur'),
    Chain('wide blur with a mask, 4K float', 3840, 720, 'YUV444PS', 'blur'),
]


# The part that measures. The core reads its limits once, so every setting has a process of its own. All of them stay,
# so that the settings can be compared in quick alternation: a computer's speed drifts by more than they differ.

def import_vapoursynth():
    try:
        import vapoursynth
    except ImportError as e:
        sys.exit(f"Can't import VapourSynth: {e}")
    if not hasattr(vapoursynth.VideoNode, 'tiled_plan'):
        sys.exit('This VapourSynth has no tiled filters, R84 or later is needed.')
    return vapoursynth


def build(vs, chain, source_size):
    """The clip to time and its source, which has so many frames that they don't stay in any cache, like the new frames
    real scripts get all the time. When every thread read the same few, whether those stayed in the L3 made more of a
    difference than the limits do. Each is only made once, so that it costs nothing later."""
    std = vs.core.std
    source = std.BlankClip(width=chain.width, height=chain.height, format=getattr(vs, chain.format), length=1)
    with source.get_frame(0) as frame:
        count = math.ceil(source_size / sum(plane.nbytes for plane in frame))
    source = std.BlankClip(source, length=count)
    std.SetVideoCache(source, mode=1, fixedsize=1, maxsize=count)
    clip = std.Loop(source, 10**8 // count)

    def convolution(clip):
        return std.Convolution(clip, [1, 2, 1, 2, 4, 2, 1, 2, 1])

    def blur(clip, mode='v'):
        return std.Convolution(clip, [1] * 25, mode=mode)

    if chain.filters in ('sharpen', 'blur'):
        mask = std.Inflate(std.Maximum(std.Prewitt(std.ShufflePlanes(clip, 0, vs.GRAY))))
        if chain.filters == 'sharpen':
            changed = std.MergeDiff(clip, std.MakeDiff(clip, std.Median(convolution(clip))))
        else:
            changed = std.Expr([clip, blur(blur(clip, 'h'))], 'x y - 0.7 * y +')
        return std.MaskedMerge(changed, clip, mask, first_plane=True), source
    make = {'i': std.Invert, 'c': convolution, 'm': std.Median, 'v': blur}
    for part in chain.filters.split():
        for _ in range(int(part[1:])):
            clip = make[part[0]](clip)
    return clip, source


def trees(clip, frame=0):
    """What the core makes of a chain: for every group of filters running together how many they are, and the rows of a
    band and the bytes of all rows kept for each plane."""
    plan = clip.tiled_plan(frame)
    if plan is None:
        return []
    found = [[len(plan.nodes), [list(plane) for plane in plan.planes]]]
    for node, node_frame, reason in plan.externals:
        if reason in ('ring_limit', 'node_limit'):
            found += trees(node, node_frame)
    return found


def limits(vs):
    """What this process has for the two limits, which the core doesn't tell. The rings of 9 convolutions in a row take
    8 times the width for a row. A band has 4 rows instead of 2 as long as those fit the band budget, and once it has 2
    the rings have 4 rows, which is what the ring memory has to hold for all 9 to run together. That is always enough
    for a band of 4, while a filter left on its own makes the whole frame at once."""
    def plan(width):
        clip = vs.core.std.BlankClip(width=width, height=64, format=vs.GRAY8, length=1)
        for _ in range(9):
            clip = vs.core.std.Convolution(clip, [1, 2, 1, 2, 4, 2, 1, 2, 1])
        return clip.tiled_plan()

    def widest(fits):  # rows take a multiple of 64 bytes
        return 64 * bisect.bisect(range(1, 2**14), False, key=lambda width: not fits(plan(64 * width)))

    return {BAND.variable: 32 * widest(lambda plan: len(plan.nodes) == 9 and plan.planes[0][0] >= 4),
            RING.variable: 32 * widest(lambda plan: len(plan.nodes) == 9)}


def measure(vs, clip, source, seconds):
    """Milliseconds per frame, with one requested for every thread and the next as soon as one is done, as vspipe does.
    Each thread makes a whole frame, so they arrive in bursts at first. The first two per thread don't count, and the
    time is that of a line through all the arrivals after them."""
    for request in [source.get_frame_async(n) for n in range(source.num_frames)]:
        request.result().close()
    threads = vs.core.num_threads
    warm, enough = 2 * threads, 8 * threads
    lock, finished = threading.Lock(), threading.Event()
    arrivals, errors = [], []
    requested = waiting = threads

    def done(frame, error):
        nonlocal requested, waiting
        now = time.perf_counter()
        if error is None:
            frame.close()
        with lock:
            arrivals.append(now)
            if error is not None:
                errors.append(error)
            if errors or (len(arrivals) >= enough and now - arrivals[warm] >= seconds):
                waiting -= 1
                if not waiting:
                    finished.set()
                return
            n = requested
            requested += 1
        clip.get_frame_async(n, done)

    for n in range(threads):
        clip.get_frame_async(n, done)
    finished.wait()
    if errors:
        raise errors[0]
    # without those that arrived while the last ones were waited for
    timed = arrivals[warm:len(arrivals) - threads + 1]
    return statistics.linear_regression(range(len(timed)), timed).slope * 1000


def worker(args):
    vs = import_vapoursynth()
    seconds, source_size = (0.01, 30 * MIB) if args.quick else (0.15, 300 * MIB)

    class Policy(vs.EnvironmentPolicy):
        environment = None

        def on_policy_registered(self, api):
            self.api = api

        def get_current_environment(self):
            return self.environment

        def set_environment(self, environment):
            return self.environment

    policy = Policy()
    vs.register_policy(policy)
    for line in sys.stdin:
        what, chain = json.loads(line)
        # A new core every time, without the user's plugins. A core keeps the memory of its frames, which would come to
        # many GB for all the processes, and one with a bad place in memory would stay slow.
        policy.environment = policy.api.create_environment(int(vs.CoreCreationFlags.DISABLE_AUTO_LOADING))
        if args.threads:
            vs.core.num_threads = args.threads
        if what == 'about':
            answer = {'vapoursynth': f'R{vs.core.core_version.release_major}', 'threads': vs.core.num_threads,
                      'filters': os.path.basename(vs.core.std.plugin_path or '')}
        elif what == 'limits':
            answer = limits(vs)
        else:
            clip, source = build(vs, Chain(*chain), source_size)
            answer = trees(clip) if what == 'trees' else measure(vs, clip, source, seconds)
            del clip, source
        policy.api.destroy_environment(policy.environment)
        policy.environment = None
        print(json.dumps(answer), flush=True)
    policy.api.unregister_policy()


class Worker:
    def __init__(self, args, settings):
        env = {name: value for name, value in os.environ.items() if not name.upper().startswith('VS_TILED_')}
        env.update((name, str(value)) for name, value in settings.items())
        command = [sys.executable, os.path.abspath(__file__), '--worker', '--threads', str(args.threads)]
        command += ['--quick'] if args.quick else []
        self.process = subprocess.Popen(command, stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True, env=env)

    def ask(self, what, chain=None):
        line = ''
        with contextlib.suppress(OSError):
            self.process.stdin.write(json.dumps([what, chain]) + '\n')
            self.process.stdin.flush()
            line = self.process.stdout.readline()
        if not line:
            sys.exit('A measuring process ended unexpectedly, see above.')
        return json.loads(line)

    def close(self):
        with contextlib.suppress(OSError):
            self.process.stdin.close()
        try:
            self.process.wait(30)
        except subprocess.TimeoutExpired:
            self.process.kill()
        self.process.stdout.close()


# The part that compares.

def fitted(chains, ask):
    """The chains, with higher frames where they arrive less than 0.12 ms apart. Python takes about 0.012 ms for each,
    so with very many threads it couldn't keep up. Also gets the CPU up to speed."""
    return [chain._replace(height=chain.height * math.ceil(0.12 / ask('time', chain))) for chain in chains]


def rounds_of(title, groups, rounds):
    """Times every job of every group once a round, those of a group right after one another and in random order. A
    group holds the jobs to compare with each other, functions by their key."""
    times = {key: [] for group in groups for key in group}
    start = time.perf_counter()
    for number in range(1, rounds + 1):
        for group in groups:
            for key in random.sample(sorted(group), len(group)):
                times[key].append(group[key]())
        left = (time.perf_counter() - start) / number * (rounds - number)
        print(f'\r{title}: {number} of {rounds} rounds, {left:.0f} s left   ', end='', file=sys.stderr, flush=True)
    print('\r' + ' ' * 60 + '\r', end='', file=sys.stderr, flush=True)
    return times


def sweep(title, limit, chains, rounds, args):
    """Times the chains with every value of a limit, and with what the core uses by itself, and shows how they
    compare."""
    values = limit.values
    settings = [*values, None]  # None leaves it to the core
    workers = {value: Worker(args, {limit.variable: value} if value else {}) for value in settings}
    own = workers[None].ask('limits')[limit.variable]
    chains = fitted(chains, workers[None].ask)
    # Values the core makes the same of are the same work, which is only timed once.
    groups, key_of = [], {}
    for chain in chains:
        group = {}
        for value in settings:
            key = key_of[chain.name, value] = chain.name, json.dumps(workers[value].ask('trees', chain))
            group.setdefault(key, lambda ask=workers[value].ask, chain=chain: ask('time', chain))
        groups.append(group)
    if all(len(group) == 1 for group in groups):
        sys.exit(f'This VapourSynth ignores {limit.variable}, so there is nothing to measure.')
    times = rounds_of(title, groups, rounds)
    for each in workers.values():
        each.close()

    # Every time as the logarithm of its ratio to the others of its chain and round, whatever the speed was just then.
    ratios = {key: [] for key in times}
    for group in groups:
        for number in range(rounds):
            mean = statistics.fmean(math.log(times[key][number]) for key in group)
            for key in group:
                ratios[key].append(math.log(times[key][number]) - mean)
    table = {}
    for chain in chains:
        row = [statistics.median(ratios[key_of[chain.name, value]]) for value in settings]
        table[chain.name] = [math.exp(ratio - min(row)) for ratio in row]
    average = [statistics.geometric_mean(column) for column in zip(*table.values())]
    fastest = average.index(min(average[:-1]))
    costs = [each / average[fastest] - 1 for each in average]
    # How sure the costs are: how much they differ when every round is averaged on its own.
    by_round = [[statistics.fmean(ratios[key_of[chain.name, value]][number] for chain in chains) for value in settings]
                for number in range(rounds)]
    errors = [2 * statistics.stdev(row[i] - row[fastest] for row in by_round) / math.sqrt(rounds)
              for i in range(len(settings))]
    close = [cost <= max(CLOSE, error) for cost, error in zip(costs, errors)]
    result = {
        'variable': limit.variable, 'values': values, 'costs': costs[:-1], 'errors': errors[:-1], 'close': close[:-1],
        'fastest': values[fastest],
        # what the core uses by itself on this computer
        'own': own, 'own_cost': costs[-1], 'own_error': errors[-1], 'own_close': close[-1],
        # of each chain in a row, the last one with the core's own
        'noise': statistics.median(statistics.stdev(each) for each in ratios.values()), 'table': table,
        # for every chain what the core made of it, with which values, and all the times
        'measured': {chain.name: [{'values': [value for value in settings if key_of[chain.name, value] == key],
                                   'trees': json.loads(key[1]), 'ms': times[key]} for key in group]
                     for chain, group in zip(chains, groups)},
    }

    print(f'\n{title}: time per frame, 1.00 is the fastest of a row')
    print(f"{'':38}" + ''.join(f"{size_text(value).replace('iB', '').replace(' ', ''):>6}" for value in values)
          + f"{'own':>6}")
    for name, row in [*table.items(), ('average', [1 + cost for cost in costs])]:
        print(f'{name:38}' + ''.join(f'{ratio:6.2f}' for ratio in row))
    print(f"Fastest: {size_text(values[fastest])}. About as fast: {close_text(result)}.")
    print(f"The core's own value, {size_text(own)}, costs {costs[-1]:.1%} (+-{errors[-1]:.1%})"
          + (', close enough to keep it.' if close[-1] else '.'), flush=True)
    return result


def check(chains, chosen, rounds, args):
    """Times the chains with the core's own values, the chosen ones and without tiling."""
    settings = {"the core's values": {}, 'no tiling': {'VS_TILED_FUSION': 0}}
    if chosen:
        settings['the chosen values'] = chosen
    workers = {name: Worker(args, variables) for name, variables in settings.items()}
    chains = fitted(chains, workers["the core's values"].ask)
    times = rounds_of('Checking', [{(chain.name, name): lambda ask=each.ask, chain=chain: ask('time', chain)
                                    for name, each in workers.items()} for chain in chains], rounds)
    for each in workers.values():
        each.close()
    print(f"\n{'Closer to real scripts, ms per frame':38}" + ''.join(f'{name:>19}' for name in settings))
    result = {chain.name: {name: statistics.median(times[chain.name, name]) for name in settings} for chain in chains}
    for name, row in result.items():
        print(f'{name:38}' + ''.join(f'{ms:19.3f}' for ms in row.values()))
    return result


def size_text(size):
    return f'{size / MIB:.3g} MiB' if size >= MIB else f'{size / KIB:.4g} KiB'


def close_text(result):
    """The values around the fastest that are about as fast."""
    values, close = result['values'], result['close']
    first = last = values.index(result['fastest'])
    while first > 0 and close[first - 1]:
        first -= 1
    while last + 1 < len(values) and close[last + 1]:
        last += 1
    return size_text(values[first]) if first == last else f'{size_text(values[first])} to {size_text(values[last])}'


def compare(files):
    results = []
    for file in files:
        # Windows leaves wildcards to the program
        for name in sorted(glob.glob(file)) or [file]:
            with open(name, encoding='utf-8') as f:
                results.append(json.load(f))
    for which, title, level in (('band', 'Band budget', 2), ('ring', 'Ring memory', 3)):
        print(f'{title:44}{"threads":>8}{f"L{level} per thread":>22}{"fastest":>10}   {"about as fast":20}'
              f'{"core's own":>10}{"costs":>8}')
        for result in results:
            machine, found = result['machine'], result[which]
            name = re.sub(r'\((R|TM)\)| CPU| @.*| \d+-Core Processor', '', machine['cpu'])
            name += f", {machine['note']}" if machine['note'] else ''
            # it was one of the values before the core looked at the cache
            own = found['own_cost'] if 'own_cost' in found else found['costs'][found['values'].index(found['own'])]
            print(f"{name[:43]:44}{machine['threads']:8}{per_thread(machine['caches'], level):>22}"
                  f"{size_text(found['fastest']):>10}   {close_text(found):20}{size_text(found['own']):>10}{own:8.1%}")
        values = [value for value in results[0][which]['values']
                  if all(value in each[which]['values'] for each in results)]
        costs = [[each[which]['costs'][each[which]['values'].index(value)] for each in results] for value in values]
        print(f'\n{"One value for all of them":44}' + ''.join(f'{size_text(value):>9}' for value in values))
        print(f'{"  costs on average":44}' + ''.join(f'{statistics.fmean(each):9.1%}' for each in costs))
        print(f'{"  costs where it suits least":44}' + ''.join(f'{max(each):9.1%}' for each in costs) + '\n')


# The part that describes the computer. Nothing here is needed to measure, so it may fail on systems it doesn't know.

def output_of(*command):
    return subprocess.run(command, capture_output=True, text=True, env={**os.environ, 'LC_ALL': 'C'}).stdout


def cpu_name():
    names = []
    with contextlib.suppress(Exception):
        if sys.platform == 'win32':
            import winreg
            with winreg.OpenKey(winreg.HKEY_LOCAL_MACHINE, r'HARDWARE\DESCRIPTION\System\CentralProcessor\0') as key:
                names = [winreg.QueryValueEx(key, 'ProcessorNameString')[0]]
        elif sys.platform == 'darwin':
            names = [output_of('sysctl', '-n', 'machdep.cpu.brand_string')]
        else:
            with open('/proc/cpuinfo') as f:
                names = re.findall(r'^model name\s*: (.+)$', f.read(), re.M)
            # it has none for ARM, where lscpu knows them, one for every kind of core
            names = names or re.findall(r'^\s*Model name:\s*(.+)$', output_of('lscpu'), re.M)
    names = dict.fromkeys(name.strip() for name in names if name.strip(' -\n'))
    return ' + '.join(names) or platform.processor() or platform.machine() or 'unknown CPU'


def windows_caches():
    import ctypes
    from ctypes import wintypes
    get = ctypes.WinDLL('kernel32').GetLogicalProcessorInformationEx
    get.argtypes = [ctypes.c_int, ctypes.c_void_p, ctypes.POINTER(wintypes.DWORD)]
    relation_cache, length = 2, wintypes.DWORD(0)
    get(relation_cache, None, ctypes.byref(length))
    buffer = ctypes.create_string_buffer(length.value)
    get(relation_cache, buffer, ctypes.byref(length))
    mask, distance = ('Q', 16) if struct.calcsize('P') == 8 else ('I', 12)
    process = ctypes.WinDLL('kernel32').GetProcessAffinityMask
    process.argtypes = [ctypes.c_void_p, ctypes.c_void_p, ctypes.c_void_p]
    allowed, system = ctypes.c_size_t(0), ctypes.c_size_t(0)
    process(-1, ctypes.byref(allowed), ctypes.byref(system))  # nothing for a process in several groups
    at = 0
    while at < length.value:
        # CACHE_RELATIONSHIP after its kind and size, with 0 for one group of threads before Windows 11
        level, _, _, size, kind = struct.unpack_from('<BBHII', buffer, at + 8)
        groups = struct.unpack_from('<H', buffer, at + 38)[0] or 1
        masks = [struct.unpack_from('<' + mask, buffer, at + 40 + n * distance)[0] for n in range(groups)]
        shared = sum((each & (allowed.value or -1)).bit_count() for each in masks)
        if kind != 1 and shared:  # 1 is for instructions
            yield level, size, shared
        at += struct.unpack_from('<I', buffer, at + 4)[0]


def linux_caches(root='/sys/devices/system/cpu', allowed=None):
    allowed = allowed or os.sched_getaffinity(0)
    seen = set()
    for folder in glob.glob(os.path.join(root, 'cpu[0-9]*', 'cache', 'index[0-9]*')):
        def read(name):
            with open(os.path.join(folder, name)) as f:
                return f.read().strip()
        with contextlib.suppress(OSError, ValueError, AttributeError):
            level, kind, shared = int(read('level')), read('type'), read('shared_cpu_list')
            number, unit = re.fullmatch(r'(\d+)([KMG]?)', read('size')).groups()
            ranges = [part.split('-') for part in shared.split(',')]
            cpus = allowed & {cpu for part in ranges for cpu in range(int(part[0]), int(part[-1]) + 1)}
            if kind != 'Instruction' and cpus and (level, shared) not in seen:
                seen.add((level, shared))
                yield level, int(number) * {'': 1, 'K': KIB, 'M': MIB, 'G': 2**30}[unit], len(cpus)


def mac_caches(text=None):
    text = text or output_of('sysctl', 'hw')
    values = {name: int(value) for name, value in re.findall(r'^hw\.([\w.]+): (\d+)$', text, re.M)}
    names = {1: 'l1dcachesize', 2: 'l2cachesize', 3: 'l3cachesize'}
    parts = [part for part in ('perflevel0.', 'perflevel1.') if part + 'logicalcpu' in values]
    for part in parts:  # Apple's fast and efficient cores
        for level, name in names.items():
            if values.get(part + name):
                shared = values.get(f'{part}cpusperl{level}', 1)
                yield from [(level, values[part + name], shared)] * max(1, values[part + 'logicalcpu'] // shared)
    if not parts:  # Intel, where one line has the threads in all, sharing the L1, sharing the L2 and so on
        shares = [int(number) for number in re.search(r'^hw\.cacheconfig: ([\d ]+)$', text, re.M).group(1).split()]
        for level, name in names.items():
            if values.get(name):
                yield from [(level, values[name], shares[level])] * max(1, shares[0] // shares[level])


def caches():
    """Every kind of cache for data as its level, its bytes, how many threads share one and how many there are, for the
    threads this process may use."""
    found = {}
    with contextlib.suppress(Exception):
        systems = {'win32': windows_caches, 'darwin': mac_caches}
        for cache in systems.get(sys.platform, linux_caches)():
            found[cache] = found.get(cache, 0) + 1
    return [[*cache, count] for cache, count in sorted(found.items())]


def per_thread(found, level):
    """How much cache of a level there is for every thread, from the least to the most where that differs."""
    shares = sorted({size / shared for each, size, shared, _ in found if each == level})
    return ' to '.join(f'{share / MIB:.3g} MiB' for share in dict.fromkeys(shares[:1] + shares[-1:])) or '-'


def run(args):
    start = time.perf_counter()
    first = Worker(args, {})
    machine = {'cpu': cpu_name(), 'system': platform.platform(), 'caches': caches(), 'note': args.note,
               **first.ask('about')}
    first.close()
    print(', '.join([machine['cpu'], f"{machine['threads']} threads", machine['system'],
                     f"VapourSynth {machine['vapoursynth']}", machine['filters']]))
    print(', '.join(f'L{level}: {count} x {size_text(size)} for {shared} threads each'
                    for level, size, shared, count in machine['caches']) or 'cache sizes unknown', flush=True)

    band, ring, rounds = BAND, RING, max(2, args.rounds)
    band_chains, ring_chains, checks = BAND_CHAINS, RING_CHAINS, CHECKS
    if args.quick:
        band, ring = (limit._replace(values=[limit.values[i] for i in (0, 3, -1)]) for limit in (BAND, RING))
        band_chains, ring_chains, checks, rounds = BAND_CHAINS[:1], RING_CHAINS[1:2], CHECKS[:1], 2
    # Twice as many rounds for the first, where the differences are smaller and everything takes less time.
    result = {'machine': machine, 'band': sweep('Band budget', band, band_chains, 2 * rounds, args),
              'ring': sweep('Ring memory', ring, ring_chains, rounds, args)}
    # The core's own value unless another one is clearly faster.
    chosen = {found['variable']: found['fastest'] for found in (result['band'], result['ring'])
              if not found['own_close']}
    result['check'] = check(checks, chosen, rounds, args)
    if max(result['band']['noise'], result['ring']['noise']) > 0.1:
        print('\nThe same work took very different times, so other programs were probably running. Better try again.')
    if chosen:
        print('\nResult: this computer is faster with ' + ' '.join(f'{name}={value}' for name, value in chosen.items()))
    else:
        print("\nResult: the core's own values suit this computer.")
    if args.quick:
        print('This was only a quick try, so the result means nothing.')
    print(f'Took {(time.perf_counter() - start) / 60:.1f} minutes.')
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--compare', nargs='+', metavar='FILE', help='show the files of several computers')
    parser.add_argument('--out', help='the file to write, tiling-<cpu>-<date and time>.json if not given')
    parser.add_argument('--note', default='', help='kept in the file, such as "while encoding"')
    parser.add_argument('--rounds', type=int, default=5, help='how often everything is timed (5), more is more exact')
    parser.add_argument('--threads', type=int, default=0, help='how many threads to use instead of all')
    parser.add_argument('--quick', action='store_true', help='only see whether it runs, the result means nothing')
    parser.add_argument('--worker', action='store_true', help=argparse.SUPPRESS)
    args = parser.parse_args()
    if args.worker:
        return worker(args)
    if args.compare:
        return compare(args.compare)
    import_vapoursynth()
    cpu = re.sub(r'[^A-Za-z0-9]+', '-', cpu_name()).strip('-')[:40]
    out = os.path.abspath(args.out or f"tiling-{cpu}-{time.strftime('%Y%m%d-%H%M%S')}.json")
    existed = os.path.exists(out)
    open(out, 'a', encoding='utf-8').close()  # fails now if it does, instead of after everything is measured
    try:
        result = run(args)
    except BaseException:
        if not existed:
            os.remove(out)
        raise
    with open(out, 'w', encoding='utf-8') as f:
        json.dump(result, f)
    print(f'Everything measured is in {out}')


if __name__ == '__main__':
    try:
        main()
    except KeyboardInterrupt:
        if '--worker' in sys.argv:
            os._exit(1)  # at once, without waiting for the frames being made
        sys.exit('\nStopped.')
