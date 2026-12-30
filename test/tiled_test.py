# Tiled filters (createTiledVideoFilter): filters running together in bands of rows must give
# exactly what the same filters give producing whole frames. A tiled node only runs together with
# its consumer when nothing caches its frames, so the same graph with a second consumer on every
# intermediate node is the whole frame reference, built in the same process. Frame maps
# (createFrameMapVideoFilter: Trim, Splice and the other filters that only pick frames or set
# properties) are seen through, so the filters behind them run together at the picked frame, and
# so are plane maps (createPlaneMapVideoFilter: ShufflePlanes, SplitPlanes, CopyFrameProps).
import ast
import concurrent.futures
import ctypes
import os
import random
import struct
import subprocess
import sys
import time
import unittest

import vapoursynth as vs

try:
    from gputestsupport import HAVE_GPU
except ImportError:
    from test.gputestsupport import HAVE_GPU

core = vs.core

FUSION_DISABLED = os.environ.get('VS_TILED_FUSION') == '0'
# The budgets, which are set to measure them, change which filters run together and in how many rows at
# a time as well. The tests that look at that count on certain ones, while those that compare frames
# hold for any.
BUDGETS_SET = 'VS_TILED_BAND_BUDGET' in os.environ or 'VS_TILED_RING_MEMORY' in os.environ
checks_plans = unittest.skipIf(FUSION_DISABLED or BUDGETS_SET, 'needs fusion with the usual budgets')
# How much the rings of a tree may take follows the computer's L3 cache, which would make the tests
# of that expect something else on every computer. The core reads this when it plans its first tree.
RING_LIMIT = 2**20
os.environ.setdefault('VS_TILED_RING_MEMORY', str(RING_LIMIT))

# Heights just above a power of two, so the rings wrap with a short last band, in every plane.
SIZES = [(96, 262), (40, 130)]
FORMATS = [vs.GRAY8, vs.YUV420P8, vs.YUV420P10, vs.YUV444P16, vs.YUV444PS, vs.YUV420PH]

CONV3 = [1, 2, 1, 2, 4, 2, 1, 2, 1]
# what a tree may compute again of the filters other trees read too (maxRecomputed in vstiled.cpp)
RECOMPUTED = 16


def has_ring_limit():
    """Whether the core uses RING_LIMIT. A debug build on Windows doesn't, as its C runtime copied the
    environment when it was loaded. The 8 rings behind 9 convolutions take 32 bytes for each of the width."""
    def together(width):
        clip = core.std.BlankClip(format=vs.GRAY8, width=width, height=64)
        for _ in range(9):
            clip = core.std.Convolution(clip, matrix=CONV3)
        return len(clip.tiled_plan().nodes) == 9
    return together(RING_LIMIT // 32) and not together(RING_LIMIT // 32 + 64)


checks_ring_limit = unittest.skipIf(FUSION_DISABLED or BUDGETS_SET or not has_ring_limit(),
                                    'needs fusion and a ring limit of 1 MiB')


def noise(fmt, width, height, length=3, seed=1):
    """Pseudo-random samples over each format's whole range, written row by row. Frame n has the
    properties N = n and Seed = seed, which tell where a frame came from."""
    blank = core.std.BlankClip(format=fmt, width=width, height=height, length=length)

    def fill(n, f):
        out = f.copy()
        rng = random.Random(seed * 1000 + n)
        ff = out.format
        for p in range(ff.num_planes):
            w = out.width >> (ff.subsampling_w if p else 0)
            h = out.height >> (ff.subsampling_h if p else 0)
            ptr = out.get_write_ptr(p).value
            stride = out.get_stride(p)
            for y in range(h):
                if ff.sample_type == vs.INTEGER and ff.bytes_per_sample == 1:
                    row = rng.randbytes(w)
                elif ff.sample_type == vs.INTEGER:
                    row = struct.pack(f'={w}H', *(rng.getrandbits(ff.bits_per_sample) for _ in range(w)))
                elif ff.bytes_per_sample == 2:
                    row = struct.pack(f'={w}e', *(rng.random() for _ in range(w)))
                else:
                    row = struct.pack(f'={w}f', *(rng.random() * 1.2 - 0.1 for _ in range(w)))
                ctypes.memmove(ptr + y * stride, row, len(row))
        out.props['N'] = n
        return out

    return core.std.SetFrameProps(core.std.ModifyFrame(blank, blank, fill), _Matrix=1, Source=fmt, Seed=seed)


def planes(frame):
    return [memoryview(frame[p]).tobytes() for p in range(frame.format.num_planes)]


# The flips, and whether each reverses the samples of a row and the order of the rows.
FLIPS = [('FlipHorizontal', True, False), ('FlipVertical', False, True), ('Turn180', True, True)]


def flipped(frame, horizontal, vertical):
    """planes(frame) flipped here, row by row and sample by sample."""
    size = frame.format.bytes_per_sample
    out = []
    for p, data in enumerate(planes(frame)):
        height = frame.height >> (frame.format.subsampling_h if p else 0)
        length = len(data) // height
        rows = [data[y * length:(y + 1) * length] for y in range(height)]
        if vertical:
            rows.reverse()
        if horizontal:
            rows = [b''.join(row[x:x + size] for x in range(length - size, -1, -size)) for row in rows]
        out.append(b''.join(rows))
    return out


class TiledTest(unittest.TestCase):
    def setUp(self):
        self.timing = core.timings.enabled
        self.threads = core.num_threads
        core.timings.enabled = True
        self.pins = []

    def tearDown(self):
        core.timings.enabled = self.timing
        core.num_threads = self.threads
        self.pins.clear()

    def pin(self, clip):
        """Forces a cache on clip, which makes it produce whole frames of its own instead of
        running together with its consumer, even one cheap enough to be computed again."""
        core.std.SetVideoCache(clip, mode=1)
        self.pins.append(clip)
        return clip

    def assertSameAsWholeFrames(self, build, frames=3):
        """build(keep) makes a graph, passing every intermediate clip through keep. frames None
        compares every frame."""
        tiled = build(lambda clip: clip)
        whole = build(self.pin)
        self.assertGreater(len(self.pins), 0)
        self.assertEqual(tiled.num_frames, whole.num_frames)
        for n in range(tiled.num_frames if frames is None else frames):
            a = tiled.get_frame(n)
            b = whole.get_frame(n)
            for p, (pa, pb) in enumerate(zip(planes(a), planes(b))):
                self.assertEqual(pa, pb, f'frame {n} plane {p}')
            self.assertEqual(dict(a.props), dict(b.props), f'frame {n} properties')
        self.pins.clear()
        return tiled

    def assertNeverComputed(self, unread, *outputs):
        """No row of any of unread was computed: none was requested as a frame, which its own time
        would show, and no filter computed rows together with outputs, which they would list."""
        self.assertEqual([clip.timings for clip in unread], [0] * len(unread))
        self.assertEqual([out.unit_members for out in outputs], [()] * len(outputs))

    def for_each_format(self, check):
        for fmt in FORMATS:
            for width, height in SIZES:
                with self.subTest(format=core.get_video_format(fmt).name, size=(width, height)):
                    check(noise(fmt, width, height), core.get_video_format(fmt))

    @checks_plans
    def test_unread_input_is_never_computed(self):
        # Where running together shows from the outside: an input none of whose rows are read is
        # skipped when it runs together with its consumer, and computed in full when it is
        # requested as a frame, which is what the pin forces.
        src = noise(vs.YUV420P8, 64, 66)
        unread_b = core.std.Invert(src)
        unread_a = core.std.Invert(src)
        pinned = self.pin(core.std.Invert(src))
        outputs = [
            core.std.Merge(src, unread_b, weight=0),  # every plane is clipa's
            core.std.Merge(unread_a, src, weight=1),  # every plane is clipb's
            core.std.Merge(src, pinned, weight=0),
        ]
        for out in outputs:
            for n in range(3):
                self.assertEqual(planes(out.get_frame(n)), planes(src.get_frame(n)))
        self.assertNeverComputed([unread_b, unread_a], *outputs)
        self.assertGreater(pinned.timings, 0)

    @checks_plans
    def test_filters_running_together_are_timed_as_one(self):
        # They share bands, rings and caches, so no part of the time is any one's: it is the time
        # of the filter whose frames were requested, which lists the others instead, with in how
        # many of its frames each ran. Resetting its time resets the list.
        core.num_threads = 1
        src = core.std.BlankClip(format=vs.YUV420P8, width=1280, height=720, length=4, keep=True)
        a = core.std.Invert(src)
        b = core.std.Convolution(a, matrix=CONV3)
        c = core.std.Median(b)
        d = core.std.Invert(c)
        d.get_frame(0)
        self.assertEqual(len(d.unit_members), 3)
        for node in (src, a, b, c, d):
            node.timings = 0
        self.assertEqual(d.unit_members, ())
        start = time.perf_counter_ns()
        for n in range(1, 4):
            d.get_frame(n)
        elapsed = time.perf_counter_ns() - start
        self.assertEqual([node.timings for node in (a, b, c)], [0, 0, 0])
        self.assertGreater(d.timings, 0)
        self.assertLessEqual(d.timings, elapsed)
        self.assertEqual([(node.node_name, frames) for node, frames in d.unit_members], [('Invert', 3), ('Convolution', 3), ('Median', 3)])
        self.assertEqual([node.unit_members for node in (src, a, b, c)], [(), (), (), ()])

    @checks_plans
    def test_inputs_run_together_while_threads_are_idle(self):
        # A filter reading several inputs runs them together with itself one after the other, also
        # when the pool has threads with nothing to do, as one frame requested at a time leaves it.
        # Requesting them as frames instead, to compute them at the same time, cost throughput
        # whenever frames were in flight.
        core.num_threads = 4
        src = core.std.BlankClip(format=vs.YUV420P8, width=640, height=480, length=2, keep=True)
        a = core.std.Invert(core.std.Median(src))
        b = core.std.Invert(core.std.Minimum(src))
        out = core.std.Merge(a, b)
        out.get_frame(0)
        self.assertEqual([a.timings, b.timings], [0, 0])
        self.assertEqual([node.node_name for node, _ in out.unit_members], ['Median', 'Invert', 'Minimum', 'Invert'])

    @checks_plans
    def test_filters_computing_no_rows_are_no_unit_members(self):
        # A crop keeping one of two stacked clips reads no rows of the filter making the other one,
        # which runs together with it all the same, computing nothing.
        for crop, kept in ((dict(bottom=128), 'Invert'), (dict(top=128), 'Median')):
            with self.subTest(kept):
                src = core.std.BlankClip(format=vs.GRAY8, width=128, height=128, length=1)
                out = core.std.CropRel(core.std.StackVertical([core.std.Invert(src), core.std.Median(src)]), **crop)
                out.get_frame(0)
                self.assertEqual([node.node_name for node, _ in out.unit_members], [kept, 'StackVertical'])

    def test_pointwise(self):
        def check(src, f):
            integer = f.sample_type == vs.INTEGER

            def build(keep):
                c = keep(core.std.Invert(src))
                c = keep(core.std.Limiter(c, min=16 if integer else 0.1, max=200 if integer else 0.8))
                c = keep(core.std.Binarize(c, threshold=100 if integer else 0.4, planes=[0]))
                c = keep(core.std.Levels(c, gamma=1.7))
                return core.std.InvertMask(c)
            self.assertSameAsWholeFrames(build)
        self.for_each_format(check)

    def test_halo_filters(self):
        def check(src, f):
            def build(keep):
                c = keep(core.std.Convolution(src, matrix=CONV3))
                c = keep(core.std.Median(c))
                c = keep(core.std.Minimum(c, coordinates=[0, 1, 0, 1, 1, 0, 1, 0]))
                c = keep(core.std.Sobel(c))
                c = keep(core.std.Invert(c))
                c = keep(core.std.Deflate(c))
                c = keep(core.std.Inflate(c))
                c = keep(core.std.Prewitt(c))
                return core.std.Maximum(c)
            self.assertSameAsWholeFrames(build)
        self.for_each_format(check)

    def test_planes_passed_through(self):
        def check(src, f):
            def build(keep):
                c = keep(core.std.Invert(src, planes=[0]))
                if f.num_planes > 1:
                    c = keep(core.std.Convolution(c, matrix=CONV3, planes=[1]))
                    c = keep(core.std.Invert(c, planes=[2]))
                c = keep(core.std.Median(c, planes=[0]))
                return core.std.Invert(c, planes=[0])
            self.assertSameAsWholeFrames(build)
        self.for_each_format(check)

    def test_properties(self):
        src = noise(vs.YUV420P8, 64, 66)

        def build(keep):
            c = keep(core.std.Invert(src))
            c = keep(core.std.SetFrameProps(c, A=1, Text='abc'))
            c = keep(core.std.Invert(c))
            c = keep(core.std.SetFrameProp(c, prop='B', intval=[2, 3]))
            c = keep(core.std.RemoveFrameProps(c, props=['Source', '_Mat*']))
            c = keep(core.std.SetFieldBased(c, value=1))
            return core.std.Convolution(c, matrix=CONV3)
        out = self.assertSameAsWholeFrames(build)
        props = out.get_frame(0).props
        text = props['Text']
        text = text.decode() if isinstance(text, bytes) else text
        self.assertEqual((props['A'], text, list(props['B']), props['_FieldBased']), (1, 'abc', [2, 3], 1))
        self.assertNotIn('Source', props)
        self.assertNotIn('_Matrix', props)

    def test_multiple_inputs(self):
        def check(src, f):
            integer = f.sample_type == vs.INTEGER

            def build(keep):
                a = keep(core.std.Invert(src))
                b = keep(core.std.Limiter(src, min=30 if integer else 0.1))
                m = keep(core.std.Merge(a, b, weight=[0.3, 0.0] if f.num_planes > 1 else 0.3))
                d = keep(core.std.MakeDiff(m, keep(core.std.Convolution(src, matrix=CONV3))))
                d = keep(core.std.MergeDiff(keep(core.std.Invert(d)), keep(core.std.Median(src)), planes=[0]))
                return core.std.Expr([d, keep(core.std.Invert(src)), src], 'x y + z - abs 2 /')
            self.assertSameAsWholeFrames(build)
        self.for_each_format(check)

    def test_planes_from_the_second_clip(self):
        def check(src, f):
            def build(keep):
                a = keep(core.std.Median(keep(core.std.Invert(src))))
                b = keep(core.std.Convolution(src, matrix=CONV3))
                weights = [1.0, 0.25, 0.0] if f.num_planes > 1 else 1.0
                m = keep(core.std.Merge(a, b, weight=weights))
                return core.std.Invert(m)
            self.assertSameAsWholeFrames(build)
            # weight 1 is clipb's plane, unchanged
            b = core.std.Convolution(src, matrix=CONV3)
            merged = core.std.Merge(core.std.Invert(src), b, weight=[1.0, 0.25, 0.0] if f.num_planes > 1 else 1.0)
            self.assertEqual(planes(merged.get_frame(0))[0], planes(b.get_frame(0))[0])
        self.for_each_format(check)

    def test_second_clip_with_fewer_planes(self):
        src = noise(vs.YUV444P8, 64, 66)
        table = [(x ^ y) for y in range(256) for x in range(256)]

        def build(keep):
            gray = keep(core.std.Invert(keep(core.std.ShufflePlanes(src, 0, vs.GRAY))))
            c = keep(core.std.Lut2(keep(core.std.Median(src)), gray, planes=[0], lut=table))
            return core.std.Invert(c)
        self.assertSameAsWholeFrames(build)

    def test_luts(self):
        def check(src, f):
            if f.sample_type != vs.INTEGER or f.bits_per_sample > 10:
                return
            size = 1 << f.bits_per_sample

            def build(keep):
                c = keep(core.std.Lut(keep(core.std.Invert(src)), lut=[(x * 3 + 7) % size for x in range(size)]))
                c = keep(core.std.Lut(c, planes=[0], lut=[size - 1 - x // 2 for x in range(size)]))
                if size == 256:  # a 10+10 bit Lut2 table has a million entries
                    c = keep(core.std.Lut2(c, keep(core.std.Median(src)), lut=[(x + y) % size for y in range(size) for x in range(size)]))
                return core.std.Lut(keep(core.std.Invert(c)), bits=16, lut=[(x * 77) & 0xFFFF for x in range(size)])
            self.assertSameAsWholeFrames(build)
        self.for_each_format(check)

    def test_expr_format_change(self):
        def check(src, f):
            dst = core.query_video_format(f.color_family, vs.FLOAT, 32, f.subsampling_w, f.subsampling_h)

            def build(keep):
                c = keep(core.std.Expr(keep(core.std.Invert(src)), 'x 3 *', format=dst.id))
                c = keep(core.std.Convolution(c, matrix=CONV3))
                if f.num_planes > 1:
                    c = keep(core.std.Expr(c, ['x 1 +', '']))
                return core.std.Invert(c)
            self.assertSameAsWholeFrames(build)
        self.for_each_format(check)

    def test_shorter_input_repeats_its_last_frame(self):
        # an input one frame shorter still runs together with the filter past its end, one that is
        # shorter than that is requested as a frame there
        src = noise(vs.YUV420P8, 64, 66, length=5)
        for length in (2, 4):
            def build(keep):
                short = keep(core.std.Invert(keep(src[:length])))
                return core.std.Invert(keep(core.std.Merge(keep(core.std.Invert(src)), short, weight=0.6)))
            with self.subTest(length=length):
                self.assertSameAsWholeFrames(build, frames=None)

    def test_long_chain(self):
        # longer than one tree may be, so it is cut into several
        src = noise(vs.YUV420P8, 64, 66, length=2)

        def build(keep):
            c = src
            for i in range(70):
                c = keep(core.std.Invert(c) if i % 3 else core.std.Median(c))
            return c
        self.assertSameAsWholeFrames(build, frames=2)

    def test_frame_maps(self):
        def check(src, f):
            other = noise(f.id, src.width, src.height, length=5, seed=2)

            def build(keep):
                a = keep(core.std.Trim(keep(core.std.Invert(src)), first=1))
                b = keep(core.std.Reverse(keep(core.std.Convolution(other, matrix=CONV3))))
                c = keep(core.std.Merge(a, keep(core.std.Trim(b, length=2)), weight=0.3))
                d = keep(core.std.Interleave([c, keep(core.std.Trim(keep(core.std.Median(other)), first=3))]))
                d = keep(core.std.SelectEvery(keep(core.std.Invert(d)), cycle=2, offsets=[1, 0]))
                e = keep(core.std.Splice([keep(core.std.AssumeFPS(keep(core.std.Invert(other)), fpsnum=50)), d]))
                e = keep(core.std.DeleteFrames(keep(core.std.DuplicateFrames(e, frames=[2])), frames=[0]))
                return core.std.Invert(keep(core.std.SetFrameProp(e, prop='P', intval=[1])))
            self.assertSameAsWholeFrames(build, frames=None)
        self.for_each_format(check)

    def test_frame_maps_pick_the_right_frames(self):
        # Each frame map between two tiled filters: frame n is the source frame the map picks,
        # unchanged, with its properties and the duration the map gives it.
        src = noise(vs.GRAY8, 32, 34, length=7)
        other = noise(vs.GRAY8, 32, 34, length=4, seed=2)

        def a():
            return core.std.Invert(src)

        def b():
            return core.std.Invert(other)

        cases = [
            ('Trim', core.std.Trim(a(), first=2, last=5), [(src, n) for n in (2, 3, 4, 5)], None),
            ('Reverse', core.std.Reverse(a()), [(src, n) for n in (6, 5, 4, 3, 2, 1, 0)], None),
            ('Loop', core.std.Loop(core.std.Trim(a(), length=3), times=3), [(src, n) for n in (0, 1, 2) * 3], None),
            ('SelectEvery', core.std.SelectEvery(a(), cycle=3, offsets=[2, 0]), [(src, n) for n in (2, 0, 5, 3, 6)], (1, 16)),
            ('Interleave', core.std.Interleave([a(), b()]),
             [(src, 0), (other, 0), (src, 1), (other, 1), (src, 2), (other, 2), (src, 3), (other, 3), (src, 4), (other, 3), (src, 5), (other, 3), (src, 6)], (1, 48)),
            ('Splice', core.std.Splice([core.std.Trim(a(), length=2), b(), core.std.Trim(a(), first=5)]),
             [(src, 0), (src, 1)] + [(other, n) for n in range(4)] + [(src, 5), (src, 6)], None),
            ('DuplicateFrames', core.std.DuplicateFrames(a(), frames=[4, 1]), [(src, n) for n in (0, 1, 1, 2, 3, 4, 4, 5, 6)], None),
            ('DeleteFrames', core.std.DeleteFrames(a(), frames=[3, 0]), [(src, n) for n in (1, 2, 4, 5, 6)], None),
            ('FreezeFrames', core.std.FreezeFrames(a(), first=[1], last=[3], replacement=[6]), [(src, n) for n in (0, 6, 6, 6, 4, 5, 6)], None),
            ('AssumeFPS', core.std.AssumeFPS(a(), fpsnum=10), [(src, n) for n in range(7)], (1, 10)),
            ('SetFieldBased', core.std.SetFieldBased(a(), value=2), [(src, n) for n in range(7)], None),
        ]
        for name, mapped, expected, duration in cases:
            with self.subTest(name):
                out = core.std.Invert(mapped)
                self.assertEqual(out.num_frames, len(expected))
                for n, (clip, m) in enumerate(expected):
                    got = out.get_frame(n)
                    want = clip.get_frame(m)
                    self.assertEqual(planes(got), planes(want), f'frame {n}')
                    self.assertEqual((got.props['Seed'], got.props['N']), (want.props['Seed'], m), f'frame {n}')
                    if duration:
                        self.assertEqual((got.props['_DurationNum'], got.props['_DurationDen']), duration, f'frame {n}')
                    else:
                        self.assertEqual((got.props['_DurationNum'], got.props['_DurationDen']), (1, 24), f'frame {n}')

    def test_deleteframes_skips_every_run(self):
        # Frames deleted at the start, in runs, alone and at the end: frame n is the nth frame kept,
        # the first one after each run too, requested itself or read by a tiled filter.
        src = noise(vs.GRAY8, 16, 16, length=40)
        deleted = [39, 0, 1, 2, 5, 9, 10, 11, 12, 20, 22, 24, 37, 38]
        kept = [n for n in range(40) if n not in deleted]
        mapped = core.std.DeleteFrames(src, frames=deleted)
        for out in (mapped, core.std.Invert(mapped)):
            self.assertEqual([frame.props['N'] for frame in out.frames()], kept)

    def test_duplicated_and_frozen_frames_are_found(self):
        # Frames duplicated once and several times, next to each other, alone and at the ends, and
        # ranges frozen the same ways: requested itself or read by a tiled filter, every frame is
        # the one that writing them all out gives. The lists don't have to be in order.
        src = noise(vs.GRAY8, 16, 16, length=40)
        duplicated = [39, 0, 9, 7, 8, 9, 0, 21, 9, 39]
        expected = [n for n in range(40) for _ in range(1 + duplicated.count(n))]
        mapped = core.std.DuplicateFrames(src, frames=duplicated)
        for out in (mapped, core.std.Invert(mapped)):
            self.assertEqual([frame.props['N'] for frame in out.frames()], expected)
        ranges = [(38, 39, 3), (5, 9, 0), (0, 1, 5), (4, 4, 30), (20, 12, 39)]
        expected = list(range(40))
        for first, last, replacement in ranges:
            for n in range(min(first, last), max(first, last) + 1):
                expected[n] = replacement
        mapped = core.std.FreezeFrames(src, *zip(*ranges))
        for out in (mapped, core.std.Invert(mapped)):
            self.assertEqual([frame.props['N'] for frame in out.frames()], expected)

    @checks_plans
    def test_frame_maps_are_seen_through(self):
        # test_unread_input_is_never_computed with frame maps between: the filters behind them
        # run together with the consumer, which never reads them, so they are never computed
        src = noise(vs.YUV420P8, 64, 66, length=6)
        unread = [core.std.Invert(src) for _ in range(4)]
        pinned = self.pin(core.std.Invert(src))
        maps = [
            core.std.Trim(unread[0], first=2),
            core.std.SetFrameProp(core.std.Reverse(core.std.AssumeFPS(unread[1], fpsnum=5)), prop='X', intval=[1]),
            core.std.Splice([core.std.Trim(unread[2], length=3), core.std.Trim(unread[3], first=3)]),
            core.std.Trim(pinned, first=1),
        ]
        outputs = [core.std.Merge(core.std.Trim(src, length=mapped.num_frames), mapped, weight=0) for mapped in maps]
        for out in outputs:
            for n in range(out.num_frames):
                self.assertEqual(planes(out.get_frame(n)), planes(src.get_frame(n)))
        self.assertNeverComputed(unread, *outputs)
        self.assertGreater(pinned.timings, 0)

    @unittest.skipUnless(HAVE_GPU, 'no usable Vulkan device')
    def test_frame_maps_keep_gpu_frames_on_the_gpu(self):
        src = noise(vs.YUV420P8, 64, 66, length=5)
        mapped = core.std.SetFrameProp(core.std.Reverse(core.std.Trim(core.std.GPUUpload(src), first=1)), prop='X', intval=[3])
        self.assertTrue(mapped.gpu_resident)
        out = core.std.GPUDownload(mapped)
        for n in range(4):
            got = out.get_frame(n)
            self.assertEqual(planes(got), planes(src.get_frame(4 - n)))
            self.assertEqual((got.props['N'], got.props['X']), (4 - n, 3))

    def test_masked_merge(self):
        def check(src, f):
            other = noise(f.id, src.width, src.height, seed=2)
            mask = noise(f.id, src.width, src.height, seed=3)

            def build(keep):
                c = keep(core.std.MaskedMerge(keep(core.std.Invert(src)), keep(core.std.Median(other)), keep(core.std.Maximum(mask))))
                c = keep(core.std.MaskedMerge(c, src, keep(core.std.Invert(mask)), premultiplied=True, planes=[0]))
                if f.num_planes > 1:
                    # the first mask plane for every plane, resampled for subsampled chroma, and a
                    # one plane alpha the same way
                    c = keep(core.std.MaskedMerge(c, other, keep(core.std.Deflate(mask)), first_plane=True))
                    c = keep(core.std.PreMultiply(c, keep(core.std.ShufflePlanes(keep(core.std.Invert(mask)), 0, vs.GRAY))))
                    # a single image, resampled once for all but the first frame
                    c = keep(core.std.MaskedMerge(c, src, mask[0], first_plane=True))
                return core.std.Invert(c)
            self.assertSameAsWholeFrames(build)
        self.for_each_format(check)

    def test_separable_convolutions(self):
        def check(src, f):
            def build(keep):
                c = keep(core.std.Convolution(keep(core.std.Invert(src)), matrix=[1, 2, 3, 2, 1], mode='h'))
                c = keep(core.std.Convolution(c, matrix=[1, 4, 6, 4, 1, 2, 3], mode='v'))
                c = keep(core.std.Convolution(c, matrix=[1] * 13, mode='hv'))
                c = keep(core.std.Convolution(c, matrix=list(range(1, 26)), mode='v', planes=[0]))
                return core.std.Convolution(c, matrix=[1, -2, 4, -2, 1], mode='hv', bias=3, saturate=False)
            self.assertSameAsWholeFrames(build)
        self.for_each_format(check)

    def test_plane_maps(self):
        def check(src, f):
            other = noise(f.id, src.width, src.height, seed=2)

            def build(keep):
                y = keep(core.std.Convolution(keep(core.std.ShufflePlanes(keep(core.std.Invert(src)), 0, vs.GRAY)), matrix=CONV3))
                c = keep(core.std.CopyFrameProps(y, keep(core.std.Invert(other)), props=['Seed']))
                if f.num_planes == 1:
                    return core.std.Invert(c)
                c = keep(core.std.ShufflePlanes([c, keep(core.std.Median(other))], [0, 1, 2], f.color_family))
                c = keep(core.std.ShufflePlanes(c, [0, 2, 1], f.color_family))
                parts = [keep(core.std.Invert(keep(p))) for p in core.std.SplitPlanes(c)]
                return core.std.Invert(keep(core.std.CopyFrameProps(core.std.ShufflePlanes(parts, [0, 0, 0], f.color_family), src)))
            self.assertSameAsWholeFrames(build)
            if f.num_planes == 3:
                # the two planes ShufflePlanes swaps, handed on by the filter that reads it
                self.assertSameAsWholeFrames(lambda keep: core.std.Invert(keep(core.std.ShufflePlanes(src, [0, 2, 1], f.color_family)), planes=[0]))
        self.for_each_format(check)

    @checks_plans
    def test_plane_maps_and_new_tiled_filters_are_seen_through(self):
        # test_unread_input_is_never_computed for plane maps, and for MaskedMerge and the one
        # dimensional convolutions, which run tiled: what is behind them is never computed
        src = noise(vs.YUV444P8, 64, 66, length=3)
        unread = [core.std.Invert(src) for _ in range(6)]
        outputs = [
            core.std.ShufflePlanes(unread[0], [0, 2, 1], vs.YUV),
            core.std.ShufflePlanes([core.std.ShufflePlanes(unread[1], 0, vs.GRAY), src], [0, 1, 2], vs.YUV),
            core.std.MaskedMerge(unread[2], src, src),
            core.std.Convolution(unread[3], matrix=[1, 2, 1], mode='hv'),
            core.std.Convolution(unread[4], matrix=[1, 2, 3, 2, 1], mode='v'),
        ]
        merged = [core.std.Merge(src, out, weight=0) for out in outputs]
        for out in merged:
            for n in range(3):
                self.assertEqual(planes(out.get_frame(n)), planes(src.get_frame(n)))
        # CopyFrameProps only takes properties from prop_src, so no pixel of it is computed
        props_only = core.std.Invert(core.std.CopyFrameProps(src, core.std.SetFrameProp(unread[5], prop='Z', intval=[7])))
        for n in range(3):
            self.assertEqual(props_only.get_frame(n).props['Z'], 7)
        self.assertNeverComputed(unread, *merged, props_only)
        # a one plane mask or alpha resampled for subsampled chroma keeps MaskedMerge and PreMultiply
        # tiled as well
        src420 = noise(vs.YUV420P8, 64, 66, length=3)
        gray = core.std.ShufflePlanes(src420, 0, vs.GRAY)
        unread420 = [core.std.Invert(src420) for _ in range(2)]
        merged = [core.std.Merge(src420, out, weight=0) for out in (core.std.MaskedMerge(unread420[0], src420, gray), core.std.PreMultiply(unread420[1], gray))]
        for out in merged:
            for n in range(3):
                self.assertEqual(planes(out.get_frame(n)), planes(src420.get_frame(n)))
        self.assertNeverComputed(unread420, *merged)

    @checks_plans
    def test_nothing_behind_an_unread_input_is_computed(self):
        # One level further down than test_unread_input_is_never_computed: the filter read only for
        # its properties, or not at all, reads two inputs of its own. Nothing of them is read
        # either, so they are never computed.
        src = noise(vs.YUV420P8, 64, 66)
        inverted = [planes(core.std.Invert(src).get_frame(n)) for n in range(3)]
        unchanged = [planes(src.get_frame(n)) for n in range(3)]
        unread = [core.std.Invert(src) for _ in range(4)]
        outputs = [
            (core.std.Invert(core.std.CopyFrameProps(src, core.std.Merge(unread[0], unread[1]))), inverted),
            (core.std.Merge(src, core.std.Merge(unread[2], unread[3]), weight=0), unchanged),
        ]
        for out, expected in outputs:
            for n in range(3):
                self.assertEqual(planes(out.get_frame(n)), expected[n])
        self.assertNeverComputed(unread, *(out for out, _ in outputs))

    @checks_plans
    def test_long_properties_only_chains_leave_room_for_what_is_read(self):
        # A tree takes a bounded number of nodes, 64, and CopyFrameProps plans prop_src, which is
        # only read for its properties, ahead of clip. While both shared the bound, a prop_src chain
        # of 61 left no room for clip's unread input, which then became a frame computed in full.
        # Nodes only read for their properties have a bound of their own; the lengths bracket it.
        src = noise(vs.YUV420P8, 64, 66, length=1)
        expected = planes(core.std.Invert(src).get_frame(0))
        for length in range(40, 63):
            with self.subTest(length=length):
                prop_src = src
                for _ in range(length):
                    prop_src = core.std.Invert(prop_src)
                unread = core.std.Invert(src)
                out = core.std.Invert(core.std.CopyFrameProps(core.std.Merge(src, unread, weight=0), prop_src))
                self.assertEqual(planes(out.get_frame(0)), expected)
                self.assertNeverComputed([unread], out)

    @unittest.skipUnless(HAVE_GPU, 'no usable Vulkan device')
    def test_plane_maps_keep_gpu_frames_on_the_gpu(self):
        src = noise(vs.YUV444P8, 64, 66, length=2)
        swapped = core.std.ShufflePlanes(core.std.GPUUpload(src), [0, 2, 1], vs.YUV)
        self.assertTrue(swapped.gpu_resident)
        # properties can come from a clip on the other side
        mixed = core.std.CopyFrameProps(swapped, core.std.SetFrameProp(src, prop='Z', intval=[5]))
        self.assertTrue(mixed.gpu_resident)
        out = core.std.GPUDownload(mixed)
        for n in range(2):
            got = out.get_frame(n)
            want = planes(src.get_frame(n))
            self.assertEqual(planes(got), [want[0], want[2], want[1]])
            self.assertEqual(got.props['Z'], 5)

    def test_variable_clips_make_whole_frames(self):
        # A tiled filter on a clip whose format or size varies makes whole frames, reading its
        # input as one and never running together with other filters.
        clip = core.std.Splice([noise(vs.YUV420P8, 64, 66, length=1), noise(vs.GRAY8, 32, 48, length=1)], mismatch=True)
        inner = core.std.Invert(clip)
        out = core.std.Invert(inner)
        for n in range(2):
            self.assertEqual(planes(out.get_frame(n)), planes(clip.get_frame(n)))
        plan = out.tiled_plan()
        self.assertEqual([node.node_name for node, _, _ in plan.nodes], ['Invert'])
        self.assertEqual(plan.reason(inner), 'whole_frames')
        self.assertEqual(plan.planes, ())
        self.assertEqual(inner.tiled_plan().externals[0][2], 'whole_frames')

    def test_variable_clips_match_their_segments(self):
        # Every filter that once kept a frame based path for clips whose format or size varies:
        # a frame of such a clip comes out as that frame's segment does through the filter on its
        # own, where the filter runs on bands of rows.
        segments = [noise(vs.YUV420P8, 64, 66, length=1), noise(vs.YUV444PS, 40, 52, length=1, seed=2), noise(vs.GRAY16, 32, 36, length=1, seed=3)]
        same_format = [noise(vs.YUV420P16, 64, 66, length=1), noise(vs.YUV420P16, 40, 52, length=1, seed=2)]
        filters = {
            'Invert': (lambda c: core.std.Invert(c, planes=[0, 2]), segments),
            'InvertMask': (core.std.InvertMask, segments),
            'FlipVertical': (core.std.FlipVertical, segments),
            'Limiter': (lambda c: core.std.Limiter(c, min=4096, max=50000), same_format),
            'Binarize': (lambda c: core.std.Binarize(c, threshold=30000, planes=[0]), same_format),
            'BinarizeMask': (core.std.BinarizeMask, same_format),
            'Levels': (lambda c: core.std.Levels(c, gamma=1.7), same_format),
            'Median': (core.std.Median, same_format),
            'Sobel': (lambda c: core.std.Sobel(c, planes=[1]), same_format),
            'Convolution': (lambda c: core.std.Convolution(c, matrix=CONV3), same_format),
            'Convolution hv': (lambda c: core.std.Convolution(c, matrix=[1, 4, 6, 4, 1], mode='hv'), same_format),
            'Convolution v': (lambda c: core.std.Convolution(c, matrix=[1] * 13, mode='v'), same_format),
            'CropAbs': (lambda c: core.std.CropAbs(c, width=16, height=20, left=4, top=6), segments),
            'AddBorders': (lambda c: core.std.AddBorders(c, left=2, right=4, top=6, bottom=2), same_format),
        }
        for name, (f, parts) in filters.items():
            with self.subTest(filter=name):
                out = f(core.std.Splice(parts, mismatch=True))
                for n, part in enumerate(parts):
                    want = f(part).get_frame(0)
                    got = out.get_frame(n)
                    self.assertEqual((got.format.id, got.width, got.height), (want.format.id, want.width, want.height))
                    self.assertEqual(planes(got), planes(want), f'frame {n}')
        props = core.std.SetFrameProps(core.std.BlankClip(length=3), A=1)
        for names in (None, ['A']):
            out = core.std.CopyFrameProps(core.std.Splice(segments, mismatch=True), props, props=names)
            for n, part in enumerate(segments):
                got = out.get_frame(n)
                self.assertEqual((planes(got), got.props['A']), (planes(part.get_frame(0)), 1))

    def test_variable_clips_fail_frame_by_frame(self):
        # What only a frame can show fails that frame, with the message the filter always gave.
        bad_format = core.std.Splice([noise(vs.GRAY8, 64, 66, length=1), core.std.BlankClip(format=vs.GRAY32, width=64, height=66, length=1)], mismatch=True)
        too_small = core.std.Splice([noise(vs.GRAY8, 64, 66, length=1), core.std.BlankClip(format=vs.GRAY8, width=2, height=2, length=1)], mismatch=True)
        too_low = core.std.Splice([noise(vs.GRAY8, 64, 66, length=1), core.std.BlankClip(format=vs.GRAY8, width=64, height=8, length=1)], mismatch=True)
        cases = [
            (core.std.Invert(bad_format), 'Invert: Input frame must be constant format 8..16 bit integer or 16-32 bit float, passed Gray32.'),
            (core.std.Minimum(too_small), 'Minimum: Cannot process planes smaller than 4x4.'),
            (core.std.Convolution(too_low, matrix=[1] * 25, mode='v'), 'Convolution: Height must be bigger than convolution radius.'),
            (core.std.CropAbs(too_small, width=16, height=16), 'Crop: cropped area extends beyond frame dimensions'),
        ]
        for clip, message in cases:
            clip.get_frame(0)
            with self.assertRaises(vs.Error) as raised:
                clip.get_frame(1)
            self.assertEqual(str(raised.exception), message)

    @checks_plans
    def test_crop_borders_and_stacks_run_together(self):
        # Crop, AddBorders and the Stack filters read their inputs at other rows than they write,
        # from inputs of other sizes than theirs: they run together with the tiled filters around
        # them and make what whole frames make. Invert(src) is read both cropped and as it is, at
        # rows apart, so its rows stay around for both.
        def check(src, f):
            sw, sh = 1 << f.subsampling_w, 1 << f.subsampling_h

            def build(keep):
                x = keep(core.std.Invert(src))
                cropped = keep(core.std.CropRel(x, top=3 * sh, bottom=sh))
                bordered = keep(core.std.AddBorders(keep(core.std.Convolution(cropped, matrix=CONV3)), top=2 * sh, bottom=2 * sh))
                stacked = keep(core.std.StackVertical([bordered, keep(core.std.Median(x)), cropped]))
                wide = keep(core.std.StackHorizontal([stacked, keep(core.std.Deflate(stacked))]))
                return core.std.Maximum(keep(core.std.CropAbs(wide, width=src.width, height=src.height, left=2 * sw, top=5 * sh)))

            out = self.assertSameAsWholeFrames(build)
            plan = out.tiled_plan()
            self.assertEqual([reason for _, _, reason in plan.externals], ['not_tiled'])
            self.assertEqual(sorted({node.node_name for node, _, _ in plan.nodes} & {'Crop', 'AddBorders', 'StackVertical', 'StackHorizontal'}),
                             ['AddBorders', 'Crop', 'StackHorizontal', 'StackVertical'])

        self.for_each_format(check)
        # one node twice, a plane apart: all of its rows are kept for the second reading
        src = noise(vs.YUV420P8, 64, 66)

        def twice(keep):
            x = keep(core.std.Invert(src))
            return core.std.Median(keep(core.std.StackVertical([x, x])))

        x = core.std.Invert(src)
        self.assertIn(x, core.std.StackVertical([x, x]).tiled_plan())
        self.assertSameAsWholeFrames(twice)

    def test_nested_plane_maps_are_planned_once(self):
        # Every map reads both maps of the level above it, which makes a billion ways from the last
        # one to the source. A filter reading whole planes has every node behind them kept out of
        # its tree, and that takes going through each map once, not once per way.
        src = noise(vs.YUV444P8, 16, 16, length=1)

        def build(keep):
            a, b = keep(core.std.Invert(src)), keep(core.std.Maximum(src))
            for _ in range(30):
                a, b = keep(core.std.ShufflePlanes([a, b, b], [0, 1, 2], vs.YUV)), keep(core.std.ShufflePlanes([b, a, a], [0, 1, 2], vs.YUV))
            return core.std.FlipVertical(keep(core.std.ShufflePlanes([a, b, b], [0, 1, 2], vs.YUV)))

        start = time.perf_counter()
        self.assertSameAsWholeFrames(build, frames=1)
        self.assertLess(time.perf_counter() - start, 1)

    @checks_plans
    def test_parts_of_clips_run_together_with_whole_ones(self):
        # A filter whose reader furthest ahead only wants a part of it stands still once that
        # reader has its rows, or until it starts, while the clip it reads is moved on by the other
        # filters reading that. The rows it still needs of it must be kept until then. Frames this
        # wide are made two rows at a time, with little more than that kept of every clip.
        src = noise(vs.GRAYS, 1920, 200, length=1)

        def filtered(keep, clip, count):
            for _ in range(count):
                clip = keep(core.std.Convolution(clip, matrix=CONV3))
            return clip

        def halves(keep, upper, lower):
            x = keep(core.std.Invert(src))
            return core.std.StackVertical([keep(core.std.CropRel(filtered(keep, x, upper), bottom=100)), keep(core.std.CropRel(filtered(keep, x, lower), top=100))])

        def lower_part(keep, whole, before, after):
            x = keep(core.std.Invert(src))
            part = filtered(keep, keep(core.std.CropRel(filtered(keep, x, before), top=100)), after)
            return core.std.Merge(filtered(keep, x, whole), keep(core.std.AddBorders(part, top=100)))

        def upper_part(keep, whole, before, after):
            x = keep(core.std.Invert(src))
            y = filtered(keep, x, before)
            part = filtered(keep, keep(core.std.CropRel(y, bottom=100)), after)
            return core.std.Expr([filtered(keep, x, whole), y, keep(core.std.AddBorders(part, bottom=100))], 'x y + z +')

        def cropped_off(keep, shift):
            # Median reads the shifted clip but is cropped off entirely, so it never asks for any
            # of it and doesn't move it on either.
            x = keep(core.std.Invert(src))
            shifted = keep(core.std.CropRel(keep(core.std.AddBorders(x, top=shift)), bottom=shift))
            stacked = keep(core.std.StackVertical([keep(core.std.Median(shifted)), keep(core.std.Maximum(src))]))
            return core.std.Merge(keep(core.std.Merge(shifted, x)), keep(core.std.CropRel(stacked, top=200)))

        cases = [(halves, (upper, lower)) for upper in range(1, 8) for lower in range(1, 8)]
        cases += [(cropped_off, (shift,)) for shift in range(20, 200, 20)]
        cases += [(part, (whole, before, after)) for part in (lower_part, upper_part) for whole in range(1, 6) for before in range(1, 4) for after in range(3)]
        for build, counts in cases:
            with self.subTest(build=build.__name__, filters=counts):
                self.assertSameAsWholeFrames(lambda keep: build(keep, *counts), frames=1)
        # all of it is one tree, reading nothing but the source as a frame
        for build, counts in ((halves, (3, 6)), (lower_part, (3, 2, 1)), (upper_part, (2, 1, 1)), (cropped_off, (120,))):
            plan = build(lambda clip: clip, *counts).tiled_plan()
            self.assertEqual([reason for _, _, reason in plan.externals], ['not_tiled'])

    def test_fields_run_together(self):
        # SeparateFields reads two rows of its frame for every row it writes and DoubleWeave half a
        # row, each through a frame map picking the frame: alone, around tiled filters and in the
        # reinterlacing idiom they make what whole frames make. Heights are mod 4 here, which 4:2:0
        # needs to weave.
        for fmt in FORMATS:
            for width, height in ((96, 260), (40, 132)):
                with self.subTest(format=core.get_video_format(fmt).name, size=(width, height)):
                    src = core.std.SetFieldBased(noise(fmt, width, height, length=6), 2)

                    def fields(keep):
                        x = keep(core.std.SeparateFields(keep(core.std.Invert(src))))
                        return core.std.Median(keep(core.std.DoubleWeave(keep(core.std.Convolution(x, matrix=CONV3)))))

                    def reinterlaced(keep):
                        bob = keep(core.std.Invert(src))
                        woven = keep(core.std.DoubleWeave(keep(core.std.SelectEvery(keep(core.std.SeparateFields(bob)), 4, [0, 3]))))
                        return core.std.Invert(keep(core.std.SelectEvery(woven, 2, 0)))

                    def filtered(keep, offset):
                        # both fields of a frame in one tree, see test_filtered_fields_run_together
                        x = keep(core.std.SeparateFields(keep(core.std.Invert(src))))
                        x = keep(core.std.Median(keep(core.std.Convolution(x, matrix=CONV3))))
                        return core.std.Maximum(keep(core.std.SelectEvery(keep(core.std.DoubleWeave(x, tff=True)), 2, offset)))

                    self.assertSameAsWholeFrames(fields, frames=5)
                    self.assertSameAsWholeFrames(reinterlaced, frames=3)
                    for offset in (0, 1):
                        self.assertSameAsWholeFrames(lambda keep: filtered(keep, offset), frames=None)

    @checks_plans
    def test_reinterlacing_runs_as_one_tree(self):
        # The woven frames picked read each field once, so all that makes the fields runs together
        # with them (test_filtered_fields_run_together). SeparateFields shows each frame of bob
        # twice, which is cheap to compute again (test_cheap_nodes_are_recomputed). An output frame
        # is one tree from the frames of the clip being reinterlaced, nothing in between a frame.
        src = core.std.SetFieldBased(noise(vs.YUV420P8, 64, 68, length=6), 2)
        bob = core.std.Invert(src)
        out = core.std.Invert(core.std.SelectEvery(core.std.DoubleWeave(core.std.SelectEvery(core.std.SeparateFields(bob), 4, [0, 3])), 2, 0))
        plan = out.tiled_plan(1)
        self.assertEqual([reason for _, _, reason in plan.externals], ['not_tiled', 'not_tiled'])
        self.assertEqual(sorted((node.node_name, frame) for node, frame, _ in plan.nodes if node.node_name in ('Invert', 'SeparateFields', 'DoubleWeave')),
                         [('DoubleWeave', 2), ('DoubleWeave', 2), ('Invert', 1), ('Invert', 2), ('Invert', 3), ('SeparateFields', 4), ('SeparateFields', 4), ('SeparateFields', 7), ('SeparateFields', 7)])

    @checks_plans
    def test_filtered_fields_run_together(self):
        # DoubleWeave reads each field for two of its frames, so a filter on the fields that isn't
        # cheap to compute again is a frame of its own. But when no two woven frames next to each
        # other are picked, each field is read once, and what is filtered joins the tree of the
        # woven frame.
        std = core.std
        src = std.SetFieldBased(noise(vs.YUV420P8, 64, 68, length=10), 2)
        apart = [(2, [0]), (2, [1]), (3, [0]), (4, [0, 2]), (4, [3, 1]), (5, [0, 2]), (5, [1, 3])]
        neighbours = [(2, [0, 1]), (3, [0, 2]), (4, [0, 1]), (4, [0, 3]), (4, [2, 2]), (5, [0, 2, 4]), (5, [3, 1, 0])]

        def made(plan, name):
            """The frames of the filter called name that the tree makes."""
            return sorted(frame for node, frame, _ in plan.nodes if node.node_name == name)

        for picks, together in ((apart, True), (neighbours, False)):
            for cycle, offsets in picks:
                with self.subTest(cycle=cycle, offsets=offsets):
                    fields = std.Median(std.Convolution(std.SeparateFields(src), matrix=CONV3))
                    woven = std.DoubleWeave(fields)
                    picked = std.SelectEvery(woven, cycle, offsets)
                    last = woven.num_frames - 1
                    computed = []
                    for n in range(woven.num_frames):
                        if n % cycle not in offsets:
                            continue
                        plan = woven.tiled_plan(n)
                        if together:
                            both = sorted({n, min(n + 1, last)})
                            self.assertEqual([made(plan, 'Median'), made(plan, 'Convolution')], [both, both])
                            self.assertEqual({reason for _, _, reason in plan.externals}, {'not_tiled'})
                            computed += both
                        else:
                            self.assertEqual(plan.reason(fields), 'request_pattern')
                    self.assertEqual(len(computed), len(set(computed)))
                    # the same with the woven frames in the tree of what reads them
                    self.assertEqual(fields in std.Maximum(picked).tiled_plan(), together)

        # and with a slice, wherever it starts and ends and in either direction
        for start, stop, step, together in ((None, None, 2, True), (1, None, 2, True), (4, 9, 2, True), (None, None, -2, True), (8, 2, -3, True), (1, None, None, False), (None, None, -1, False)):
            with self.subTest(slice=(start, stop, step)):
                fields = std.Median(std.SeparateFields(src))
                picked = std.DoubleWeave(fields)[start:stop:step]
                self.assertEqual(fields in std.Maximum(picked).tiled_plan(), together)

        # a cheap filter or a map in between leaves what it reads in the tree as well
        x = std.Median(std.SeparateFields(src))
        out = std.Maximum(std.SelectEvery(std.DoubleWeave(std.Invert(std.SelectEvery(x, 4, [0, 3]))), 2, 0))
        self.assertEqual(made(out.tiled_plan(1), 'Median'), [4, 7])

    @checks_plans
    def test_costly_filter_other_trees_request_is_computed_once(self):
        # Three filters read a cheap one, one of them at the next frame. A tree holding the other
        # two computes the cheap filter again and requests the costly one below it as a frame. At
        # the next frame the cheap one is a frame of its own, whose tree must request the costly
        # one too instead of computing it a second time. It would by the rules for fields that are
        # woven back and for a filter with several readers in the tree.
        std = core.std
        src = std.SetFieldBased(std.BlankClip(format=vs.YUV420P8, width=64, height=64, length=200), 2)

        def fields():
            costly = std.Median(std.SeparateFields(src))
            woven = std.DoubleWeave(costly)
            return costly, woven, std.SelectEvery(woven, 2, 0), 2

        def stack():
            costly = std.Median(src)
            stacked = std.StackHorizontal([costly, std.FlipHorizontal(costly)])
            return costly, stacked, stacked, 1

        for build in (fields, stack):
            with self.subTest(graph=build.__name__):
                costly, cheap, read, rate = build()
                self.assertIn(costly, cheap.tiled_plan(6 * rate))
                out = std.Expr([read, std.Convolution(read, matrix=CONV3), read[1:]], 'x y - x z - * x +')
                for n in range(4):
                    out.get_frame(n)
                plan = out.tiled_plan(5)
                self.assertIn(cheap, plan)
                self.assertEqual([plan.reason(costly), plan.reason(read, 6)], ['other_readers'] * 2)
                self.assertEqual(cheap.tiled_plan(6 * rate).reason(costly), 'other_readers')
                # Once those trees are gone for a while it joins again, as in
                # test_cache_kept_for_trees_lapses. The plan holds on to the filters as well.
                del out, plan
                out = std.Maximum(read)
                self.assertEqual(out.tiled_plan().reason(costly), 'other_readers')
                for n in range(100):
                    out.get_frame(n)
                self.assertIn(costly, out.tiled_plan())

    @checks_plans
    def test_properties_of_a_filter_other_trees_request(self):
        # A tree taking only frame properties from a filter computes nothing of it, so it stays in
        # the tree also while others request its frames.
        std = core.std
        base = std.BlankClip(format=vs.YUV420P8, width=64, height=64, length=20)
        costly = std.Median(base)
        cheap = std.StackHorizontal([costly, std.FlipHorizontal(costly)])
        reader = std.Maximum(cheap)
        copied = std.Invert(std.CopyFrameProps(std.StackHorizontal([base, base]), cheap))
        for n in range(4):
            reader.get_frame(n)
        self.assertEqual(reader.tiled_plan().reason(costly), 'other_readers')
        plan = copied.tiled_plan(10)
        self.assertEqual([(node.node_name, props_only) for node, _, props_only in plan.nodes if node.node_name == 'Median'], [('Median', True)])
        self.assertIsNone(plan.reason(costly))

    @checks_plans
    def test_slices_are_made_of_as_few_maps_as_possible(self):
        # SelectEvery leaves out what is before the first frame of a slice by itself, up to a cycle
        # of it, and reads the clip directly where a Trim is needed as well.
        clip = core.std.BlankClip(format=vs.GRAY8, width=64, height=64, length=10)
        for start, stop, step, maps in ((None, None, None, []), (2, 5, None, ['Trim']), (None, None, -1, ['Reverse']), (None, None, 2, ['SelectEvery']), (1, None, 2, ['SelectEvery']),
                                        (2, 9, 3, ['SelectEvery']), (3, None, 2, ['SelectEvery', 'Trim']), (1, 5, 2, ['SelectEvery', 'Trim']),
                                        (None, None, -2, ['SelectEvery', 'Reverse']), (7, 1, -3, ['SelectEvery', 'Trim', 'Reverse'])):
            with self.subTest(slice=(start, stop, step)):
                plan = core.std.Invert(clip[start:stop:step]).tiled_plan()
                self.assertEqual([node.node_name for node, _, _ in plan.nodes], [*maps, 'Invert'])

    @checks_plans
    def test_fields_something_else_reads_are_frames(self):
        # What keeps test_filtered_fields_run_together's fields out of the tree again: any other
        # reader of the fields or of the woven frames, a filter or a request from outside, and a
        # cache forced on. They join when the other reader is gone.
        std = core.std
        src = std.SetFieldBased(noise(vs.YUV420P8, 64, 68, length=10), 2)

        def graph():
            fields = std.Median(std.SeparateFields(src))
            woven = std.DoubleWeave(fields)
            return fields, woven, std.SelectEvery(woven, 2, 0)

        fields, woven, picked = graph()
        for reader, reads in ((lambda: std.Trim(fields, first=1), 'fields'), (lambda: std.SelectEvery(woven, 2, 1), 'woven'), (lambda: std.SelectEvery(woven, 2, 0), 'woven')):
            with self.subTest(second_reader_of=reads):
                self.assertIsNone(woven.tiled_plan(2).reason(fields))
                other = reader()
                self.assertEqual(woven.tiled_plan(2).reason(fields), 'request_pattern')
                del other
                self.assertIsNone(woven.tiled_plan(2).reason(fields))
        woven.get_frame(1)
        self.assertEqual(woven.tiled_plan(2).reason(fields), 'request_pattern')

        fields, woven, picked = graph()
        fields.get_frame(1)
        self.assertEqual(woven.tiled_plan(2).reason(fields), 'other_readers')

        fields, woven, picked = graph()
        std.SetVideoCache(fields, mode=1)
        self.assertEqual(woven.tiled_plan(2).reason(fields), 'cache_override')

        # a Trim between the two hides which frames are picked
        fields, woven, picked = graph()
        del picked
        picked = std.SelectEvery(std.Trim(woven, first=1), 2, 0)
        self.assertEqual(woven.tiled_plan(1).reason(fields), 'request_pattern')

        # woven frames computed again by two trees: the fields' cache computes them once for both
        fields, woven, picked = graph()
        out = std.Merge(std.Minimum(picked[:-1]), std.Maximum(picked[1:]))
        plan = out.tiled_plan(1)
        self.assertIn(woven, plan)
        self.assertEqual({(node.node_name, frame, reason) for node, frame, reason in plan.externals}, {('Median', n, 'other_readers') for n in (2, 3, 4, 5)})

    @checks_plans
    def test_node_read_at_two_rates_is_a_frame(self):
        # Read row for row and through SeparateFields' two rows for one in the same tree, a node's
        # two readers drift apart over the plane: it is requested as a frame.
        src = core.std.SetFieldBased(noise(vs.YUV420P8, 64, 68, length=2), 2)

        def build(keep):
            x = keep(core.std.Invert(src))
            return core.std.StackVertical([keep(core.std.SeparateFields(x)), keep(core.std.CropRel(x, bottom=34))])

        x = core.std.Invert(src)
        plan = core.std.StackVertical([core.std.SeparateFields(x), core.std.CropRel(x, bottom=34)]).tiled_plan()
        self.assertEqual(plan.reason(x), 'rate')
        self.assertSameAsWholeFrames(build, frames=1)

    def test_flips(self):
        # FlipHorizontal reads the row it writes, FlipVertical and Turn180 every row of the plane,
        # which they take as a frame while what reads them still runs together with them. Both
        # sides of assertSameAsWholeFrames run the same flips, so each is checked against rows and
        # samples reversed here as well, between inverts running together with it.
        def check(src, f):
            def build(keep):
                c = keep(core.std.FlipHorizontal(keep(core.std.Invert(src))))
                c = keep(core.std.FlipVertical(keep(core.std.Median(c))))
                c = keep(core.std.Turn180(keep(core.std.Convolution(c, matrix=CONV3))))
                return core.std.Maximum(c)
            self.assertSameAsWholeFrames(build)
            inverted = core.std.Invert(core.std.Invert(src))
            for name, horizontal, vertical in FLIPS:
                out = core.std.Invert(getattr(core.std, name)(core.std.Invert(src)))
                for n in range(2):
                    self.assertEqual(planes(out.get_frame(n)), flipped(inverted.get_frame(n), horizontal, vertical), f'{name} frame {n}')
        self.for_each_format(check)

    def test_whole_plane_reader_of_a_shared_node(self):
        # A node read both by a filter reading every row of it, FlipVertical or Turn180, and by one
        # reading a few. It is a frame for both readers, whichever reaches it first (see
        # test_whole_plane_reader_makes_a_shared_node_a_frame_in_either_order).
        def check(src, f):
            def flip_first(keep):
                x = keep(core.std.Invert(src))
                return core.std.Merge(keep(core.std.FlipVertical(x)), keep(core.std.Median(x)))

            def flip_last(keep):
                x = keep(core.std.Invert(src))
                return core.std.Merge(keep(core.std.Median(x)), keep(core.std.Turn180(x)))

            for build in (flip_first, flip_last):
                with self.subTest(graph=build.__name__):
                    self.assertSameAsWholeFrames(build)
        self.for_each_format(check)

    @checks_plans
    def test_whole_plane_reader_makes_a_shared_node_a_frame_in_either_order(self):
        # In the tree a node FlipVertical reads would need a ring as large as the plane, so it is a
        # frame for every reader, also when the planner reaches the other reader first. That shows
        # from the outside in x's own time, and in the chroma nothing reads being computed with it:
        # x passes it through from `chroma`, which only computes it when x is made as a whole
        # frame, as only x's luma reaches the root.
        src = noise(vs.YUV420P8, 64, 66)

        def check(flip_first):
            chroma = core.std.Invert(noise(vs.YUV420P8, 64, 66, seed=2), planes=[1, 2])
            x = core.std.Merge(core.std.Invert(src), chroma, weight=[0.5, 1])
            readers = [core.std.FlipVertical(x), core.std.Median(x)]
            if not flip_first:
                readers.reverse()
            out = core.std.Invert(core.std.ShufflePlanes(core.std.Merge(*readers), 0, vs.GRAY))
            out.get_frame(0)
            self.assertGreater(x.timings, 0)
            self.assertEqual([node.node_name for node, _ in x.unit_members], ['Invert', 'Invert'])

        for flip_first in (True, False):
            with self.subTest(flip_first=flip_first):
                check(flip_first)

    @checks_plans
    def test_flips_run_together_with_their_consumer(self):
        # test_unread_input_is_never_computed for the flips: unread, running together with Merge,
        # nothing behind them is computed, the frame FlipVertical and Turn180 read included.
        src = noise(vs.YUV420P8, 64, 66)
        unread = [core.std.Invert(src) for _ in FLIPS]
        merged = [core.std.Merge(src, getattr(core.std, name)(clip), weight=0) for (name, _, _), clip in zip(FLIPS, unread)]
        for out in merged:
            for n in range(3):
                self.assertEqual(planes(out.get_frame(n)), planes(src.get_frame(n)))
        self.assertNeverComputed(unread, *merged)

    def test_flips_of_a_variable_format(self):
        # a frame at a time, every sample size
        clip = core.std.Splice([noise(vs.YUV420P8, 64, 66, length=1), noise(vs.GRAY16, 32, 48, length=1), noise(vs.YUV444PS, 40, 30, length=1)], mismatch=True)
        for name, horizontal, vertical in FLIPS:
            out = getattr(core.std, name)(clip)
            for n in range(clip.num_frames):
                self.assertEqual(planes(out.get_frame(n)), flipped(clip.get_frame(n), horizontal, vertical), f'{name} frame {n}')

    @unittest.skipUnless(HAVE_GPU, 'no usable Vulkan device')
    def test_flips_on_the_gpu(self):
        src = noise(vs.YUV420P8, 64, 66, length=2)
        for name, horizontal, vertical in FLIPS:
            flip = getattr(core.std, name)(core.std.GPUUpload(src))
            self.assertTrue(flip.gpu_resident)
            out = core.std.GPUDownload(flip)
            for n in range(2):
                self.assertEqual(planes(out.get_frame(n)), flipped(src.get_frame(n), horizontal, vertical), f'{name} frame {n}')

    def test_full_diffs(self):
        # MakeFullDiff's output is one bit wider than integer clips and MergeFullDiff reads such a
        # clip next to a narrow one, so a tree holds rings of both widths, 16 bit clips making a
        # 17 bit one in 32 bit samples. The unsharp mask from their documentation reads its clip
        # three times, as a shared node. For integer clips a round trip gives the clip back
        # exactly, which checks the kernels against something other than themselves.
        def check(src, f):
            other = noise(f.id, src.width, src.height, seed=2)

            def unsharp(keep):
                x = keep(core.std.Invert(src))
                return core.std.MergeFullDiff(x, keep(core.std.MakeFullDiff(x, keep(core.std.Convolution(x, matrix=CONV3)))))

            def round_trip(keep):
                a = keep(core.std.Invert(src))
                b = keep(core.std.Median(other))
                return core.std.Invert(core.std.MergeFullDiff(b, keep(core.std.MakeFullDiff(a, b))))

            for build in (unsharp, round_trip):
                with self.subTest(graph=build.__name__):
                    self.assertSameAsWholeFrames(build)
            if f.sample_type == vs.INTEGER:
                back = round_trip(lambda clip: clip)
                for n in range(2):
                    self.assertEqual(planes(back.get_frame(n)), planes(src.get_frame(n)), f'round trip frame {n}')
        self.for_each_format(check)

    def test_full_diffs_with_a_shorter_clipb(self):
        # past its end clipb repeats its last frame, as it did when they made whole frames
        src = noise(vs.YUV420P10, 64, 66, length=4)
        short = core.std.Median(src[:2])
        diff = core.std.MakeFullDiff(core.std.Invert(src), short)
        merged = core.std.MergeFullDiff(core.std.Maximum(src), diff[:2])
        for n in range(4):
            last = min(n, 1)
            self.assertEqual(planes(diff.get_frame(n)), planes(core.std.MakeFullDiff(core.std.Invert(src[n]), short[last]).get_frame(0)), f'MakeFullDiff frame {n}')
            self.assertEqual(planes(merged.get_frame(n)), planes(core.std.MergeFullDiff(core.std.Maximum(src[n]), diff[last]).get_frame(0)), f'MergeFullDiff frame {n}')

    @checks_plans
    def test_full_diffs_run_together_with_their_consumer(self):
        # test_unread_input_is_never_computed for the full diffs: unread, running together with
        # Merge, nothing behind them is computed
        src = noise(vs.YUV420P8, 64, 66)
        unread = [core.std.Invert(src) for _ in range(3)]
        merged = core.std.Merge(src, core.std.MergeFullDiff(unread[0], core.std.MakeFullDiff(unread[1], unread[2])), weight=0)
        for n in range(3):
            self.assertEqual(planes(merged.get_frame(n)), planes(src.get_frame(n)))
        self.assertNeverComputed(unread, merged)

    def test_shared_nodes(self):
        # Nodes several filters of one tree read, which run together with all of them and are
        # computed once: a diamond, one inside another, readers at different depths (the shared
        # node's ring has to hold what the reader furthest behind needs while the one furthest
        # ahead has it produced), sharing through a frame map, a filter reading a clip twice, and a
        # node one reader reads rows of and another only properties.
        def check(src, f):
            def diamond(keep):
                d = keep(core.std.MakeDiff(src, keep(core.std.Invert(src))))
                return core.std.Expr([d, keep(core.std.Minimum(keep(core.std.Minimum(d)))), keep(core.std.Maximum(d))], 'x y + z - abs')

            def nested(keep):
                x = keep(core.std.Invert(src))
                y = keep(core.std.Merge(keep(core.std.Median(x)), x, 0.3))
                return core.std.Merge(keep(core.std.Convolution(y, matrix=CONV3)), y, 0.6)

            def depths(keep):
                x = keep(core.std.Invert(src))
                deep = x
                for _ in range(4):
                    deep = keep(core.std.Convolution(deep, matrix=CONV3))
                return core.std.Expr([x, deep, keep(core.std.Maximum(x))], 'x y + z - abs')

            def through_map(keep):
                x = keep(core.std.Invert(src))
                return core.std.Merge(keep(core.std.SetFrameProp(x, prop='S', intval=[1])), keep(core.std.Median(x)), 0.5)

            def twice(keep):
                x = keep(core.std.Median(src))
                return core.std.Merge(x, x, 0.5)

            def rows_and_properties(keep):
                x = keep(core.std.SetFrameProp(keep(core.std.Invert(src)), prop='X', intval=[7]))
                return core.std.Merge(keep(core.std.CopyFrameProps(keep(core.std.Median(src)), x)), keep(core.std.Minimum(x)))

            for build in (diamond, nested, depths, through_map, twice, rows_and_properties):
                with self.subTest(graph=build.__name__):
                    self.assertSameAsWholeFrames(build)
        self.for_each_format(check)

    def test_shared_node_rings_hold_what_every_reader_needs(self):
        # Wide planes make the bands short and long chains of vertical 3-tap convolutions put the
        # readers of a shared node far apart, so that rings a few rows short of what they need wrap
        # into rows still read instead of hiding in the rounding to a power of two. One reader near
        # the root and one far ahead: the ring holds what the first needs while the other has the
        # node produced. Both far ahead: in the first band each starts from row 0, while the one
        # pulled first has the node produced well past it.
        src = noise(vs.GRAY8, 4096, 96, length=2)

        def chain(clip, keep, matrix):
            for _ in range(12):
                clip = keep(core.std.Convolution(clip, matrix=matrix, mode='v'))
            return clip

        def near_and_far(keep):
            x = keep(core.std.Invert(src))
            return core.std.Expr([chain(x, keep, [1, 2, 1]), keep(core.std.Median(x)), x], 'x y + z - abs')

        def both_far(keep):
            x = keep(core.std.Invert(src))
            return core.std.Merge(chain(x, keep, [1, 2, 1]), chain(x, keep, [1, 1, 1]))

        for build in (near_and_far, both_far):
            with self.subTest(graph=build.__name__):
                self.assertSameAsWholeFrames(build, frames=2)

    @checks_plans
    def test_shared_node_nothing_reads_is_never_computed(self):
        # test_unread_input_is_never_computed for a node two filters of the tree read: shared, it is
        # planned for its properties alone and never computed, where a whole frame for its cache, as
        # it was before nodes could be shared, is computed in full.
        src = noise(vs.YUV420P8, 64, 66)
        shared = core.std.Invert(src)
        out = core.std.Merge(src, core.std.Merge(core.std.Minimum(shared), core.std.Maximum(shared)), weight=0)
        for n in range(3):
            self.assertEqual(planes(out.get_frame(n)), planes(src.get_frame(n)))
        self.assertNeverComputed([shared], out)

    @checks_plans
    def test_nodes_read_outside_or_at_other_frames_are_not_shared(self):
        # The same, except that a consumer outside the tree reads the node as well, or the tree reads
        # it at two frames: one that isn't cheap to compute again then produces whole frames, which
        # its cache keeps for every consumer (test_cheap_nodes_are_recomputed for the others).
        src = noise(vs.YUV420P8, 64, 66, length=4)
        outside = core.std.Expr(src, 'x 1 +')
        reader = core.std.Trim(outside, length=1)
        frames = core.std.Expr(src, 'x 1 +')
        cases = [
            (outside, core.std.Merge(core.std.Minimum(outside), core.std.Maximum(outside))),
            (frames, core.std.Merge(core.std.Minimum(frames[:3]), core.std.Maximum(frames[1:]))),
        ]
        for node, unread in cases:
            out = core.std.Merge(src[:unread.num_frames], unread, weight=0)
            for n in range(out.num_frames):
                self.assertEqual(planes(out.get_frame(n)), planes(src.get_frame(n)))
            self.assertGreater(node.timings, 0)
        del reader

    @checks_plans
    def test_cheap_nodes_are_recomputed(self):
        # A node cheap to compute (test_which_filters_are_recomputed), which a consumer outside the
        # tree reads as well, or the tree at two frames, runs together with the tree anyway: the
        # tree computes its rows again instead of reading its cached frame. What it reads that
        # isn't cheap is requested as a frame, which its cache keeps for both.
        src = noise(vs.YUV420P8, 64, 66, length=4)

        def outside(keep):
            costly = keep(core.std.Expr(src, 'x 3 *'))
            cheap = keep(core.std.Invert(costly))
            self.readers.append(core.std.Trim(cheap, length=1))
            return core.std.Merge(keep(core.std.Minimum(cheap)), keep(core.std.Maximum(cheap)))

        def frames(keep):
            cheap = keep(core.std.FlipHorizontal(src))
            return core.std.Merge(keep(core.std.Minimum(cheap[:3])), keep(core.std.Maximum(cheap[1:])))

        self.readers = []
        costly = core.std.Expr(src, 'x 3 *')
        cheap = core.std.Invert(costly)
        self.readers.append(core.std.Trim(cheap, length=1))
        plan = core.std.Merge(core.std.Minimum(cheap), core.std.Maximum(cheap)).tiled_plan()
        self.assertIn(cheap, plan)
        self.assertEqual(plan.reason(costly), 'other_readers')
        cheap = core.std.FlipHorizontal(src)
        plan = core.std.Merge(core.std.Minimum(cheap[:3]), core.std.Maximum(cheap[1:])).tiled_plan(1)
        self.assertEqual(sorted(frame for node, frame, _ in plan.nodes if node.node_name == 'FlipHorizontal'), [1, 2])
        for build in (outside, frames):
            self.assertSameAsWholeFrames(build)
        self.readers.clear()

    @checks_plans
    def test_which_filters_are_recomputed(self):
        # Only the filters that copy rows, Invert and Limiter are faster computed again than read
        # from their cache whatever the format, size and number of threads. A crop keeping less
        # than half of the frame isn't recomputed either, as its cache holds much less than that of
        # its input.
        std = core.std
        src = std.SetFieldBased(std.BlankClip(format=vs.YUV420P8, width=64, height=64, length=8), 2)
        identity = list(range(256))
        recomputed = [std.SeparateFields(src), std.DoubleWeave(std.SeparateFields(src)), std.StackVertical([src, src]), std.StackHorizontal([src, src]),
                      std.AddBorders(src, left=2), std.CropRel(src, bottom=32), std.FlipHorizontal(src), std.FlipVertical(src), std.Turn180(src),
                      std.Invert(src), std.InvertMask(src), std.Limiter(src)]
        cached = [std.CropRel(src, bottom=34), std.Binarize(src), std.BinarizeMask(src), std.Levels(src), std.Lut(src, lut=identity), std.Lut2(src, src, lut=identity * 256),
                  std.Merge(src, src), std.MakeDiff(src, src), std.MergeDiff(src, src), std.MakeFullDiff(src, src), std.MergeFullDiff(src, std.MakeFullDiff(src, src)),
                  std.MaskedMerge(src, src, src), std.Expr(src, 'x 1 +'), std.Minimum(src), std.Maximum(src), std.Median(src), std.Deflate(src), std.Inflate(src),
                  std.Prewitt(src), std.Sobel(src), std.Convolution(src, matrix=CONV3), std.Convolution(src, matrix=[1, 2, 1], mode='hv')]
        for clips, check in ((recomputed, self.assertIn), (cached, self.assertNotIn)):
            for clip in clips:
                with self.subTest(filter=clip.node_name, size=(clip.width, clip.height)):
                    check(clip, std.Merge(clip[:-1], clip[1:]).tiled_plan(1))

    def test_plane_in_several_output_planes(self):
        # Plane maps can make one plane of a node part of several planes of the output: given
        # twice, or given once and read again by a filter that gives another plane.
        shuffles = [
            lambda x: core.std.ShufflePlanes(x, [0, 0, 0], vs.YUV),
            lambda x: core.std.ShufflePlanes([x, core.std.Invert(x), core.std.Maximum(x)], [0, 0, 0], vs.YUV),
            lambda x: core.std.MakeDiff(x, core.std.ShufflePlanes(x, [1, 0, 2], vs.YUV)),
        ]
        for i, shuffle in enumerate(shuffles):
            def build(keep, shuffle=shuffle):
                x = keep(core.std.Convolution(noise(vs.YUV444P8, 64, 66), matrix=CONV3))
                return core.std.Invert(keep(shuffle(x)))
            with self.subTest(shuffle=i):
                self.assertSameAsWholeFrames(build, frames=2)

    @checks_plans
    def test_plane_in_several_output_planes_is_computed_once(self):
        # The planes of the output are produced one after the other, so a node running together
        # with them would compute such a plane once for each. It is requested as a frame instead,
        # which shows in its own time and in a whole frame being made: the chroma nothing reads,
        # which the node passes through from `chroma`, is computed with it, where a node run
        # together never asks for it.
        core.num_threads = 1
        shuffles = [
            lambda x: core.std.ShufflePlanes(x, [0, 0, 0], vs.YUV),
            lambda x: core.std.ShufflePlanes([x, core.std.Invert(x), core.std.Maximum(x)], [0, 0, 0], vs.YUV),
        ]
        for i, shuffle in enumerate(shuffles):
            with self.subTest(shuffle=i):
                src = noise(vs.YUV444P8, 64, 66)
                chroma = core.std.Invert(src)
                node = core.std.Invert(core.std.Merge(src, chroma, weight=[0, 1]), planes=[0])
                out = core.std.Invert(shuffle(node))
                for n in range(2):
                    out.get_frame(n)
                self.assertGreater(node.timings, 0)
                self.assertEqual([member.node_name for member, _ in node.unit_members], ['Invert'])
                # the same node with its plane in one output plane runs together with it, alone
                src = noise(vs.YUV444P8, 64, 66)
                chroma = core.std.Invert(src)
                node = core.std.Invert(core.std.Merge(src, chroma, weight=[0, 1]), planes=[0])
                out = core.std.Invert(core.std.ShufflePlanes(node, 0, vs.GRAY))
                for n in range(2):
                    out.get_frame(n)
                self.assertEqual([node.timings, chroma.timings], [0, 0])
                self.assertEqual(len(out.unit_members), 1)

    @checks_plans
    def test_shared_node_without_a_cache_runs_together(self):
        # SetVideoCache(clip, 0) takes away the cache that would compute a frame of a node once for
        # all its readers, so a tree reading the node through all of them computes it once instead,
        # as it does a node no mode is forced on. It shows from the outside the way it does in
        # test_shared_node_nothing_reads_is_never_computed: never computed, where a frame of it
        # would be computed in full.
        src = noise(vs.YUV420P8, 64, 66)
        shared = core.std.Invert(src)
        core.std.SetVideoCache(shared, 0)
        out = core.std.Merge(src, core.std.Merge(core.std.Minimum(shared), core.std.Maximum(shared)), weight=0)
        self.assertIn(shared, out.tiled_plan())
        for n in range(3):
            self.assertEqual(planes(out.get_frame(n)), planes(src.get_frame(n)))
        self.assertNeverComputed([shared], out)

        def build(keep):
            x = core.std.Invert(src)
            core.std.SetVideoCache(x, 0)
            x = keep(x)
            return core.std.Merge(keep(core.std.Minimum(x)), keep(core.std.Maximum(x)))
        self.assertSameAsWholeFrames(build)

    @checks_plans
    def test_plan_lists_what_runs_together(self):
        # VideoNode.tiled_plan plans a frame the way requesting it does, computing nothing: the
        # filters running together, in the order they run and each with the frame it makes, which
        # a frame map changes, and the frames requested instead, with why.
        base = core.std.BlankClip(format=vs.YUV420P8, width=64, height=66, length=4)
        a = core.std.Invert(base)
        b = core.std.Convolution(a[1:], matrix=CONV3)
        c = core.std.Median(b)
        plan = c.tiled_plan(1)
        self.assertEqual([(node.node_name, frame, props_only) for node, frame, props_only in plan.nodes],
                         [('Invert', 2, False), ('Trim', 1, False), ('Convolution', 1, False), ('Median', 1, False)])
        for node in (a, b, c):
            self.assertIn(node, plan)
        self.assertNotIn(base, plan)
        self.assertEqual([(node.node_name, frame, reason) for node, frame, reason in plan.externals], [('BlankClip', 2, 'not_tiled')])
        self.assertEqual([plan.reason(base), plan.reason(base, 2), plan.reason(base, 1), plan.reason(a)], ['not_tiled', 'not_tiled', None, None])
        # each plane with rings between the filters, the chroma planes in a single band
        self.assertEqual(len(plan.planes), 3)
        for band, ring_bytes in plan.planes:
            self.assertGreater(band, 0)
            self.assertGreater(ring_bytes, 0)
        self.assertEqual([band for band, _ in plan.planes[1:]], [33, 33])
        self.assertIn('requests BlankClip frame 2: not_tiled', str(plan))
        # a filter alone has no rings, and only tiled filters have a plan
        self.assertEqual(core.std.Invert(base).tiled_plan().planes, ((66, 0), (33, 0), (33, 0)))
        self.assertIsNone(base.tiled_plan())
        self.assertNeverComputed([base, a, b, c], c)

    @checks_ring_limit
    def test_plan_says_why_filters_do_not_run_together(self):
        # Every way std filters keep a tiled filter out of the tree, by the name tiled_plan gives it.
        base = core.std.BlankClip(format=vs.YUV420P8, width=64, height=66, length=4)

        def reason(out, node, n=0):
            plan = out.tiled_plan(n)
            self.assertNotIn(node, plan)
            return plan.reason(node)

        # read by a filter outside the tree as well, which has to stay, or by the tree at another
        # frame; Expr, which isn't cheap to compute again (test_cheap_nodes_are_recomputed)
        x = core.std.Expr(base, 'x 1 +')
        outside = core.std.Maximum(x)
        self.assertEqual(reason(core.std.Minimum(x), x), 'other_readers')
        del outside
        x = core.std.Expr(base, 'x 1 +')
        self.assertEqual(reason(core.std.Merge(core.std.Minimum(x[:3]), core.std.Maximum(x[1:])), x), 'other_readers')
        # an override keeping the cache
        x = core.std.Invert(base)
        core.std.SetVideoCache(x, 1)
        self.assertEqual(reason(core.std.Median(x), x), 'cache_override')
        # an input shorter than the output, which repeats its last frame
        x = core.std.Expr(base[:2], 'x 1 +')
        self.assertEqual(reason(core.std.Merge(core.std.Invert(base), x), x, 3), 'request_pattern')
        # read whole, by FlipVertical, and so also for the other readers of a shared node, in
        # either order
        x = core.std.Invert(base)
        self.assertEqual(reason(core.std.FlipVertical(x), x), 'whole_plane')
        for flip_first in (True, False):
            x = core.std.Invert(base)
            readers = [core.std.FlipVertical(x), core.std.Median(x)]
            if not flip_first:
                readers.reverse()
            self.assertEqual(reason(core.std.Merge(*readers), x), 'whole_plane')
        # read through another plane, as MaskedMerge's mask for subsampled chroma is, and so also for
        # another reader in the tree, in either order
        x = core.std.Invert(base)
        self.assertEqual(reason(core.std.MaskedMerge(base, core.std.Invert(base), x, first_plane=True), x), 'other_plane')
        for mask_first in (True, False):
            x = core.std.Invert(base)
            readers = [core.std.MaskedMerge(base, core.std.Invert(base), x, first_plane=True), core.std.Median(x)]
            if not mask_first:
                readers.reverse()
            self.assertEqual(reason(core.std.Merge(*readers), x), 'other_plane')
        # a plane several planes of the output are made from
        x = core.std.Convolution(core.std.BlankClip(format=vs.YUV444P8, width=64, height=66), matrix=CONV3)
        self.assertEqual(reason(core.std.Invert(core.std.ShufflePlanes(x, [0, 0, 0], vs.YUV)), x), 'repeated_plane')
        # a chain longer than one tree holds
        chain = [base]
        for _ in range(70):
            chain.append(core.std.Invert(chain[-1]))
        plan = chain[-1].tiled_plan()
        self.assertEqual(len(plan.nodes), 64)
        self.assertEqual(plan.reason(chain[-65]), 'node_limit')
        # rings larger than one tree may hold: a 25-tap vertical convolution of 3072 float samples
        # a row reads 384 KiB of rings, and a tree holds 1 MiB, so two of them
        chain = [core.std.BlankClip(format=vs.GRAYS, width=3072, height=64)]
        for _ in range(10):
            chain.append(core.std.Convolution(chain[-1], matrix=[1] * 25, mode='v'))
        plan = chain[-1].tiled_plan()
        self.assertEqual(len(plan.nodes), 3)
        self.assertEqual(plan.reason(chain[7]), 'ring_limit')
        self.assertEqual(plan.planes, ((8, 2 * 384 * 2**10),))

    @checks_plans
    def test_band_stays_within_its_cap(self):
        # The band doubles from the most rows a reader reads around its own while the budget
        # allows, never past 64 rows, also from a start that isn't a power of two: two 7-tap
        # vertical convolutions start at 6, which doubles to 48.
        src = core.std.BlankClip(format=vs.GRAY8, width=1024, height=1080)
        v = core.std.Convolution(core.std.Convolution(src, matrix=[1] * 7, mode='v'), matrix=[1] * 7, mode='v')
        self.assertEqual([band for band, _ in v.tiled_plan().planes], [48])

    @checks_ring_limit
    def test_band_fills_the_rings_of_fields(self):
        # The rings of fields that are woven back hold 2 rows more, for rounding. Behind a 3x3
        # filter that makes 5 rows for a band of 2, which writes 1 row of each field, and a ring of
        # 8. The budget only allows that band here, but one of 8 fits the same rings.
        fields = core.std.SeparateFields(core.std.BlankClip(format=vs.GRAY16, width=1920, height=1080), tff=True)
        for _ in range(16):
            fields = core.std.Convolution(fields, matrix=CONV3)
        woven = core.std.DoubleWeave(fields, tff=True)
        picked = core.std.SelectEvery(woven, 2, 0)
        # for each of the two fields a ring for SeparateFields and one per convolution
        self.assertEqual(woven.tiled_plan().planes, ((8, 2 * 17 * 8 * 1920 * 2),))
        del picked

        # The rings of the filters after DoubleWeave double with the band, so it stays lower where
        # many of them would take the tree past the 1 MiB it may have, which would cut it.
        clip = core.std.SeparateFields(core.std.BlankClip(format=vs.GRAYS, width=768, height=2160), tff=True)
        for _ in range(14):
            clip = core.std.Convolution(clip, matrix=CONV3)
        clip = core.std.DoubleWeave(clip, tff=True)[::2]
        for _ in range(8):
            clip = core.std.Convolution(clip, matrix=CONV3)
        self.assertEqual([reason for _, _, reason in clip.tiled_plan().externals], ['not_tiled'])

    def test_plan_of_a_filter_whose_size_varies(self):
        # It makes each plane whole, at the size of each frame, which the plan reports as -1, and a
        # plane it passes through is shared with the input frame.
        var = core.std.Splice([core.std.BlankClip(format=vs.YUV420P8, width=64, height=64, length=2),
                               core.std.BlankClip(format=vs.YUV420P8, width=32, height=32, length=2)], mismatch=True)
        self.assertEqual(core.std.Invert(var).tiled_plan().planes, ((-1, 0), (-1, 0), (-1, 0)))
        self.assertEqual(core.std.Invert(var, planes=[0]).tiled_plan().planes, ((-1, 0), (0, 0), (0, 0)))
        self.assertIn('plane 0: the whole plane at once', str(core.std.Invert(var).tiled_plan()))

    @checks_plans
    def test_node_below_a_recomputed_one_is_computed_once(self):
        # A node that isn't cheap, read by a cheap consumer that other trees read as well, so that
        # every tree computes it again, is requested as a frame whichever reader reaches it first:
        # running together with the tree that reached it through another reader, it would also be
        # requested by the trees computing the cheap consumer again, and computed twice.
        core.num_threads = 1
        for cheap_first in (True, False):
            with self.subTest(cheap_first=cheap_first):
                base = core.std.BlankClip(format=vs.YUV420P8, width=64, height=66, length=4)
                x = core.std.Expr(base, 'x 1 +')
                costly_reader = core.std.Maximum(x)
                cheap_reader = core.std.Invert(x)
                out = core.std.Merge(cheap_reader, costly_reader) if cheap_first else core.std.Merge(costly_reader, cheap_reader)
                other = core.std.Binarize(cheap_reader)
                plan = out.tiled_plan()
                self.assertIn(cheap_reader, plan)
                self.assertEqual(plan.reason(x), 'other_readers')
                for n in range(2):
                    out.get_frame(n)
                    other.get_frame(n)
                self.assertNotIn('Expr', [member.node_name for member, _ in out.unit_members])
                self.assertGreater(x.timings, 0)

        # the same with a cheap node between the two, which the consumer that isn't recomputed
        # plans first: it is planned anew as recomputed, and the Expr below it is a frame
        for cheap_first in (True, False):
            with self.subTest(between=True, cheap_first=cheap_first):
                base = core.std.BlankClip(format=vs.YUV420P8, width=64, height=66, length=4)
                x = core.std.Expr(base, 'x 1 +')
                c1 = core.std.Invert(x)
                c2 = core.std.Invert(c1)
                inner = core.std.Merge(c2, c1) if cheap_first else core.std.Merge(c1, c2)
                out = core.std.Merge(inner, core.std.Minimum(x))
                other = core.std.Binarize(c2)
                self.assertEqual(out.tiled_plan().reason(x), 'other_readers')
                self.assertEqual(other.tiled_plan().reason(x), 'other_readers')
                for n in range(2):
                    out.get_frame(n)
                    other.get_frame(n)
                self.assertNotIn('Expr', [member.node_name for member, _ in out.unit_members])
        # a filter only frame properties are taken from computes no rows, so it stays in the tree
        base = core.std.BlankClip(format=vs.YUV420P8, width=64, height=66, length=4)
        props = core.std.Expr(base, 'x 2 *')
        copied = core.std.CopyFrameProps(base, props)
        readers = [core.std.Maximum(copied), core.std.Minimum(copied)]
        self.assertIn((props.node_name, 0, True), [(node.node_name, frame, props_only) for node, frame, props_only in readers[0].tiled_plan().nodes])

    def counted(self, length, fmt=vs.YUV420P8):
        """A clip that isn't tiled and counts the frames it computes, in calls[0]."""
        calls = [0]
        blank = core.std.BlankClip(format=fmt, width=64, height=64, length=length)

        def fill(n, f):
            calls[0] += 1
            return f
        return core.std.ModifyFrame(blank, blank, fill), calls

    @checks_plans
    def test_frame_shown_often_is_computed_once(self):
        # Cheap filters and maps are computed again where two frames of their consumer read them,
        # as the fields of a frame are, but a frame more than two frames show (a still under a
        # longer clip, a frame Loop or FreezeFrames repeats) stays a requested frame, which its
        # cache computes once.
        core.num_threads = 1
        base = core.std.BlankClip(format=vs.YUV420P8, width=64, height=64, length=12)
        still = core.std.Invert(base[:1])
        self.assertEqual(core.std.Merge(base, still).tiled_plan(5).reason(still), 'request_pattern')
        self.assertIn(still, core.std.Merge(base[:2], still).tiled_plan(1))
        looped = core.std.Limiter(base[:4])
        self.assertEqual(core.std.Invert(core.std.Loop(looped, 3)).tiled_plan(5).reason(looped), 'request_pattern')
        self.assertIn(looped, core.std.Invert(core.std.Loop(looped, 2)).tiled_plan(5))
        frozen = core.std.Limiter(base)
        out = core.std.Invert(core.std.FreezeFrames(frozen, first=[2], last=[9], replacement=[4]))
        self.assertEqual(out.tiled_plan(5).reason(frozen), 'request_pattern')
        self.assertIn(frozen, out.tiled_plan(11))
        fields = core.std.Limiter(base)
        self.assertIn(fields, core.std.SeparateFields(fields, tff=True).tiled_plan(5))
        source, calls = self.counted(4)
        out = core.std.Merge(base, source[0])
        for n in range(out.num_frames):
            out.get_frame(n)
        self.assertEqual(calls[0], 1)
        source, calls = self.counted(4)
        out = core.std.Invert(core.std.Loop(core.std.Limiter(source), 3))
        for n in range(out.num_frames):
            out.get_frame(n)
        self.assertEqual(calls[0], 4)

    @checks_plans
    def test_frames_below_recomputed_filters_are_computed_once(self):
        # What a tree requests below a filter it computes again is requested by every tree doing
        # so, so the core keeps the cache of such a node on, whose one consumer never asks twice.
        core.num_threads = 1
        source, calls = self.counted(6)
        y = core.std.ShufflePlanes(source, 0, vs.GRAY)
        readers = [core.std.Maximum(y), core.std.Minimum(y)]
        for n in range(6):
            for reader in readers:
                reader.get_frame(n)
        self.assertEqual(calls[0], 6)
        source, calls = self.counted(6)
        fields = core.std.SeparateFields(core.std.SetFieldBased(source, 2))
        for n in range(fields.num_frames):
            fields.get_frame(n)
        self.assertEqual(calls[0], 6)

    def test_frames_below_a_reader_of_properties_alone_are_computed_once(self):
        # So is what they request through a frame map only properties are taken from.
        core.num_threads = 1
        blank = core.std.BlankClip(format=vs.YUV420P8, width=64, height=64, length=8)
        for between in (lambda clip: core.std.SetFrameProps(clip, Foo=1), lambda clip: core.std.AssumeFPS(clip, fpsnum=30)):
            source, calls = self.counted(8)
            x = core.std.Invert(core.std.CopyFrameProps(core.std.Invert(blank), between(source)))
            out = core.std.Merge(x, core.std.Trim(x, 1))
            for n in range(out.num_frames):
                out.get_frame(n)
            self.assertEqual(calls[0], 8)

    @checks_plans
    def test_filter_also_requested_from_outside_is_one_frame(self):
        # Two tiled filters of one tree read the mask, whose frames are requested from outside the
        # graph as well, as vspipe does for an alpha output: from then on it is one cached frame for
        # all of them, until its consumers change, as when a script inspects a clip it builds on, or
        # the requests stop (test_a_look_from_outside_lapses).
        core.num_threads = 1
        source, calls = self.counted(6, vs.GRAY8)
        blank = core.std.BlankClip(format=vs.GRAY8, width=64, height=64, length=6)
        mask = core.std.Expr(source, 'x 128 > 255 0 ?')
        main = core.std.MaskedMerge(core.std.MaskedMerge(blank, core.std.Invert(blank), mask), core.std.Median(blank), mask)
        self.assertIn(mask, main.tiled_plan())
        mask.get_frame(0)
        self.assertEqual(main.tiled_plan().reason(mask), 'other_readers')
        for n in range(6):
            main.get_frame(n)
            mask.get_frame(n)
        self.assertEqual(calls[0], 6)
        inspected = core.std.Expr(blank, 'x 1 +')
        inspected.get_frame(0)
        self.assertIn(inspected, core.std.Merge(core.std.Invert(inspected), core.std.Median(inspected)).tiled_plan())

    def test_one_reader_and_an_outside_request_share_a_frame(self):
        # So it is with one tiled filter reading it, which would otherwise make the frame's rows
        # itself beside the frame made for the outside request.
        core.num_threads = 1
        source, calls = self.counted(12, vs.GRAY8)
        x = core.std.Expr(source, 'x 1 +')
        main = core.std.Invert(x)
        for n in range(12):
            x.get_frame(n)
            main.get_frame(n)
        self.assertEqual(calls[0], 12)

    def test_one_reader_making_the_last_frame_again_and_an_outside_request_share_frames(self):
        # Also when that reader is longer, which has it ask for the last frame again: the cache keeps
        # every frame for the outside request, not only the last.
        core.num_threads = 1
        source, calls = self.counted(12, vs.GRAY8)
        x = core.std.Expr(source, 'x 1 +')
        main = core.std.Merge(core.std.BlankClip(format=vs.GRAY8, width=64, height=64, length=24), x)
        for n in range(11):
            x.get_frame(n)
            main.get_frame(n)
        self.assertEqual(calls[0], 11)

    @checks_plans
    def test_a_look_from_outside_lapses(self):
        # A frame requested from outside once, after the graph is built, as a preview or a script
        # looking at a clip does, keeps the filter out of the trees reading it only until 256 of its
        # frames have been made without another; plans asked for in between change nothing.
        blank = core.std.BlankClip(format=vs.YUV444P8, width=64, height=64, length=1000)
        shared = core.std.Median(blank)
        out = core.std.Invert(core.std.ShufflePlanes(core.std.Merge(core.std.Invert(shared), core.std.Median(shared)), 0, vs.GRAY))
        self.assertIn(shared, out.tiled_plan())
        shared.get_frame(0)
        for _ in range(300):
            out.tiled_plan(1)
        self.assertEqual(out.tiled_plan(1).reason(shared), 'other_readers')
        for n in range(400):
            out.get_frame(n)
        self.assertIn(shared, out.tiled_plan(400))

    def test_a_look_from_outside_lapses_whatever_reads_the_filter(self):
        # So it does where the one reader isn't tiled and never asks to run it together with itself:
        # the cache the look turned on goes once the frames are made for that reader alone, as each
        # of its two requests for a frame of its own then makes the filter's frame again.
        core.num_threads = 1
        source, calls = self.counted(600, vs.GRAY8)
        x = core.std.Expr(source, 'x 1 +')
        reader = core.std.Transpose(x)
        core.std.SetVideoCache(reader, mode=0)
        x.get_frame(0)
        for n in range(1, 400):
            reader.get_frame(n)
        calls[0] = 0
        for n in range(400, 405):
            reader.get_frame(n)
            reader.get_frame(n)
        self.assertEqual(calls[0], 10)

    @checks_plans
    def test_recomputing_is_bounded(self):
        # What a tree computes again counts every filter below the one other trees read as well,
        # not only that one, and a chain past the bound is a frame of its own, at every frame.
        def chain(length):
            clips = [core.std.BlankClip(format=vs.YUV420P8, width=64, height=66, length=8)]
            for _ in range(length):
                clips.append(core.std.Invert(clips[-1]))
            return clips[-1]
        within, beyond = chain(RECOMPUTED), chain(RECOMPUTED + 1)
        readers = [core.std.Maximum(within), core.std.Minimum(within), core.std.Maximum(beyond), core.std.Minimum(beyond)]
        self.assertEqual(len(readers[0].tiled_plan().nodes), RECOMPUTED + 1)
        self.assertEqual(readers[2].tiled_plan().reason(beyond), 'other_readers')
        self.assertEqual(len(readers[2].tiled_plan().nodes), 1)
        # read at two frames, the chain counts twice
        two = chain(RECOMPUTED // 2 + 1)
        plan = core.std.Merge(two[:-1], two[1:]).tiled_plan(3)
        self.assertEqual([plan.reason(two, 3), plan.reason(two, 4)], ['other_readers', 'other_readers'])

    @checks_plans
    def test_frame_made_anyway_is_not_computed_again(self):
        # A cheap filter another consumer takes as a whole frame whatever trees do (a filter that
        # isn't tiled, also through a map, or a tiled one reading it through another plane) is
        # requested as that frame by its tiled readers, not computed again, and computed again
        # once that consumer is gone.
        base = core.std.BlankClip(format=vs.YUV444P8, width=64, height=64, length=4)
        mask = core.std.Invert(core.std.Invert(core.std.BlankClip(base, format=vs.GRAY8)))
        merged = core.std.MaskedMerge(base, core.std.Invert(base), mask)
        reader = core.std.Limiter(mask)
        self.assertEqual(merged.tiled_plan().reason(mask), 'other_plane')
        self.assertEqual(reader.tiled_plan().reason(mask), 'other_readers')
        cheap = core.std.Invert(base)
        stats = core.std.PlaneStats(core.std.ShufflePlanes(cheap, 0, vs.GRAY))
        reader = core.std.Limiter(cheap)
        self.assertEqual(reader.tiled_plan().reason(cheap), 'other_readers')
        del stats
        self.assertIn(cheap, reader.tiled_plan())
        # two readers beside the tree's own, or one map given it three times, would each compute it
        cheap = core.std.Invert(base)
        readers = [core.std.Limiter(cheap), core.std.Maximum(cheap), core.std.Minimum(cheap)]
        self.assertEqual(readers[0].tiled_plan().reason(cheap), 'other_readers')
        cheap = core.std.Invert(base)
        self.assertEqual(core.std.Limiter(core.std.Splice([cheap, cheap, cheap])).tiled_plan().reason(cheap), 'other_readers')
        # a frame SelectEvery shows three times is requested by each of them
        cheap = core.std.Invert(core.std.BlankClip(base, length=12))
        often = core.std.Limiter(core.std.SelectEvery(cheap, 2, [0, 1, 0, 1, 0, 1]))
        self.assertEqual([often.tiled_plan(n).reason(cheap) for n in (0, 2, 4)], ['request_pattern'] * 3)

    @checks_plans
    def test_cache_kept_for_trees_lapses(self):
        # The cache kept on below a filter several trees compute again stays on while they do, and
        # lapses once the filter has one reader again, after which what is below runs with it.
        base = core.std.BlankClip(format=vs.YUV420P8, width=64, height=64, length=200)
        costly = core.std.Expr(base, 'x 1 +')
        cheap = core.std.Invert(costly)
        out = core.std.Expr(cheap, 'x 2 +')
        self.assertIn(costly, out.tiled_plan())
        other = core.std.CropRel(cheap, left=2)
        for n in range(100):
            out.get_frame(n)
            other.get_frame(n)
        self.assertEqual(out.tiled_plan().reason(costly), 'other_readers')
        del other
        self.assertEqual(out.tiled_plan().reason(costly), 'other_readers')
        for n in range(100):
            out.get_frame(n)
        self.assertIn(costly, out.tiled_plan())

    @checks_plans
    def test_tiled_plan_changes_nothing(self):
        # Planning frames without making them leaves the cache kept on below a filter several trees
        # computed again as it is, so the next frame made is made as it would have been.
        base = core.std.BlankClip(format=vs.YUV420P8, width=64, height=64, length=8)
        costly = core.std.Expr(base, 'x 1 +')
        cheap = core.std.Invert(costly)
        out = core.std.Expr(cheap, 'x 2 +')
        other = core.std.CropRel(cheap, left=2)
        out.get_frame(0)
        other.get_frame(0)
        del other
        for _ in range(100):
            out.tiled_plan(1)
        self.assertEqual(out.tiled_plan(1).reason(costly), 'other_readers')
        costly.timings = 0
        out.get_frame(1)
        self.assertGreater(costly.timings, 0)

    @checks_plans
    def test_one_chain_past_the_bound_leaves_the_others(self):
        def chain(length):
            clips = [core.std.BlankClip(format=vs.YUV420P8, width=64, height=64, length=8)]
            for _ in range(length):
                clips.append(core.std.Invert(clips[-1]))
            return clips[-1]
        for long_first in (True, False):
            with self.subTest(long_first=long_first):
                long, short = chain(RECOMPUTED + 4), chain(1)
                others = [core.std.Limiter(long), core.std.Limiter(short)]
                plan = (core.std.Merge(long, short) if long_first else core.std.Merge(short, long)).tiled_plan()
                self.assertEqual(plan.reason(long), 'other_readers')
                self.assertIn(short, plan)

    @checks_plans
    def test_reader_of_properties_alone_decides_nothing_about_rows(self):
        # FlipVertical reads its input whole, but one only properties are taken from reads no rows,
        # so the Expr another filter reads runs in the tree.
        base = core.std.BlankClip(format=vs.YUV420P8, width=64, height=64, length=4)
        x = core.std.Expr(base, 'x 1 +')
        out = core.std.Expr(core.std.CopyFrameProps(core.std.Expr(x, 'x 2 +'), core.std.FlipVertical(x)), 'x 3 +')
        self.assertIn(x, out.tiled_plan())
        self.assertSameAsWholeFrames(lambda keep: core.std.Expr(core.std.CopyFrameProps(
            keep(core.std.Expr(keep(core.std.Expr(noise(vs.YUV420P8, 64, 64), 'x 1 +')), 'x 2 +')), core.std.FlipVertical(noise(vs.YUV420P8, 64, 64, seed=2))), 'x 3 +'))

    @checks_plans
    def test_separatefields_keeps_two_rows_for_each_it_writes(self):
        fields = core.std.SeparateFields(core.std.Invert(core.std.BlankClip(format=vs.GRAY8, width=1024, height=1080)), tff=True)
        self.assertEqual(fields.tiled_plan().planes, ((64, 128 * 1024),))

    def test_splitplanes_refuses_a_size_that_varies(self):
        var = core.std.Splice([core.std.BlankClip(format=vs.YUV420P8, width=64, height=48, length=2),
                               core.std.BlankClip(format=vs.YUV420P8, width=32, height=24, length=2)], mismatch=True)
        with self.assertRaisesRegex(vs.Error, 'SplitPlanes'):
            core.std.SplitPlanes(var)

    def test_doubleweave_last_frame_is_top_field_first(self):
        # The last frame weaves the last field with itself and has always been top field first.
        clip = core.std.BlankClip(format=vs.YUV420P8, width=64, height=64, length=2)
        for tff in (True, False):
            woven = core.std.DoubleWeave(core.std.SeparateFields(clip, tff=tff), tff=tff)
            self.assertEqual([woven.get_frame(n).props['_FieldBased'] for n in range(woven.num_frames)][-1], 2)

    @checks_ring_limit
    def test_ring_limit_cuts_where_the_rings_are_largest(self):
        # One wide vertical convolution among many 3x3 filters raises the band of the whole plane,
        # and every ring with it, past what a tree may hold although each would fit on its own. Its
        # input has the largest ring: as a frame of its own it takes that halo from the band, and
        # the rest of the tree fits at the band of the 3x3 filters. Frames made that way are the
        # frames made whole.
        def build(src, keep=lambda clip: clip):
            below = src
            for _ in range(31):
                below = keep(core.std.Convolution(below, matrix=CONV3))
            out = keep(core.std.Convolution(below, matrix=[1] * 25, mode='v'))
            for _ in range(31):
                out = keep(core.std.Convolution(out, matrix=CONV3))
            return below, out

        below, out = build(core.std.BlankClip(format=vs.GRAYS, width=1920, height=1080))
        plan = out.tiled_plan()
        self.assertEqual([(node.node_name, reason) for node, _, reason in plan.externals], [('Convolution', 'ring_limit')])
        self.assertEqual(plan.reason(below), 'ring_limit')
        self.assertEqual(len(plan.nodes), 32)
        self.assertEqual(plan.planes[0][0], 2)
        self.assertLessEqual(plan.planes[0][1], 2**20)
        self.assertGreater(len(below.tiled_plan().nodes), 1)

        # an eighth of the width takes an eighth of the rings, which fit
        self.assertEqual([reason for _, _, reason in build(noise(vs.GRAYS, 240, 128, length=1))[1].tiled_plan().externals], ['not_tiled'])
        self.assertSameAsWholeFrames(lambda keep: build(noise(vs.GRAYS, 16384, 64, length=1), keep)[1], frames=1)

    def test_frames_stay_right_while_the_graph_changes(self):
        # Planning a tree asks its nodes about their caches and consumers one after the other, and
        # other threads change both meanwhile: filters come and go, and caches are switched on, off
        # and emptied. The answers may only change what a frame costs, never what is in it.
        src = self.pin(noise(vs.YUV420P8, 96, 260, length=6))

        def shared(keep):
            inverted, median = keep(core.std.Invert(src)), keep(core.std.Median(src))
            woven = keep(core.std.DoubleWeave(keep(core.std.SeparateFields(inverted, tff=True)), tff=True))
            return [inverted, median, keep(core.std.Convolution(inverted, matrix=CONV3)), keep(core.std.Reverse(median)),
                    keep(core.std.SelectEvery(woven, 2, 0)), keep(core.std.ShufflePlanes([median, inverted], [0, 1, 2], vs.YUV))]

        # The last two read the clip at rows far apart, which its ring must have room for.
        readers = [lambda clip, keep: core.std.Merge(keep(core.std.Convolution(clip, matrix=CONV3)), keep(core.std.Median(clip))),
                   lambda clip, keep: core.std.StackVertical([keep(core.std.Crop(clip, top=128)), keep(core.std.Crop(clip, bottom=132))]),
                   lambda clip, keep: core.std.Merge(clip, keep(core.std.AddBorders(keep(core.std.Crop(clip, top=100)), bottom=100)))]
        expected = {(i, k): [planes(f) for f in self.pin(read(clip, self.pin)).frames()]
                    for i, clip in enumerate(shared(self.pin)) for k, read in enumerate(readers)}
        live = shared(lambda clip: clip)
        core.num_threads = 8
        end = time.monotonic() + 1.5

        def render(seed):
            rng = random.Random(seed)
            while time.monotonic() < end:
                i, k = rng.randrange(len(live)), rng.randrange(len(readers))
                out = readers[k](live[i], lambda clip: clip)
                numbers = [rng.randrange(out.num_frames) for _ in range(4)]
                for n, frame in zip(numbers, [out.get_frame_async(n) for n in numbers]):
                    self.assertEqual(planes(frame.result(60)), expected[i, k][n], f'frame {n} of reader {k} of node {i}')

        with concurrent.futures.ThreadPoolExecutor(4) as pool:
            jobs = [pool.submit(render, seed) for seed in range(4)]
            rng = random.Random(4)
            while time.monotonic() < end:
                clip = rng.choice(live)
                change = rng.randrange(3)
                if change == 0:
                    core.std.SetVideoCache(clip, mode=rng.choice([-1, 0, 1]))
                elif change == 1:
                    clip.clear_cache()
                else:
                    clip.get_frame(rng.randrange(clip.num_frames)).close()
            for job in jobs:
                job.result()

    def test_very_long_chain_of_maps(self):
        # Telling the filters below a map that its frames are taken goes down one call per map, so
        # there is a limit to it. Without one this overflows the stack, hence a process of its own.
        script = '\n'.join([
            'import sys, threading',
            f'sys.path[:0] = {sys.path!r}',
            'import vapoursynth as vs',
            'def run():',
            '    clip = vs.core.std.BlankClip(format=vs.GRAY8, width=64, height=16)',
            '    for i in range(30000):',
            '        clip = vs.core.std.SetFrameProps(clip, number=i)',
            '    print(clip.get_frame(3).props["number"])',
            'threading.stack_size(512 * 1024)',
            'thread = threading.Thread(target=run)',
            'thread.start()',
            'thread.join()'])
        result = subprocess.run([sys.executable, '-c', script], capture_output=True, text=True, timeout=120)
        self.assertEqual((result.returncode, result.stdout.splitlines()[:1]), (0, ['29999']), result.stderr)

    @checks_ring_limit
    def test_waiting_rows_of_tall_rings_do_not_count(self):
        # Stacked on top of a filtered version of itself, a clip is kept whole until the lower half
        # is made. All but the few rows its two readers are working on only wait meanwhile, so that
        # doesn't cut the tree, however large the frames are.
        def build(keep, src):
            x = keep(core.std.Invert(src))
            return core.std.StackVertical([x, keep(core.std.Convolution(x, matrix=CONV3))])

        plan = build(lambda clip: clip, core.std.BlankClip(format=vs.GRAYS, width=3840, height=2160)).tiled_plan()
        self.assertEqual([reason for _, _, reason in plan.externals], ['not_tiled'])
        # all of the clip and 4 rows of the convolution
        self.assertEqual(plan.planes[0][1], (2160 + 4) * 3840 * 4)
        src = noise(vs.GRAYS, 1920, 200, length=1)
        self.assertSameAsWholeFrames(lambda keep: build(keep, src), frames=1)

        # The rows waiting in smaller rings do count. Here every clip is read again a few rows later,
        # and the rings of all of them would push each other out of the cache.
        def steps(keep, x):
            for _ in range(12):
                y = x
                for _ in range(4):
                    y = keep(core.std.Convolution(y, matrix=CONV3))
                x = keep(core.std.Merge(x, y))
            return x

        plan = steps(lambda clip: clip, core.std.BlankClip(format=vs.GRAYS, width=960, height=540)).tiled_plan()
        self.assertIn('ring_limit', [reason for _, _, reason in plan.externals])
        self.assertLessEqual(plan.planes[0][1], RING_LIMIT)

    def test_budgets_from_the_environment(self):
        # VS_TILED_BAND_BUDGET and VS_TILED_RING_MEMORY replace the two cache budgets. The core
        # reads them once, so every setting gets a process of its own, which plans 8 convolutions
        # in a row with fusion on whatever this one runs with. Their 7 rings take 1024 bytes a row
        # each: 128 KiB allows a band of 16 (2 x 16 x 7 KiB), the rings then holding 32 rows.
        script = '\n'.join([
            'import sys',
            f'sys.path[:0] = {sys.path!r}',
            'import vapoursynth as vs',
            'chain = [vs.core.std.BlankClip(format=vs.GRAY8, width=1024, height=512)]',
            'for _ in range(8):',
            f'    chain.append(vs.core.std.Convolution(chain[-1], matrix={CONV3!r}))',
            'plan = chain[-1].tiled_plan()',
            'print(repr((len(plan.nodes), plan.planes, [reason for _, _, reason in plan.externals])))'])

        def planned(**env):
            run_env = {name: value for name, value in os.environ.items() if not name.startswith('VS_TILED_')}
            result = subprocess.run([sys.executable, '-c', script], env=dict(run_env, **env), capture_output=True, text=True, timeout=120)
            self.assertEqual(result.returncode, 0, result.stderr)
            # the first line alone, as a core built with VS_LOCK_ORDER_CHECK prints its report after it
            return ast.literal_eval(result.stdout.splitlines()[0])

        self.assertEqual(planned(), (8, ((16, 7 * 32 * 1024),), ['not_tiled']))
        # no budget leaves the band at the halo, a large one takes it to its cap of 64
        self.assertEqual(planned(VS_TILED_BAND_BUDGET='0'), (8, ((2, 7 * 4 * 1024),), ['not_tiled']))
        self.assertEqual(planned(VS_TILED_BAND_BUDGET=str(2**20)), (8, ((64, 7 * 128 * 1024),), ['not_tiled']))
        # rings over the budget: the deepest of the equal ones becomes a frame of its own
        self.assertEqual(planned(VS_TILED_RING_MEMORY='200000'), (7, ((16, 6 * 32 * 1024),), ['ring_limit']))
        # anything but digits is ignored
        self.assertEqual(planned(VS_TILED_BAND_BUDGET='64K', VS_TILED_RING_MEMORY='-1'), (8, ((16, 7 * 32 * 1024),), ['not_tiled']))

    @unittest.skipUnless(FUSION_DISABLED, 'VS_TILED_FUSION=0 only')
    def test_plan_without_fusion(self):
        base = core.std.BlankClip(format=vs.YUV420P8, width=64, height=66)
        x = core.std.Invert(base)
        plan = core.std.Median(x).tiled_plan()
        self.assertEqual([node.node_name for node, _, _ in plan.nodes], ['Median'])
        self.assertEqual(plan.reason(x), 'fusion_disabled')


if __name__ == '__main__':
    unittest.main()
