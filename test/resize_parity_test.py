# CPU and GPU resize must agree: the same frames fail, the same frames succeed with the same colour
# properties, and their pixels agree. The sweep crosses source formats, target formats, frame
# colour tags and the colour arguments over every family pair; each clip has two frames, the first
# tagged and the second not, since what the arguments stand in for and when an error happens are
# decided per frame. Pixels are compared to within 0.5% of the range, which the known precision
# differences between the paths stay well inside: this is about what a conversion means, while
# test/gpuresize_test.py pins the GPU's precision against a reference.
#
# The content stays inside each format's nominal range, with modest chroma, because outside it the
# two paths part in known ways that say nothing about meaning: zimg clamps an integer intermediate
# the GPU does not have (below-legal chroma converted to full range before upsampling), and its
# float to integer conversion overflows to zero where the GPU saturates (out of gamut YUV decoded
# from PQ to linear light reaches 10^5).
import ctypes
import itertools
import struct
import unittest

import vapoursynth as vs

try:
    from gputestsupport import HAVE_GPU
except ImportError:
    from test.gputestsupport import HAVE_GPU

core = vs.core

WIDTH, HEIGHT = 16, 8
TAGS = ('_Matrix', '_Transfer', '_Primaries', '_Range', '_ChromaLocation')
TOLERANCE = 0.005

SOURCES = [vs.GRAY8, vs.GRAY16, vs.GRAYS, vs.RGB24, vs.RGBS, vs.YUV420P8, vs.YUV444P16, vs.YUV444PS]
TARGETS = [vs.GRAY16, vs.GRAYS, vs.RGB48, vs.RGBS, vs.YUV444P16, vs.YUV420P16, vs.YUV444PS]
TAG_SETS = [
    {},
    {'_Matrix': 1, '_Transfer': 1, '_Primaries': 1, '_Range': 0},
    {'_Matrix': 6, '_Transfer': 6, '_Primaries': 6},
    {'_Matrix': 10, '_Transfer': 1, '_Primaries': 9},
    {'_Matrix': 0},
    {'_Matrix': 9, '_Transfer': 16, '_Primaries': 9},
    {'_Matrix': 14, '_Transfer': 16, '_Primaries': 9},
    {'_Transfer': 13, '_Primaries': 1},
    {'_Range': 1},
    {'_Matrix': 2, '_Transfer': 2, '_Primaries': 2},
]
ARG_SETS = [
    {},
    {'matrix_s': '709'},
    {'matrix_s': '170m'},
    {'matrix_s': 'rgb'},
    {'matrix_in_s': '709'},
    {'matrix_in_s': 'rgb'},
    {'transfer_s': '709'},
    {'transfer_s': 'srgb'},
    {'transfer_in_s': '709'},
    {'transfer_in_s': '709', 'transfer_s': 'srgb'},
    {'primaries_s': '2020'},
    {'primaries_in_s': '709', 'primaries_s': '2020'},
    {'primaries_in_s': '709'},
    {'matrix_s': '709', 'transfer_s': 'srgb'},
    {'matrix_s': '709', 'transfer_in_s': '709'},
    {'matrix_in_s': '709', 'matrix_s': '2020ncl'},
    {'matrix_s': '2020cl'},
    {'matrix_in_s': '2020cl'},
    {'range_s': 'full'},
    {'range_in_s': 'full'},
    {'matrix_in_s': '709', 'transfer_in_s': '709', 'primaries_in_s': '709', 'transfer_s': 'linear'},
    {'matrix_s': 'ictcp', 'transfer_s': 'st2084', 'primaries_s': '2020'},
    {'matrix_s': 'ycgco'},
]


def source_clip(fmt_id, tags, untagged=None):
    """Two frames of smooth content with colour in it, inside the format's nominal range: frame 0
    carries tags, frame 1 untagged (another dict of tags when given), and neither any other
    underscore property."""
    fmt = core.get_video_format(fmt_id)
    frame_tags = [tags, untagged or {}]
    base = core.std.BlankClip(format=fmt_id, width=WIDTH, height=HEIGHT, length=2)
    bits = fmt.bits_per_sample

    def code(v, chroma):
        """A value in [0, 1], or chroma in [-0.5, 0.5], as the format stores it: RGB full range,
        everything else limited, as an untagged frame is read."""
        if fmt.sample_type == vs.FLOAT:
            return v
        if fmt.color_family == vs.RGB:
            return round(v * ((1 << bits) - 1))
        if chroma:
            return round((1 << (bits - 1)) + v * (224 << (bits - 8)))
        return round((16 << (bits - 8)) + v * (219 << (bits - 8)))

    def fill(n, f):
        out = f.copy()
        for p in range(fmt.num_planes):
            pw = WIDTH >> (fmt.subsampling_w if p else 0)
            ph = HEIGHT >> (fmt.subsampling_h if p else 0)
            chroma = fmt.color_family == vs.YUV and p > 0
            ptr = out.get_write_ptr(p).value
            stride = out.get_stride(p)
            for y in range(ph):
                ramp = [((x * (p + 1) + y * (3 - p)) % (pw + ph)) / (pw + ph) for x in range(pw)]
                vals = [code(0.24 * (r - 0.5) if chroma else 0.05 + 0.9 * r, chroma) for r in ramp]
                if fmt.sample_type == vs.FLOAT:
                    row = struct.pack(f'={pw}{"f" if fmt.bytes_per_sample == 4 else "e"}', *vals)
                else:
                    row = struct.pack(f'={pw}{"B" if fmt.bytes_per_sample == 1 else "H"}', *vals)
                ctypes.memmove(ptr + y * stride, row, len(row))
        for key in list(out.props.keys()):
            if key.startswith('_') and key not in ('_DurationNum', '_DurationDen'):
                del out.props[key]
        for k, v in frame_tags[n].items():
            out.props[k] = v
        return out

    return base.std.ModifyFrame(base, fill)


def samples(f):
    fmt = f.format
    code = 'B' if fmt.bytes_per_sample == 1 else ('H' if fmt.sample_type == vs.INTEGER else ('e' if fmt.bytes_per_sample == 2 else 'f'))
    out = []
    for p in range(fmt.num_planes):
        pw = f.width >> (fmt.subsampling_w if p else 0)
        ph = f.height >> (fmt.subsampling_h if p else 0)
        ptr, stride = f.get_read_ptr(p).value, f.get_stride(p)
        for y in range(ph):
            out.extend(struct.unpack(f'={pw}{code}', ctypes.string_at(ptr + y * stride, pw * fmt.bytes_per_sample)))
    return out


def outcomes(clip, kwargs):
    """Per frame: ('error', message) or ('ok', colour tags, format, samples). A creation error
    fails every frame."""
    try:
        node = core.resize.Bilinear(clip, **kwargs)
        if node.gpu_resident:
            node = core.std.GPUDownload(node)
    except vs.Error as e:
        return [('error', str(e).splitlines()[0])] * clip.num_frames
    result = []
    for n in range(clip.num_frames):
        try:
            f = node.get_frame(n)
            result.append(('ok', {k: int(f.props[k]) for k in TAGS if k in f.props}, f.format, samples(f)))
        except vs.Error as e:
            result.append(('error', str(e).splitlines()[0]))
    return result


def disagreement(cpu, gpu):
    """None when the two outcomes of a frame agree, else what differs."""
    if cpu[0] != gpu[0]:
        return f'CPU {cpu[0]}: {cpu[1] if cpu[0] == "error" else cpu[1]} / GPU {gpu[0]}: {gpu[1] if gpu[0] == "error" else gpu[1]}'
    if cpu[0] == 'error':
        return None
    if cpu[1] != gpu[1]:
        return f'tags CPU {cpu[1]} / GPU {gpu[1]}'
    fmt = cpu[2]
    peak = 1.0 if fmt.sample_type == vs.FLOAT else float((1 << fmt.bits_per_sample) - 1)
    worst = 0.0
    for a, b in zip(cpu[3], gpu[3]):
        if fmt.sample_type == vs.FLOAT:
            # Above linear 2.0, zimg's AVX-512 power function saturates and the GPU does not: a
            # known and accepted difference in HDR to SDR conversions without tone mapping.
            a, b = min(a, 1.0), min(b, 1.0)
            # Linear light from PQ runs to a hundred times the nominal peak, where float
            # precision is relative.
            worst = max(worst, abs(a - b) / max(1.0, abs(a), abs(b)))
        else:
            worst = max(worst, abs(a - b) / peak)
    return f'pixels differ by {worst:.4f} of the range' if worst > TOLERANCE else None


@unittest.skipUnless(HAVE_GPU, 'no usable Vulkan device')
class ResizeParityTest(unittest.TestCase):
    def assertSame(self, clip, kwargs, what):
        kwargs = dict(kwargs, approximate_gamma=False)
        cpu = outcomes(clip, kwargs)
        gpu = outcomes(core.std.GPUUpload(clip), kwargs)
        for n, (c, g) in enumerate(zip(cpu, gpu)):
            problem = disagreement(c, g)
            self.assertIsNone(problem, f'{what}, frame {n}: {problem}')

    def test_reported_cases(self):
        cases = [
            ('GRAY tagged 2020cl to RGB', vs.GRAYS, {'_Matrix': 10, '_Transfer': 1}, {'format': vs.RGBS}),
            ('a GRAY clip given only a matrix', vs.GRAY16, {'_Matrix': 1}, {'matrix_s': '170m'}),
            ('a GRAY clip given only a transfer', vs.GRAY16, {'_Matrix': 1, '_Transfer': 1}, {'transfer_s': 'srgb'}),
            ('an RGB clip given only a matrix', vs.RGB24, {}, {'matrix_s': '709'}),
            ('RGB tagged rgb, then untagged, with a YUV matrix_in', vs.RGB24, {'_Matrix': 0}, {'format': vs.YUV444P8, 'matrix_s': '709', 'matrix_in_s': '709'}),
            ('untagged RGB to YUV with only transfer_in', vs.RGB24, {}, {'format': vs.YUV444P8, 'matrix_s': '709', 'transfer_in_s': '709'}),
            ('untagged GRAY to RGB with no matrix', vs.GRAY8, {}, {'format': vs.RGB24}),
        ]
        for what, fmt, tags, kwargs in cases:
            with self.subTest(what):
                self.assertSame(source_clip(fmt, tags), kwargs, what)

    def test_chroma_kernel(self):
        # resample_filter_uv resamples YUV chroma and nothing else: zimg resizes RGB's three planes
        # together with the main kernel, at either end of a conversion. Scaling up puts the
        # conversion's resample after its colour pass, scaling down before it.
        cases = [
            (vs.RGBS, vs.RGBS, {}),
            (vs.YUV444PS, vs.YUV444PS, {}),
            (vs.YUV420P8, vs.RGBS, {'matrix_in_s': '709'}),
            (vs.RGBS, vs.YUV444PS, {'matrix_s': '709'}),
            (vs.GRAYS, vs.RGBS, {}),
        ]
        for src, dst, kwargs in cases:
            for width, height in ((32, 16), (8, 4)):
                what = f'{core.get_video_format(src).name} -> {core.get_video_format(dst).name} at {width}x{height}'
                with self.subTest(what):
                    self.assertSame(source_clip(src, {}), dict(kwargs, format=dst, width=width, height=height,
                                                               resample_filter_uv='point'), what)

    def test_colour_conversions_agree(self):
        failures = []
        for src, dst, tags, args in itertools.product(SOURCES, TARGETS, TAG_SETS, ARG_SETS):
            kwargs = dict(args, format=dst, approximate_gamma=False)
            clip = source_clip(src, tags)
            for n, (c, g) in enumerate(zip(outcomes(clip, kwargs), outcomes(core.std.GPUUpload(clip), kwargs))):
                problem = disagreement(c, g)
                if problem:
                    failures.append(f'{core.get_video_format(src).name} -> {core.get_video_format(dst).name}, '
                                    f'tags {tags if n == 0 else {}}, {args}, frame {n}: {problem}')
        if failures:
            self.fail(f'{len(failures)} frames differ; the first ones:\n' + '\n'.join(failures[:40]))


if __name__ == '__main__':
    unittest.main()
