"""Small textures read on the CPU (gfx_vk_tex.c "small textures read on the CPU"): the production helpers, compiled with the real deswizzle, texture layout and BC decoder.

vk_tex_value_bits: a colour texture whose texels all share one first component (the default textures a game binds to shadow-map slots that a depth comparison reads;
the Switch's sampler compares against the first component) gives that component in [0, 1]; the other channels and the padding of the block-linear storage do not matter.
vk_tex_bc_row0 / vk_tex_bc_row_check: row 0 of level 0 of a BC texture decoded on the CPU for a texel buffer binding, equal to row 0 of a whole-texture decode (of layer 0 / slice 0
for an array, a cube or a 3D texture).
The texel buffer rows' pure parts: vk_tex_row_kind (which targets have a row 0), vk_tex_row0_raw (row 0 read straight from block-linear storage, equal to row 0 of a whole deswizzle),
the channel mapping a texel buffer view cannot apply (vk_swz_plain, vk_swz_texels, vk_tex_swz_row0: R, G, B, A, ZERO, ONE into four-component texels of the format's component
type) and the depth formats' float views (vk_depth_float_fmt: D16 as R16_UNORM, D32F as R32_SFLOAT, D24 as R32_SFLOAT after the GPU conversion).
The same mapping on the GPU (shaders/swzrow.comp, its own text compiled as C: GLSL's uint is C's uint32_t): given vk_swz_codes's moves, it writes the bytes vk_swz_texels writes,
an 8-bit sRGB row's as linear halves through vk_srgb_halves's table (vkt_to_half: the nearest half). A 3D copy's downscale on the CPU (vk_tex_down_kind, vk_tex_down2's box filter,
vk_tex_down_level: a level deswizzled, decoded where it holds blocks, halved) against a reference of its own."""
import ctypes as C
import math
import random
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import csrc  # noqa: E402

ROOT = Path(__file__).resolve().parents[1]
DM = ROOT / 'nxnative/dm'

PRELUDE = r'''
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan_core.h>
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "nvn.h"
#include "nvn_deswizzle.h"
#include "nvn_bc.h"
'''


def cut():
    tex = csrc.read('nxnative/dm/android/gfx_vk_tex.c')
    start = csrc._find(tex, 'static unsigned layers_of(', 0, 'gfx_vk_tex.c')
    layers = tex[start:tex.index('\n', start) + 1]
    block = csrc.between(tex, '// ---- small textures read on the CPU', '// ---- end of the small-texture helpers ----', 'gfx_vk_tex.c')
    return PRELUDE + layers + block + shader_c()


def shader_c():
    """shaders/swzrow.comp after its push constants, as C: its buffer w, its push constants p and the invocation ids are globals here, and swzrow_run dispatches it as stage_swz
    does (64 a group, rows of groups past 65,535), one invocation after another (each writes its own words)"""
    src = (DM / 'android/shaders/swzrow.comp').read_text(encoding='utf-8')
    head = 'layout(push_constant) uniform P { uint n, src, dst, nc, cb, sel, one, lut; } p;\n'
    assert head in src, 'swzrow.comp push constants (gfx_vk_tex.c swz_pc)'
    return r'''
typedef uint32_t uint;
static struct { uint x, y; } gl_GlobalInvocationID, gl_NumWorkGroups;
static uint *w; static struct { uint n, src, dst, nc, cb, sel, one, lut; } p;
#define main swzrow_main
''' + src[src.index(head) + len(head):] + r'''
#undef main
void swzrow_run(uint32_t *words, uint32_t n, uint32_t src, uint32_t dst, uint32_t nc, uint32_t cb, uint32_t sel, uint32_t one, uint32_t lut) {
    w = words; p.n = n; p.src = src; p.dst = dst; p.nc = nc; p.cb = cb; p.sel = sel; p.one = one; p.lut = lut;
    uint32_t groups = (n + 63) / 64, gx = groups < 65535 ? groups : 65535, gy = (groups + gx - 1) / gx; gl_NumWorkGroups.x = gx; gl_NumWorkGroups.y = gy;
    for (uint32_t y = 0; y < gy; y++) for (uint32_t x = 0; x < gx * 64; x++) { gl_GlobalInvocationID.x = x; gl_GlobalInvocationID.y = y; swzrow_main(); }
}
'''


class Desc(C.Structure):
    _fields_ = [('target', C.c_int), ('format', C.c_int), ('flags', C.c_int), ('samples', C.c_int), ('width', C.c_uint32), ('height', C.c_uint32),
                ('depth', C.c_uint32), ('levels', C.c_uint32), ('stride', C.c_uint32), ('pkg_block_h', C.c_int)]


class Layout(C.Structure):
    _fields_ = [('size', C.c_uint64), ('layer_size', C.c_uint64), ('align', C.c_uint32), ('layers', C.c_uint32), ('bpb', C.c_uint32), ('tileH', C.c_uint), ('tileD', C.c_uint)]


# nvn.h: texture flags, targets
LINEAR, SPARSE = 0x10, 0x20
T_1D, T_2D, T_3D, T_1D_ARRAY, T_2D_ARRAY, T_2D_MS, T_2D_MS_ARRAY, T_RECT, T_CUBE, T_CUBE_ARRAY, T_BUFFER = 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10
# the Vulkan formats the helper takes (values of vulkan_core.h)
R8, RG8, RGBA8, R16U, R16F, RG16F, RGBA16F, R32F, RG32F, RGBA32F = 9, 16, 37, 70, 76, 83, 97, 100, 103, 109
RGBA8_SRGB, BC1 = 43, 131
R8_SNORM, R8_UINT, RGBA8_SNORM, RGBA8_UINT, RGBA8_SINT, BGRA8 = 10, 13, 38, 41, 42, 44
RGBA16_UNORM, RGBA16_SNORM, R32UI, RGBA32UI, A2B10G10R10, R5G6B5 = 91, 92, 98, 107, 64, 4
D16, X8_D24, D32F, S8, D24S8, D32FS8 = 124, 125, 126, 127, 129, 130
# VK_COMPONENT_SWIZZLE_*
IDN, ZERO, ONE, SR, SG, SB, SA = 0, 1, 2, 3, 4, 5, 6
# nvn formats
N_R8, N_RGBA8, N_R16F, N_R32F = 0x01, 0x25, 0x05, 0x0A
N_BC1_RGBA, N_BC1_SRGB, N_BC7, N_BC7_SRGB, N_BC4, N_BC5, N_BC6H_U = 0x42, 0x45, 0x4d, 0x4e, 0x49, 0x4b, 0x50


@unittest.skipUnless(shutil.which('cc'), 'a host C compiler is required')
class SmallTextures(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory()
        src = Path(cls.tmp.name) / 'small.c'
        src.write_text(cut())
        lib = Path(cls.tmp.name) / 'small.so'
        tex = DM / 'gfx/tex'
        subprocess.run(['cc', '-shared', '-fPIC', '-O1', '-Wall', '-Wextra', '-Wno-missing-field-initializers', '-Werror', '-Wno-unused-function', '-I', str(tex), '-I', str(DM / 'gfx/nvn'),
                        '-I', str(DM / 'gfx/nvn/include'), '-I', str(DM / 'third_party/vulkan-headers/include'),
                        str(src), str(tex / 'nvn_deswizzle.c'), str(tex / 'nvn_bc.c'), str(DM / 'gfx/nvn/nvn_tex.c'), '-lm', '-o', str(lib)],
                       check=True, capture_output=True, text=True)
        L = C.CDLL(str(lib))
        L.vk_tex_value_bits.argtypes = [C.POINTER(Desc), C.c_void_p, C.c_uint64, C.c_int, C.c_uint, C.POINTER(C.c_float)]
        L.vk_tex_value_bits.restype = C.c_int
        L.vk_tex_bc_row0.argtypes = [C.POINTER(Desc), C.c_void_p, C.c_uint64, C.c_void_p, C.c_size_t, C.POINTER(C.c_uint32), C.POINTER(C.c_int), C.POINTER(C.c_uint),
                                     C.POINTER(C.c_char_p)]
        L.vk_tex_bc_row0.restype = C.c_int
        L.vk_tex_bc_row_check.argtypes = [C.POINTER(Desc), C.POINTER(C.c_int), C.POINTER(C.c_uint), C.POINTER(C.c_char_p)]
        L.vk_tex_bc_row_check.restype = C.c_int
        L.nvn_swizzle.argtypes = [C.POINTER(Desc), C.c_uint, C.c_uint, C.c_void_p, C.c_size_t, C.c_void_p]
        L.nvn_swizzle.restype = C.c_int
        L.nvn_tex_layout.argtypes = [C.POINTER(Desc), C.POINTER(Layout)]
        L.nvn_bc_decode.argtypes = [C.c_int, C.c_uint, C.c_uint, C.c_uint, C.c_void_p, C.c_size_t, C.c_size_t, C.c_size_t, C.c_void_p, C.c_size_t, C.c_size_t, C.c_size_t]
        L.nvn_bc_decode.restype = C.c_int
        L.nvn_deswizzle.argtypes = [C.POINTER(Desc), C.c_uint, C.c_uint, C.c_void_p, C.c_void_p, C.c_size_t]
        L.nvn_deswizzle.restype = C.c_int
        L.vk_tex_row_kind.argtypes = [C.POINTER(Desc)]
        L.vk_tex_row_kind.restype = C.c_int
        L.vk_tex_row0_raw.argtypes = [C.POINTER(Desc), C.c_void_p, C.c_uint64, C.c_uint32, C.c_void_p, C.POINTER(C.c_char_p)]
        L.vk_tex_row0_raw.restype = C.c_int
        L.vk_swz_fmt.argtypes = [C.c_int, C.POINTER(C.c_int), C.POINTER(C.c_uint)]
        L.vk_swz_fmt.restype = C.c_int
        L.vk_swz_comps.argtypes = [C.c_int]
        L.vk_swz_comps.restype = C.c_int
        L.vk_swz_plain.argtypes = [C.POINTER(C.c_int), C.c_int]
        L.vk_swz_plain.restype = C.c_int
        L.vk_swz_texels.argtypes = [C.c_int, C.POINTER(C.c_int), C.c_void_p, C.c_uint32, C.c_void_p]
        L.vk_swz_texels.restype = C.c_int
        L.vk_tex_swz_row0.argtypes = [C.POINTER(Desc), C.c_void_p, C.c_uint64, C.c_int, C.c_uint, C.POINTER(C.c_int), C.c_void_p, C.c_size_t, C.POINTER(C.c_uint32), C.POINTER(C.c_int),
                                      C.POINTER(C.c_uint), C.POINTER(C.c_char_p)]
        L.vk_tex_swz_row0.restype = C.c_int
        L.vk_depth_float_fmt.argtypes = [C.c_int, C.POINTER(C.c_int), C.POINTER(C.c_uint), C.POINTER(C.c_int)]
        L.vk_depth_float_fmt.restype = C.c_int
        L.vk_swz_codes.argtypes = [C.c_int, C.POINTER(C.c_int), C.POINTER(C.c_uint), C.POINTER(C.c_uint), C.POINTER(C.c_uint32), C.POINTER(C.c_uint32)]
        L.vk_swz_codes.restype = C.c_int
        L.swzrow_run.argtypes = [C.POINTER(C.c_uint32)] + [C.c_uint32] * 8
        L.swzrow_run.restype = None
        L.vk_swz_srgb.argtypes = [C.c_int]; L.vk_swz_srgb.restype = C.c_int
        L.vkt_to_half.argtypes = [C.c_float]; L.vkt_to_half.restype = C.c_uint16
        L.vk_srgb_halves.argtypes = [C.POINTER(C.c_uint16)]; L.vk_srgb_halves.restype = None
        L.vk_tex_down_kind.argtypes = [C.c_int, C.POINTER(C.c_uint), C.POINTER(C.c_uint)]; L.vk_tex_down_kind.restype = C.c_int
        L.vk_tex_down2.argtypes = [C.c_void_p, C.POINTER(C.c_uint32), C.POINTER(C.c_uint32), C.c_int]; L.vk_tex_down2.restype = C.c_int
        L.vk_tex_down_level.argtypes = [C.POINTER(Desc), C.c_void_p, C.c_uint64, C.c_uint, C.c_uint, C.c_int, C.c_uint32, C.POINTER(C.c_void_p), C.POINTER(C.c_uint32),
                                        C.POINTER(C.c_uint32), C.POINTER(C.c_char_p)]
        L.vk_tex_down_level.restype = C.c_int
        cls.libc = C.CDLL(None); cls.libc.free.argtypes = [C.c_void_p]
        cls.L = L

    @classmethod
    def tearDownClass(cls):
        cls.tmp.cleanup()

    # ---- helpers ----
    def desc(self, target, fmt, w, h, depth=1, flags=0, samples=0):
        return Desc(target, fmt, flags, samples, w, h, depth, 1, 0, 0)

    def storage(self, d, layers):
        """Block-linear storage filled with 0xAB (so the padding is a known non-zero), each layer's level 0 written from a callback's linear rows"""
        lay = Layout(); self.L.nvn_tex_layout(C.byref(d), C.byref(lay))
        mem = (C.c_uint8 * lay.size)(*([0xAB] * lay.size))
        return mem, lay

    def put(self, d, mem, layer, linear, pitch):
        buf = (C.c_uint8 * len(linear)).from_buffer_copy(bytes(linear))
        self.assertEqual(self.L.nvn_swizzle(C.byref(d), 0, layer, buf, pitch, mem), 0)

    def value(self, d, mem, size, vk, bpb):
        out = C.c_float(-1)
        r = self.L.vk_tex_value_bits(C.byref(d), mem, size, vk, bpb, C.byref(out))
        return out.value if r else None

    def uniform(self, target, nvn, w, h, texel, vk, bpb, layers=1, depth=1):
        d = self.desc(target, nvn, w, h, depth)
        mem, lay = self.storage(d, layers)
        for ly in range(layers):
            self.put(d, mem, ly, texel * (w * h), w * bpb)
        return d, mem, lay

    # ---- one value ----
    def test_white_rgba8_8x8_is_one(self):
        d, mem, lay = self.uniform(T_2D, N_RGBA8, 8, 8, b'\xff\xff\xff\xff', RGBA8, 4)
        self.assertEqual(self.value(d, mem, lay.size, RGBA8, 4), 1.0)

    def test_a_texel_differing_in_its_first_component_is_refused(self):
        d = self.desc(T_2D, N_RGBA8, 8, 8)
        mem, lay = self.storage(d, 1)
        lin = bytearray(b'\xff\xff\xff\xff' * 64); lin[(5 * 8 + 3) * 4] = 0xfe
        self.put(d, mem, 0, lin, 32)
        self.assertIsNone(self.value(d, mem, lay.size, RGBA8, 4))

    def test_a_texel_differing_only_in_alpha_or_other_channels_is_still_uniform(self):
        d = self.desc(T_2D, N_RGBA8, 8, 8)
        mem, lay = self.storage(d, 1)
        lin = bytearray(b'\xff\xff\xff\xff' * 64); lin[(2 * 8 + 6) * 4 + 3] = 0; lin[(7 * 8 + 7) * 4 + 1] = 0; lin[(0 * 8 + 1) * 4 + 2] = 7
        self.put(d, mem, 0, lin, 32)
        self.assertEqual(self.value(d, mem, lay.size, RGBA8, 4), 1.0)

    def test_padding_bytes_do_not_matter(self):
        # a 3x3 RGBA8 texture: its block-linear storage is mostly padding (0xAB), which must not be read as texels
        d, mem, lay = self.uniform(T_2D, N_RGBA8, 3, 3, b'\x80\x01\x02\x03', RGBA8, 4)
        self.assertGreater(lay.size, 3 * 3 * 4)
        self.assertAlmostEqual(self.value(d, mem, lay.size, RGBA8, 4), 128 / 255, places=6)

    def test_cube_of_six_layers(self):
        d, mem, lay = self.uniform(T_CUBE, N_RGBA8, 1, 1, b'\x80\x80\x80\x80', RGBA8, 4, layers=6)
        self.assertAlmostEqual(self.value(d, mem, lay.size, RGBA8, 4), 128 / 255, places=6)
        # one face of the six differing refuses
        self.put(d, mem, 4, b'\x81\x80\x80\x80', 4)
        self.assertIsNone(self.value(d, mem, lay.size, RGBA8, 4))

    def test_cube_array_1x1x6(self):
        d, mem, lay = self.uniform(T_CUBE_ARRAY, N_RGBA8, 1, 1, b'\xff\x00\x00\x00', RGBA8, 4, layers=6, depth=6)
        self.assertEqual(self.value(d, mem, lay.size, RGBA8, 4), 1.0)

    def test_float_and_half_and_unorm16_values(self):
        d, mem, lay = self.uniform(T_2D, N_R32F, 4, 4, struct.pack('<f', 0.25), R32F, 4)
        self.assertEqual(self.value(d, mem, lay.size, R32F, 4), 0.25)
        d, mem, lay = self.uniform(T_2D, N_R16F, 4, 4, struct.pack('<e', 0.5), R16F, 2)
        self.assertEqual(self.value(d, mem, lay.size, R16F, 2), 0.5)
        d, mem, lay = self.uniform(T_2D, 0x06, 4, 4, struct.pack('<H', 65535), R16U, 2)   # R16 unorm
        self.assertEqual(self.value(d, mem, lay.size, R16U, 2), 1.0)
        d, mem, lay = self.uniform(T_2D, N_R8, 4, 4, b'\x00', R8, 1)
        self.assertEqual(self.value(d, mem, lay.size, R8, 1), 0.0)

    def test_clamped_and_nan(self):
        d, mem, lay = self.uniform(T_2D, N_R32F, 4, 4, struct.pack('<f', 7.5), R32F, 4)
        self.assertEqual(self.value(d, mem, lay.size, R32F, 4), 1.0)
        d, mem, lay = self.uniform(T_2D, N_R32F, 4, 4, struct.pack('<f', -3.0), R32F, 4)
        self.assertEqual(self.value(d, mem, lay.size, R32F, 4), 0.0)
        d, mem, lay = self.uniform(T_2D, N_R32F, 4, 4, struct.pack('<f', float('nan')), R32F, 4)
        self.assertIsNone(self.value(d, mem, lay.size, R32F, 4))

    def test_two_four_component_float_formats(self):
        d, mem, lay = self.uniform(T_2D, 0x16, 4, 4, struct.pack('<ff', 0.75, 9.0), RG32F, 8)
        self.assertEqual(self.value(d, mem, lay.size, RG32F, 8), 0.75)
        d, mem, lay = self.uniform(T_2D, 0x2E, 4, 4, struct.pack('<ffff', 0.5, 1, 2, 3), RGBA32F, 16)
        self.assertEqual(self.value(d, mem, lay.size, RGBA32F, 16), 0.5)
        d, mem, lay = self.uniform(T_2D, 0x29, 4, 4, struct.pack('<eeee', 0.5, 1, 2, 3), RGBA16F, 8)
        self.assertEqual(self.value(d, mem, lay.size, RGBA16F, 8), 0.5)
        d, mem, lay = self.uniform(T_2D, 0x11, 4, 4, struct.pack('<ee', 0.5, 1), RG16F, 4)
        self.assertEqual(self.value(d, mem, lay.size, RG16F, 4), 0.5)
        d, mem, lay = self.uniform(T_2D, 0x0D, 4, 4, b'\xff\x00', RG8, 2)
        self.assertEqual(self.value(d, mem, lay.size, RG8, 2), 1.0)

    def test_what_is_refused(self):
        d, mem, lay = self.uniform(T_2D, N_RGBA8, 8, 8, b'\xff\xff\xff\xff', RGBA8, 4)
        v = lambda **k: self.value(k.get('d', d), k.get('mem', mem), k.get('size', lay.size), k.get('vk', RGBA8), k.get('bpb', 4))
        self.assertEqual(v(), 1.0)
        self.assertIsNone(v(vk=BC1, bpb=8))                      # compressed
        self.assertIsNone(v(vk=RGBA8_SRGB))                      # not one of the accepted formats
        self.assertIsNone(v(vk=71))                              # R16_SNORM
        self.assertIsNone(v(bpb=8))                              # a texel size the format does not have
        self.assertIsNone(v(size=65537))                         # storage over 64 KB
        self.assertIsNone(v(size=lay.size - 1))                  # storage smaller than the layout
        self.assertIsNone(v(size=0))
        for flag in (LINEAR, SPARSE, 0x40):
            d2 = self.desc(T_2D, N_RGBA8, 8, 8, flags=flag)
            self.assertIsNone(v(d=d2), flag)
        self.assertIsNone(v(d=self.desc(T_2D, N_RGBA8, 8, 8, samples=4)))
        self.assertIsNone(v(d=self.desc(T_3D, N_RGBA8, 8, 8, depth=2)))
        self.assertEqual(self.L.vk_tex_value_bits(C.byref(d), None, lay.size, RGBA8, 4, C.byref(C.c_float())), 0)   # (no storage)

    def test_over_64k_storage_is_refused(self):
        d, mem, lay = self.uniform(T_2D, N_RGBA8, 160, 128, b'\xff\xff\xff\xff', RGBA8, 4)   # 80 KB of texels
        self.assertGreater(lay.size, 65536)
        self.assertIsNone(self.value(d, mem, lay.size, RGBA8, 4))

    # ---- block-compressed row 0 ----
    def bc_texture(self, nvn, w, h, blk, seed, first=None):
        d = self.desc(T_2D, nvn, w, h)
        mem, lay = self.storage(d, 1)
        bx, by = (w + 3) // 4, (h + 3) // 4
        rnd = random.Random(seed)
        blocks = bytearray()
        for i in range(bx * by):
            b = bytearray(rnd.getrandbits(8) for _ in range(blk))
            if nvn == N_BC7: b[0] = 0x40   # mode 6: a valid block whatever its other bits
            if nvn == N_BC1_RGBA: b[0:2] = struct.pack('<H', rnd.getrandbits(16) | 0x0800); b[2:4] = struct.pack('<H', rnd.getrandbits(16) & 0x07ff)   # (colour 0 > colour 1: four colours)
            blocks += b
        self.put(d, mem, 0, blocks, bx * blk)
        return d, mem, lay, bytes(blocks), bx * blk, by

    def full_decode(self, nvn, w, h, blocks, pitch, by, bpt):
        out = (C.c_uint8 * (w * h * bpt))()
        src = (C.c_uint8 * len(blocks)).from_buffer_copy(blocks)
        self.assertEqual(self.L.nvn_bc_decode(nvn, w, h, 1, src, len(blocks), pitch, pitch * by, out, len(out), w * bpt, w * h * bpt), 0)
        return bytes(out)

    def row0(self, d, mem, size, cap=65536):
        row = (C.c_uint8 * cap)(); n = C.c_uint32(); vk = C.c_int(); bpt = C.c_uint(); why = C.c_char_p()
        r = self.L.vk_tex_bc_row0(C.byref(d), mem, size, row, cap, C.byref(n), C.byref(vk), C.byref(bpt), C.byref(why))
        if not r: return None, why.value
        return (bytes(row[:n.value * bpt.value]), n.value, vk.value, bpt.value), None

    def test_bc1_row0_equals_a_whole_decode(self):
        for w, h in ((8, 8), (16, 8), (6, 5)):
            d, mem, lay, blocks, pitch, by = self.bc_texture(N_BC1_RGBA, w, h, 8, w * 31 + h)
            got, why = self.row0(d, mem, lay.size)
            self.assertIsNone(why)
            row, n, vk, bpt = got
            self.assertEqual((n, vk, bpt), (w, RGBA8, 4))
            self.assertEqual(row, self.full_decode(N_BC1_RGBA, w, h, blocks, pitch, by, 4)[:w * 4])

    def test_bc7_row0_equals_a_whole_decode(self):
        d, mem, lay, blocks, pitch, by = self.bc_texture(N_BC7, 8, 8, 16, 7)
        got, why = self.row0(d, mem, lay.size)
        self.assertIsNone(why)
        row, n, vk, bpt = got
        self.assertEqual((n, vk, bpt), (8, RGBA8, 4))
        full = self.full_decode(N_BC7, 8, 8, blocks, pitch, by, 4)
        self.assertEqual(row, full[:32])
        self.assertTrue(any(full[:32]))   # (a row of real texels, not zeros)

    def test_bc4_bc5_and_bc6h_formats(self):
        for nvn, blk, vk, bpt in ((N_BC4, 8, R8, 1), (N_BC5, 16, RG8, 2), (N_BC6H_U, 16, RGBA16F, 8)):
            d, mem, lay, blocks, pitch, by = self.bc_texture(nvn, 8, 8, blk, nvn)
            got, why = self.row0(d, mem, lay.size)
            self.assertIsNone(why, nvn)
            row, n, gvk, gbpt = got
            self.assertEqual((n, gvk, gbpt), (8, vk, bpt), nvn)
            self.assertEqual(row, self.full_decode(nvn, 8, 8, blocks, pitch, by, bpt)[:8 * bpt], nvn)

    def test_row_is_capped_at_what_the_buffer_holds(self):
        d, mem, lay, blocks, pitch, by = self.bc_texture(N_BC1_RGBA, 16, 8, 8, 3)
        got, why = self.row0(d, mem, lay.size, cap=40)   # 10 RGBA8 texels
        self.assertIsNone(why)
        self.assertEqual(got[1], 10)
        self.assertEqual(got[0], self.full_decode(N_BC1_RGBA, 16, 8, blocks, pitch, by, 4)[:40])

    def test_large_bc_row0_reads_only_its_first_block_row(self):
        # textures whose level 0 is over 4 MB (RotK8 Remake's 4096x2048 BC3 one: 8 MB), from random block-linear storage: the row read straight from storage, block by block, equals
        # the first texel row of a decode of the first block row of a whole deswizzle; an sRGB one's bytes are the same (its texels RGBA8 sRGB); a row wider than the buffer is capped
        for nvn, blk, w, h, vk in ((N_BC1_RGBA, 8, 4096, 4096, RGBA8), (0x44, 16, 4096, 2048, RGBA8), (0x48, 16, 4096, 2048, RGBA8_SRGB), (N_BC7, 16, 8192, 1024, RGBA8),
                                   (N_BC4, 8, 2048, 8192, R8)):
            with self.subTest(nvn=hex(nvn), w=w, h=h):
                d = self.desc(T_2D, nvn, w, h); lay = Layout(); self.L.nvn_tex_layout(C.byref(d), C.byref(lay))
                self.assertGreater(lay.size, 4 << 20)
                mem = (C.c_uint8 * lay.size).from_buffer_copy(random.Random(nvn + w).randbytes(lay.size))
                pitch = (w // 4) * blk; full = (C.c_uint8 * (pitch * (h // 4)))()
                self.assertEqual(self.L.nvn_deswizzle(C.byref(d), 0, 0, mem, full, pitch), 0)
                bpt = 1 if vk == R8 else 4
                want = self.full_decode(nvn, w, 4, bytes(full[:pitch]), pitch, 1, bpt)[:w * bpt]
                got, why = self.row0(d, mem, lay.size)
                self.assertIsNone(why)
                self.assertEqual(got[1:], (w, vk, bpt)); self.assertEqual(got[0], want); self.assertTrue(any(want))
                if nvn == 0x44:   # (capped: 1000 texels of the 4096, from the first 250 blocks)
                    got, why = self.row0(d, mem, lay.size, cap=4000); self.assertEqual((got[0], got[1]), (want[:4000], 1000))
                    got, why = self.row0(d, mem, lay.size - 1); self.assertIsNone(got); self.assertIn('smaller', why.decode())

    def test_bc_refusals(self):
        for nvn, text in ((0x79, 'not a BC one'), (N_RGBA8, 'not a BC one')):
            d = self.desc(T_2D, nvn, 8, 8)
            mem = (C.c_uint8 * 4096)(); got, why = self.row0(d, mem, 4096)
            self.assertIsNone(got); self.assertIn(text, why.decode())
        d, mem, lay, blocks, pitch, by = self.bc_texture(N_BC1_RGBA, 8, 8, 8, 5)
        self.assertIsNotNone(self.row0(d, mem, lay.size)[0])
        for name, d2 in (('linear', self.desc(T_2D, N_BC1_RGBA, 8, 8, flags=LINEAR)), ('sparse', self.desc(T_2D, N_BC1_RGBA, 8, 8, flags=SPARSE)),
                         ('multisampled', self.desc(T_2D, N_BC1_RGBA, 8, 8, samples=4)), ('3D', self.desc(T_3D, N_BC1_RGBA, 8, 8, depth=4)),
                         ('array', self.desc(T_2D_ARRAY, N_BC1_RGBA, 8, 8, depth=2)), ('cube', self.desc(T_CUBE, N_BC1_RGBA, 8, 8))):
            got, why = self.row0(d2, mem, lay.size)
            self.assertIsNone(got, name)
        got, why = self.row0(d, mem, lay.size - 1)   # storage smaller than its layout
        self.assertIsNone(got); self.assertIn('smaller', why.decode())
        # (a level 0 over 4 MB is read now: test_large_bc_row0_reads_only_its_first_block_row)

    def test_row_check_formats(self):
        for nvn, vk, bpt in ((0x41, RGBA8, 4), (0x42, RGBA8, 4), (0x43, RGBA8, 4), (0x44, RGBA8, 4), (0x49, R8, 1), (0x4b, RG8, 2), (0x4d, RGBA8, 4), (0x4f, RGBA16F, 8), (0x50, RGBA16F, 8),
                             (0x45, RGBA8_SRGB, 4), (0x46, RGBA8_SRGB, 4), (0x47, RGBA8_SRGB, 4), (0x48, RGBA8_SRGB, 4), (0x4e, RGBA8_SRGB, 4)):   # (sRGB: its bytes, which the caller decodes)
            vkf = C.c_int(); b = C.c_uint(); why = C.c_char_p()
            self.assertEqual(self.L.vk_tex_bc_row_check(C.byref(self.desc(T_2D, nvn, 8, 8)), C.byref(vkf), C.byref(b), C.byref(why)), 1, nvn)
            self.assertEqual((vkf.value, b.value), (vk, bpt), nvn)


    # ---- texel buffer rows: kinds, raw rows, channel mappings, depth formats ----
    def random_storage(self, d, seed):
        """Block-linear storage of random bytes (every texel, and the padding, random): what nvn_deswizzle makes of it is the truth"""
        lay = Layout(); self.L.nvn_tex_layout(C.byref(d), C.byref(lay))
        rnd = random.Random(seed)
        return (C.c_uint8 * lay.size)(*(rnd.getrandbits(8) for _ in range(lay.size))), lay

    def deswizzled(self, d, layer, pitch, rows, slices=1):
        out = (C.c_uint8 * (pitch * rows * slices))()
        self.assertEqual(self.L.nvn_deswizzle(C.byref(d), 0, layer, C.cast(self._mem, C.c_void_p), out, pitch), 0)
        return bytes(out)

    def raw_row(self, d, mem, size, n):
        out = (C.c_uint8 * max(1, n * 16))(); why = C.c_char_p()
        r = self.L.vk_tex_row0_raw(C.byref(d), mem, size, n, out, C.byref(why))
        return (bytes(out), None) if r else (None, why.value.decode())

    def test_row_kind_takes_every_target_with_a_row(self):
        for target in (T_1D, T_2D, T_3D, T_1D_ARRAY, T_2D_ARRAY, T_RECT, T_CUBE, T_CUBE_ARRAY):
            self.assertEqual(self.L.vk_tex_row_kind(C.byref(self.desc(target, N_RGBA8, 8, 8))), 1, target)
        for target in (T_2D_MS, T_2D_MS_ARRAY, T_BUFFER, 11):
            self.assertEqual(self.L.vk_tex_row_kind(C.byref(self.desc(target, N_RGBA8, 8, 8))), 0, target)
        self.assertEqual(self.L.vk_tex_row_kind(C.byref(self.desc(T_2D, N_RGBA8, 8, 8, samples=4))), 0)
        self.assertEqual(self.L.vk_tex_row_kind(C.byref(self.desc(T_2D, N_RGBA8, 8, 8, samples=1))), 1)

    def test_raw_row0_equals_row0_of_a_whole_deswizzle(self):
        # (target, nvn format, width, height, depth, bytes a texel): rows across several GOB columns, layer 0 of arrays and cubes, slice 0 of a 3D texture, 1D rows
        cases = ((T_2D, N_RGBA8, 100, 37, 1, 4), (T_2D, N_R8, 300, 5, 1, 1), (T_2D, 0x2E, 50, 9, 1, 16), (T_2D, 0x29, 3, 3, 1, 8), (T_3D, N_RGBA8, 20, 12, 7, 4),
                 (T_3D, N_R32F, 70, 40, 3, 4), (T_2D_ARRAY, 0x29, 33, 17, 3, 8), (T_CUBE, N_RGBA8, 16, 16, 1, 4), (T_CUBE_ARRAY, N_RGBA8, 8, 8, 12, 4), (T_1D, N_RGBA8, 700, 1, 1, 4),
                 (T_1D_ARRAY, N_R32F, 90, 4, 1, 4), (T_RECT, N_RGBA8, 24, 24, 1, 4))
        for i, (target, nvn, w, h, depth, bpb) in enumerate(cases):
            with self.subTest(target=target, nvn=hex(nvn), w=w, h=h):
                d = self.desc(target, nvn, w, h, depth)
                mem, lay = self.random_storage(d, 100 + i); self._mem = mem
                rows = 1 if target in (T_1D, T_1D_ARRAY) else h
                truth = self.deswizzled(d, 0, w * bpb, rows, depth if target == T_3D else 1)[:w * bpb]
                got, why = self.raw_row(d, mem, lay.size, w)
                self.assertIsNone(why)
                self.assertEqual(got[:w * bpb], truth)
                if w * bpb > 64: self.assertNotEqual(bytes(mem[:w * bpb]), truth)   # (the storage's first bytes are not the row: GOB order)
        # a shorter read: the first texels
        d = self.desc(T_2D, N_RGBA8, 100, 37); mem, lay = self.random_storage(d, 7); self._mem = mem
        got, why = self.raw_row(d, mem, lay.size, 3); self.assertEqual(got[:12], self.deswizzled(d, 0, 400, 37)[:12])

    def test_raw_row0_refusals(self):
        d = self.desc(T_2D, N_RGBA8, 16, 16); mem, lay = self.random_storage(d, 1)
        for flag in (LINEAR, SPARSE, 0x40):
            got, why = self.raw_row(self.desc(T_2D, N_RGBA8, 16, 16, flags=flag), mem, lay.size, 16)
            self.assertIsNone(got); self.assertIn('linear or sparse', why)
        got, why = self.raw_row(d, mem, lay.size - 1, 16); self.assertIn('smaller', why)
        got, why = self.raw_row(d, mem, lay.size, 17); self.assertIn('row is shorter', why)          # (past the row)
        got, why = self.raw_row(self.desc(T_2D, N_RGBA8, 16, 16, samples=4), mem, lay.size, 16); self.assertIn('refused', why)
        got, why = self.raw_row(self.desc(T_2D, N_BC1_RGBA, 16, 16), mem, lay.size, 4); self.assertIsNone(got); self.assertIn('block-compressed', why)   # (blocks of 4x4: no texels of a row)
        self.assertEqual(self.L.vk_tex_row0_raw(C.byref(d), None, lay.size, 4, (C.c_uint8 * 64)(), C.byref(C.c_char_p())), 0)

    def plain(self, sw, n):
        return self.L.vk_swz_plain((C.c_int * 4)(*sw), n)

    def test_swizzle_plain_once_missing_components_are_filled(self):
        self.assertEqual(self.plain((IDN, IDN, IDN, IDN), 4), 1)
        self.assertEqual(self.plain((SR, SG, SB, SA), 4), 1)
        self.assertEqual(self.plain((SB, SG, SR, SA), 4), 0)
        self.assertEqual(self.plain((SR, SG, SB, ONE), 4), 0)     # RGBX over RGBA8 texels: alpha moves
        self.assertEqual(self.plain((SR, ZERO, ZERO, ONE), 1), 1)  # an R format reads (r, 0, 0, 1) anyway
        self.assertEqual(self.plain((SR, SG, SB, SA), 1), 1)       # its missing G, B, A read 0, 0, 1
        self.assertEqual(self.plain((SR, IDN, IDN, IDN), 1), 1)
        self.assertEqual(self.plain((SR, SR, SR, SR), 1), 0)
        self.assertEqual(self.plain((SR, ZERO, ZERO, ZERO), 1), 0)
        self.assertEqual(self.plain((ONE, ZERO, ZERO, ONE), 1), 0)
        self.assertEqual(self.plain((SR, SG, ZERO, ONE), 2), 1)
        self.assertEqual(self.plain((SG, SR, ZERO, ONE), 2), 0)
        self.assertEqual(self.L.vk_swz_comps(R8), 1); self.assertEqual(self.L.vk_swz_comps(RG8), 2); self.assertEqual(self.L.vk_swz_comps(RGBA8), 4)
        self.assertEqual(self.L.vk_swz_comps(R32F), 1); self.assertEqual(self.L.vk_swz_comps(BGRA8), 4); self.assertEqual(self.L.vk_swz_comps(A2B10G10R10), 4)   # (unknown: every channel counts)

    def mapped(self, vk, sw, src, n):
        vkf, bpt = C.c_int(), C.c_uint()
        self.assertEqual(self.L.vk_swz_fmt(vk, C.byref(vkf), C.byref(bpt)), 1)
        out = (C.c_uint8 * (n * bpt.value))(); inb = (C.c_uint8 * len(src)).from_buffer_copy(src)
        self.assertEqual(self.L.vk_swz_texels(vk, (C.c_int * 4)(*sw), inb, n, out), 1)
        return bytes(out), vkf.value, bpt.value

    def test_swizzle_applied_per_texel(self):
        self.assertEqual(self.mapped(RGBA8, (SB, SG, SR, SA), b'\x01\x02\x03\x04\x05\x06\x07\x08', 2), (b'\x03\x02\x01\x04\x07\x06\x05\x08', RGBA8, 4))
        self.assertEqual(self.mapped(RGBA8, (SR, SR, SR, ONE), b'\x10\x20\x30\x40', 1)[0], b'\x10\x10\x10\xff')
        self.assertEqual(self.mapped(RGBA8, (ZERO, ONE, IDN, IDN), b'\x10\x20\x30\x40', 1)[0], b'\x00\xff\x30\x40')
        self.assertEqual(self.mapped(R8, (SR, SR, SR, SR), b'\x11\x22', 2), (b'\x11\x11\x11\x11\x22\x22\x22\x22', RGBA8, 4))   # (a one-component format: four-component texels)
        self.assertEqual(self.mapped(R8, (ZERO, SG, SR, SA), b'\x7e', 1)[0], b'\x00\x00\x7e\xff')                            # (G missing: 0, A missing: one)
        self.assertEqual(self.mapped(R8_SNORM, (ONE, SR, ZERO, ONE), b'\x80', 1), (b'\x7f\x80\x00\x7f', RGBA8_SNORM, 4))
        self.assertEqual(self.mapped(R8_UINT, (ONE, SR, SA, ZERO), b'\xc8', 1), (b'\x01\xc8\x01\x00', RGBA8_UINT, 4))
        half = struct.pack('<eeee', 0.25, 0.5, 0.75, -2.0)
        got, vkf, bpt = self.mapped(RGBA16F, (SA, ONE, ZERO, SR), half, 1)
        self.assertEqual((struct.unpack('<eeee', got), vkf, bpt), ((-2.0, 1.0, 0.0, 0.25), RGBA16F, 8))
        got, vkf, bpt = self.mapped(R32F, (SR, SG, ONE, ZERO), struct.pack('<f', 0.375), 1)
        self.assertEqual((struct.unpack('<ffff', got), vkf, bpt), ((0.375, 0.0, 1.0, 0.0), RGBA32F, 16))
        got, vkf, bpt = self.mapped(RGBA32F, (SG, SB, SA, SR), struct.pack('<ffff', 1, 2, 3, 4), 1)
        self.assertEqual(struct.unpack('<ffff', got), (2.0, 3.0, 4.0, 1.0))
        self.assertEqual(struct.unpack('<HHHH', self.mapped(R16U, (ONE, SR, ZERO, SA), struct.pack('<H', 0x1234), 1)[0]), (0xffff, 0x1234, 0, 0xffff))
        self.assertEqual(self.mapped(R16U, (SR,) * 4, b'\x00\x00', 1)[1:], (RGBA16_UNORM, 8))
        self.assertEqual(struct.unpack('<IIII', self.mapped(R32UI, (ONE, SR, ZERO, ONE), struct.pack('<I', 0xdeadbeef), 1)[0]), (1, 0xdeadbeef, 0, 1))
        vkf, bpt = C.c_int(), C.c_uint()
        # BGRA8: its channels where they sit (B, G, R, A in memory), written R, G, B, A in RGBA8
        self.assertEqual(self.mapped(BGRA8, (SR, SG, SB, SA), b'\x01\x02\x03\x04', 1), (b'\x03\x02\x01\x04', RGBA8, 4))
        self.assertEqual(self.mapped(BGRA8, (SB, SB, SR, ONE), b'\x01\x02\x03\x04', 1)[0], b'\x01\x01\x03\xff')
        for vk in (A2B10G10R10, R5G6B5, BC1, D16, D32F):   # (packed, compressed and depth formats are not mapped; sRGB ones into linear halves: test_srgb_rows_are_linear_halves)
            self.assertEqual(self.L.vk_swz_fmt(vk, C.byref(vkf), C.byref(bpt)), 0, vk)
            self.assertEqual(self.L.vk_swz_texels(vk, (C.c_int * 4)(SR, SG, SB, SA), (C.c_uint8 * 16)(), 1, (C.c_uint8 * 64)()), 0, vk)

    def swz_row(self, d, mem, size, vk, bpb, sw, cap=65536):
        row = (C.c_uint8 * cap)(); n = C.c_uint32(); vkf = C.c_int(); bpt = C.c_uint(); why = C.c_char_p()
        r = self.L.vk_tex_swz_row0(C.byref(d), mem, size, vk, bpb, (C.c_int * 4)(*sw), row, cap, C.byref(n), C.byref(vkf), C.byref(bpt), C.byref(why))
        if not r: return None, why.value.decode()
        return (bytes(row[:n.value * bpt.value]), n.value, vkf.value, bpt.value), None

    def test_swizzled_row0_from_guest_storage(self):
        # the game's case: a 4x4 RGBA8 texture with a mapping, its row 0 read from its block-linear storage and mapped
        d = self.desc(T_2D, N_RGBA8, 4, 4); mem, lay = self.storage(d, 1)
        lin = bytes(range(64)); self.put(d, mem, 0, lin, 16)
        got, why = self.swz_row(d, mem, lay.size, RGBA8, 4, (SB, SG, SR, ONE))
        self.assertIsNone(why)
        row, n, vkf, bpt = got
        self.assertEqual((n, vkf, bpt), (4, RGBA8, 4))
        self.assertEqual(row, b''.join(bytes((lin[4 * x + 2], lin[4 * x + 1], lin[4 * x], 0xff)) for x in range(4)))
        # an R8 texture under (R, R, R, R): RGBA8 texels; capped at what the buffer holds
        d = self.desc(T_2D, N_R8, 300, 5); mem, lay = self.random_storage(d, 3); self._mem = mem
        truth = self.deswizzled(d, 0, 300, 5)[:300]
        got, why = self.swz_row(d, mem, lay.size, R8, 1, (SR, SR, SR, SR))
        self.assertEqual(got[1:], (300, RGBA8, 4)); self.assertEqual(got[0], b''.join(bytes((v, v, v, v)) for v in truth))
        got, why = self.swz_row(d, mem, lay.size, R8, 1, (SR, SR, SR, SR), cap=64)
        self.assertEqual(got[1], 16); self.assertEqual(got[0], b''.join(bytes((v, v, v, v)) for v in truth[:16]))
        # a 3D texture's slice 0 and a cube's face 0 (case 2 and case 1 together)
        for target, depth in ((T_3D, 4), (T_CUBE, 1)):
            d = self.desc(target, 0x29, 8, 8, depth); mem, lay = self.random_storage(d, target); self._mem = mem
            truth = self.deswizzled(d, 0, 64, 8, depth if target == T_3D else 1)[:64]
            got, why = self.swz_row(d, mem, lay.size, RGBA16F, 8, (SA, SB, SG, SR))
            self.assertIsNone(why, target)
            self.assertEqual(got[0], b''.join(truth[8 * x + 6:8 * x + 8] + truth[8 * x + 4:8 * x + 6] + truth[8 * x + 2:8 * x + 4] + truth[8 * x:8 * x + 2] for x in range(8)), target)
        # a view of another format of the same texel size reads the storage's bytes in it (R32F over RGBA8), mapped into RGBA32F
        d = self.desc(T_2D, N_RGBA8, 4, 4); mem, lay = self.storage(d, 1); self.put(d, mem, 0, struct.pack('<16f', *range(16)), 16)
        got, why = self.swz_row(d, mem, lay.size, R32F, 4, (SR, SR, ZERO, ONE))
        self.assertEqual(struct.unpack('<16f', got[0]), (0, 0, 0, 1, 1, 1, 0, 1, 2, 2, 0, 1, 3, 3, 0, 1))

    def test_swizzled_row0_refusals(self):
        d = self.desc(T_2D, N_RGBA8, 4, 4); mem, lay = self.storage(d, 1)
        sw = (SB, SG, SR, SA)
        self.assertEqual(self.swz_row(d, mem, lay.size, RGBA8_SRGB, 4, sw)[0][1:], (4, RGBA16F, 8))   # (an sRGB view: mapped into linear halves)
        self.assertIn('channels the CPU maps', self.swz_row(d, mem, lay.size, A2B10G10R10, 4, sw)[1])
        self.assertIn('channels the CPU maps', self.swz_row(d, mem, lay.size, RGBA8, 8, sw)[1])   # (not the format's texel size)
        self.assertIn('linear or sparse', self.swz_row(self.desc(T_2D, N_RGBA8, 4, 4, flags=LINEAR), mem, lay.size, RGBA8, 4, sw)[1])
        self.assertIn('linear or sparse', self.swz_row(self.desc(T_2D, N_RGBA8, 4, 4, flags=SPARSE), mem, lay.size, RGBA8, 4, sw)[1])
        self.assertIn('smaller', self.swz_row(d, mem, lay.size - 1, RGBA8, 4, sw)[1])
        self.assertIn('multisampled', self.swz_row(self.desc(T_2D, N_RGBA8, 4, 4, samples=4), mem, lay.size, RGBA8, 4, sw)[1])
        self.assertIn('multisampled', self.swz_row(self.desc(T_BUFFER, N_RGBA8, 4, 1), mem, lay.size, RGBA8, 4, sw)[1])
        self.assertIn('does not fit', self.swz_row(d, mem, lay.size, RGBA8, 4, sw, cap=3)[1])
        self.assertIn('no storage', self.swz_row(d, None, lay.size, RGBA8, 4, sw)[1])

    def codes(self, vk, sw):
        nc, cb, one, codes = C.c_uint(), C.c_uint(), C.c_uint32(), C.c_uint32()
        if not self.L.vk_swz_codes(vk, (C.c_int * 4)(*sw), C.byref(nc), C.byref(cb), C.byref(one), C.byref(codes)): return None
        return nc.value, cb.value, one.value, codes.value

    def test_mapping_codes(self):
        # 4 bits a component of the mapped texel: 0 to 3 the texel's component at that place in memory, 4 zero, 5 one; BGRA8's R, G, B where it keeps them
        def k(*c): return c[0] | c[1] << 4 | c[2] << 8 | c[3] << 12
        self.assertEqual(self.codes(RGBA8, (SB, SG, SR, ONE)), (4, 1, 0xff, k(2, 1, 0, 5)))
        self.assertEqual(self.codes(RGBA8, (IDN, IDN, IDN, IDN)), (4, 1, 0xff, k(0, 1, 2, 3)))
        self.assertEqual(self.codes(BGRA8, (SR, SG, SB, SA)), (4, 1, 0xff, k(2, 1, 0, 3)))
        self.assertEqual(self.codes(R8, (SR, SG, SB, SA)), (1, 1, 0xff, k(0, 4, 4, 5)))   # (G, B missing: zero; A missing: one)
        self.assertEqual(self.codes(RG16F, (IDN, IDN, IDN, IDN)), (2, 2, 0x3c00, k(0, 1, 4, 5)))
        self.assertEqual(self.codes(R32UI, (ZERO, ONE, SR, SR)), (1, 4, 1, k(4, 5, 0, 0)))
        for vk in (A2B10G10R10, R5G6B5, BC1, D16, D32F):
            self.assertIsNone(self.codes(vk, (SR, SG, SB, SA)), vk)
        self.assertEqual(self.codes(RGBA8_SRGB, (SB, SG, SR, ONE)), (4, 1, 0x3c00, k(2, 1, 0, 5)))   # (its bytes moved as RGBA8's, written as halves: ONE half 1.0)

    def test_gpu_mapping_shader_writes_what_the_cpu_writes(self):
        # every format the CPU maps (vk_swz_fmt), mappings of IDENTITY, ZERO, ONE, R, G, B, A: the row as an image copy leaves it (n texels of nc x cb bytes from word 0), mapped by
        # swzrow.comp after it (from the next 16 bytes), equals vk_swz_texels's row, and nothing else in the buffer moves
        rng = random.Random(1729); mapped = []
        vkf, bpt = C.c_int(), C.c_uint()
        for vk in range(1, 185):
            if self.L.vk_swz_fmt(vk, C.byref(vkf), C.byref(bpt)): mapped.append(vk)
        self.assertEqual(len(mapped), 39)   # (of 1, 2 and 4 components: 8-bit UNORM, SNORM, UINT and SINT, 16-bit those and float, 32-bit UINT, SINT and float; BGRA8; RGBA8 and BGRA8 sRGB)
        lut = (C.c_uint16 * 512)(); self.L.vk_srgb_halves(lut)
        sels = (IDN, ZERO, ONE, SR, SG, SB, SA)
        for vk in mapped:
            maps = [(SB, SG, SR, ONE), (SR, SR, SR, SR), (SA, SB, SG, SR), (ZERO, ONE, IDN, IDN)] + [tuple(rng.choice(sels) for _ in range(4)) for _ in range(40)]
            nc, cb, one, codes = self.codes(vk, (SR, SG, SB, SA))
            for n in (1, 70):
                src = bytes(rng.randrange(256) for _ in range(n * nc * cb))
                for sw in maps:
                    with self.subTest(vk=vk, sw=sw, n=n):
                        nc, cb, one, codes = self.codes(vk, sw); srgb = self.L.vk_swz_srgb(vk)
                        inb = (n * nc * cb + 15) // 16 * 16; out = n * 4 * (2 if srgb else cb); lt = inb + (out + 15) // 16 * 16   # (as stage_swz lays them out)
                        nw = (lt + (1024 if srgb else 0)) // 4 + 8
                        words = (C.c_uint32 * nw)(*([0xdeadbeef] * nw))
                        C.memmove(words, src, len(src))
                        if srgb: C.memmove(C.byref(words, lt), lut, 1024)
                        before = bytes(words)
                        self.L.swzrow_run(words, n, 0, inb // 4, nc, cb, codes, one, lt // 4 if srgb else 0)
                        after = bytes(words)
                        want = (C.c_uint8 * out)(); inp = (C.c_uint8 * len(src)).from_buffer_copy(src)
                        self.assertEqual(self.L.vk_swz_texels(vk, (C.c_int * 4)(*sw), inp, n, want), 1)
                        self.assertEqual(after[inb:inb + out], bytes(want))
                        self.assertEqual(after[:inb], before[:inb])                 # (the row it read)
                        self.assertEqual(after[inb + out:], before[inb + out:])     # (past the mapped texels)

    def test_half_conversion_rounds_to_nearest_even(self):
        rng = random.Random(7)
        vals = [0.0, -0.0, 1.0, 0.5, 65504.0, 65519.0, 65520.0, 1e9, -1e9, 6.1035156e-05, 6.0e-05, 5.96e-08, 2.98e-08, 1e-10, 0.333333, -2.5, float('inf'), float('-inf')]
        vals += [rng.uniform(-70000, 70000) for _ in range(500)] + [rng.uniform(-1, 1) * 10 ** rng.uniform(-9, 0) for _ in range(500)]
        for v in vals:
            f = struct.unpack('<f', struct.pack('<f', v))[0]   # (its float, as C has it)
            try: want = struct.unpack('<H', struct.pack('<e', f))[0]
            except OverflowError: want = 0xfc00 if f < 0 else 0x7c00
            self.assertEqual(self.L.vkt_to_half(f), want, f)
        self.assertEqual(self.L.vkt_to_half(float('nan')) & 0x7c00, 0x7c00)

    def test_srgb_rows_are_linear_halves(self):
        lut = (C.c_uint16 * 512)(); self.L.vk_srgb_halves(lut)
        for k in range(256):
            c = k / 255; lin = c / 12.92 if c <= 0.04045 else ((c + 0.055) / 1.055) ** 2.4
            self.assertEqual(lut[k], struct.unpack('<H', struct.pack('<e', struct.unpack('<f', struct.pack('<f', lin))[0]))[0], k)
            self.assertEqual(lut[256 + k], struct.unpack('<H', struct.pack('<e', struct.unpack('<f', struct.pack('<f', c))[0]))[0], k)
        self.assertEqual((lut[0], lut[255], lut[256], lut[511]), (0, 0x3c00, 0, 0x3c00))
        RGBA8S, BGRA8S, RGBA16F_ = 43, 50, 97
        vkf, bpt = C.c_int(), C.c_uint()
        for vk in (RGBA8S, BGRA8S):
            self.assertEqual(self.L.vk_swz_fmt(vk, C.byref(vkf), C.byref(bpt)), 1); self.assertEqual((vkf.value, bpt.value), (RGBA16F_, 8)); self.assertEqual(self.L.vk_swz_srgb(vk), 1)
        self.assertEqual(self.L.vk_swz_srgb(RGBA8), 0)
        # RGBA8 sRGB under (B, G, R, ONE): R, G, B decoded, the mapping applied after, ONE half 1.0; alpha is not decoded
        src = bytes((10, 128, 250, 77, 0, 255, 1, 200))
        got = self.mapped(RGBA8S, (SB, SG, SR, ONE), src, 2)[0]
        self.assertEqual(struct.unpack('<8H', got), (lut[250], lut[128], lut[10], 0x3c00, lut[1], lut[255], lut[0], 0x3c00))
        got = self.mapped(RGBA8S, (SA, ZERO, IDN, SR), src, 1)[0]
        self.assertEqual(struct.unpack('<4H', got), (lut[256 + 77], 0, lut[250], lut[10]))
        got = self.mapped(BGRA8S, (SR, SG, SB, SA), src[:4], 1)[0]   # (BGRA: R is its third byte)
        self.assertEqual(struct.unpack('<4H', got), (lut[250], lut[128], lut[10], lut[256 + 77]))

    def test_down_kinds(self):
        n, cb = C.c_uint(), C.c_uint()
        RGBA8S, BGRA8S, RG16U, RG32F_, RGBA16U = 43, 50, 77, 103, 91
        for vk, want in ((R8, (1, 1, 1)), (RG8, (1, 2, 1)), (RGBA8, (1, 4, 1)), (BGRA8, (1, 4, 1)), (RGBA8S, (2, 4, 1)), (BGRA8S, (2, 4, 1)), (R8_SNORM, (3, 1, 1)), (RGBA8_SNORM, (3, 4, 1)),
                         (R16U, (4, 1, 2)), (RGBA16U, (4, 4, 2)), (R16F, (5, 1, 2)), (RGBA16F, (5, 4, 2)), (R32F, (6, 1, 4)), (RG32F_, (6, 2, 4)), (RGBA32F, (6, 4, 4))):
            k = self.L.vk_tex_down_kind(vk, C.byref(n), C.byref(cb)); self.assertEqual((k, n.value, cb.value), want, vk)
        for vk in (RGBA8_UINT, RGBA8_SINT, R32UI, A2B10G10R10, R5G6B5, BC1, D16, D32F, 0):
            self.assertEqual(self.L.vk_tex_down_kind(vk, C.byref(n), C.byref(cb)), 0, vk)

    @staticmethod
    def box(px, w, h, n, get, put):
        """the reference box filter: (x, y) the average of (2x, 2y) .. (2x + 1, 2y + 1), the last column / row repeated (get: texel component -> value; put: list of values -> bytes)"""
        dw, dh = max(1, w // 2), max(1, h // 2); out = b''
        for y in range(dh):
            for x in range(dw):
                x0 = min(2 * x, w - 1); x1 = min(x0 + 1, w - 1); y0 = min(2 * y, h - 1); y1 = min(y0 + 1, h - 1)
                out += put([[get(px, (yy * w + xx), c) for (xx, yy) in ((x0, y0), (x1, y0), (x0, y1), (x1, y1))] for c in range(n)])
        return out, dw, dh

    def down2(self, vk, px, w, h):
        buf = (C.c_uint8 * len(px)).from_buffer_copy(px); W, H = C.c_uint32(w), C.c_uint32(h)
        self.assertEqual(self.L.vk_tex_down2(buf, C.byref(W), C.byref(H), vk), 1)
        n, cb = C.c_uint(), C.c_uint(); self.L.vk_tex_down_kind(vk, C.byref(n), C.byref(cb))
        return bytes(buf)[:W.value * H.value * n.value * cb.value], W.value, H.value

    def test_box_filter_of_each_kind(self):
        rng = random.Random(11)
        def srgb_lin(k): c = k / 255; return c / 12.92 if c <= 0.04045 else ((c + 0.055) / 1.055) ** 2.4
        def srgb_enc(l): e = l * 12.92 if l <= 0.0031308 else 1.055 * l ** (1 / 2.4) - 0.055; return max(0, min(255, int(math.floor(e * 255 + 0.5))))
        half = lambda b: struct.unpack('<e', b)[0]
        RGBA8S = 43
        kinds = {   # vk: (n, cb, get from bytes, put of the four values of a component)
            RGBA8: (4, 1, lambda p, i, c: p[4 * i + c], lambda q: bytes((sum(v) + 2) // 4 for v in q)),
            RGBA8S: (4, 1, lambda p, i, c: p[4 * i + c], lambda q: bytes([srgb_enc(sum(srgb_lin(k) for k in v) / 4) for v in q[:3]] + [(sum(q[3]) + 2) // 4])),
            RGBA8_SNORM: (4, 1, lambda p, i, c: struct.unpack('b', p[4 * i + c:4 * i + c + 1])[0],
                          lambda q: struct.pack('4b', *[int((sum(v) + (2 if sum(v) >= 0 else -2)) / 4) for v in q])),
            R16U: (1, 2, lambda p, i, c: struct.unpack('<H', p[2 * i:2 * i + 2])[0], lambda q: struct.pack('<H', (sum(q[0]) + 2) // 4)),
            RGBA16F: (4, 2, lambda p, i, c: half(p[8 * i + 2 * c:8 * i + 2 * c + 2]),
                      lambda q: b''.join(struct.pack('<e', struct.unpack('<f', struct.pack('<f', sum(v)))[0] / 4) for v in q)),
            R32F: (1, 4, lambda p, i, c: struct.unpack('<f', p[4 * i:4 * i + 4])[0], lambda q: struct.pack('<f', struct.unpack('<f', struct.pack('<f', sum(q[0])))[0] / 4)),
        }
        for vk, (n, cb, get, put) in kinds.items():
            for w, h in ((8, 4), (5, 3), (1, 7), (6, 1), (1, 1)):
                with self.subTest(vk=vk, w=w, h=h):
                    if vk == RGBA16F: px = b''.join(struct.pack('<e', rng.uniform(-4, 4)) for _ in range(w * h * 4))
                    elif vk == R32F: px = b''.join(struct.pack('<f', rng.uniform(-100, 100)) for _ in range(w * h))
                    else: px = bytes(rng.randrange(256) for _ in range(w * h * n * cb))
                    got, gw, gh = self.down2(vk, px, w, h)
                    want, ww, wh = self.box(px, w, h, n, get, put)
                    self.assertEqual((gw, gh), (ww, wh))
                    if vk in (RGBA16F, R32F):   # (float sums: the order of the additions is C's, one rounding off at most)
                        f = '<e' if vk == RGBA16F else '<f'; sz = struct.calcsize(f)
                        for a, b in zip(struct.iter_unpack(f, got), struct.iter_unpack(f, want)): self.assertAlmostEqual(a[0], b[0], delta=abs(b[0]) * 2e-3 + 1e-6)
                    else: self.assertEqual(got, want)

    def level(self, d, mem, size, level, vk, steps, layer=0):
        out = C.c_void_p(); w, h = C.c_uint32(), C.c_uint32(); why = C.c_char_p()
        r = self.L.vk_tex_down_level(C.byref(d), mem, size, level, layer, vk, steps, C.byref(out), C.byref(w), C.byref(h), C.byref(why))
        if not r: return None, why.value.decode()
        n, cb = C.c_uint(), C.c_uint(); self.L.vk_tex_down_kind(vk, C.byref(n), C.byref(cb))
        data = C.string_at(out, w.value * h.value * n.value * cb.value); self.libc.free(out)
        return (data, w.value, h.value), None

    def test_down_level_deswizzles_decodes_and_halves(self):
        # an RGBA8 texture's level 0 and level 1, and an array's layer 1: deswizzled from random block-linear storage, then halved; equal to a whole deswizzle of that level halved
        for (w, h, levels, layer, target, depth) in ((64, 32, 1, 0, T_2D, 1), (37, 21, 2, 0, T_2D, 1), (16, 16, 1, 1, T_2D_ARRAY, 2)):
            d = Desc(target, N_RGBA8, 0, 0, w, h, depth, levels, 0, 0); mem, lay = self.random_storage(d, w * 7 + h); self._mem = mem
            for lv in range(levels):
                lw, lh = max(1, w >> lv), max(1, h >> lv)
                truth = (C.c_uint8 * (lw * lh * 4))(); self.assertEqual(self.L.nvn_deswizzle(C.byref(d), lv, layer, mem, truth, lw * 4), 0)
                ref = bytes(truth)
                for steps in (0, 1, 2):
                    with self.subTest(w=w, h=h, lv=lv, layer=layer, steps=steps):
                        got, why = self.level(d, mem, lay.size, lv, RGBA8, steps, layer); self.assertIsNone(why)
                        r, rw, rh = ref, lw, lh
                        for _ in range(steps): r, rw, rh = self.down2(RGBA8, r, rw, rh)
                        self.assertEqual(got, (r, rw, rh))
        # a BC1 texture (and its sRGB twin, the same blocks: RGBA8 sRGB texels) decoded whole, then halved
        for nvn, vk in ((N_BC1_RGBA, RGBA8), (N_BC1_SRGB, RGBA8_SRGB), (N_BC7, RGBA8)):
            d = self.desc(T_2D, nvn, 32, 16); mem, lay = self.random_storage(d, nvn); self._mem = mem
            pitch = 8 * 8 if nvn != N_BC7 else 16 * 8
            blocks = (C.c_uint8 * (pitch * 4))(); self.assertEqual(self.L.nvn_deswizzle(C.byref(d), 0, 0, mem, blocks, pitch), 0)
            full = self.full_decode(0x41 if nvn == N_BC1_SRGB else nvn, 32, 16, bytes(blocks), pitch, 4, 4)   # (BC1 RGB sRGB: BC1 RGB's blocks)
            with self.subTest(nvn=hex(nvn)):
                got, why = self.level(d, mem, lay.size, 0, vk, 1); self.assertIsNone(why)
                self.assertEqual(got, self.down2(vk, full, 32, 16))
        # an R16F texture halved as halves
        d = self.desc(T_2D, N_R16F, 8, 8); mem, lay = self.random_storage(d, 3)
        got, why = self.level(d, mem, lay.size, 0, R16F, 1); self.assertIsNone(why); self.assertEqual((got[1], got[2]), (4, 4))
        # what it refuses: a format with no box filter, no storage, linear storage, a storage smaller than its layout, texels of another size, a 3D texture
        d = self.desc(T_2D, N_RGBA8, 16, 16); mem, lay = self.random_storage(d, 5)
        self.assertIn('box filter', self.level(d, mem, lay.size, 0, RGBA8_UINT, 1)[1])
        self.assertIn('no storage', self.level(d, None, lay.size, 0, RGBA8, 1)[1])
        self.assertIn('linear or sparse', self.level(self.desc(T_2D, N_RGBA8, 16, 16, flags=LINEAR), mem, lay.size, 0, RGBA8, 1)[1])
        self.assertIn('smaller', self.level(d, mem, lay.size - 1, 0, RGBA8, 1)[1])
        self.assertIn('size', self.level(d, mem, lay.size, 0, R8, 1)[1])
        self.assertIn('3D', self.level(self.desc(T_3D, N_RGBA8, 16, 16, 2), mem, lay.size * 2, 0, RGBA8, 1)[1])

    def test_depth_formats_read_as_floats(self):
        view, b, conv = C.c_int(), C.c_uint(), C.c_int()
        for host, want in ((D16, (R16U, 2, 0)), (D32F, (R32F, 4, 0)), (D32FS8, (R32F, 4, 0)), (X8_D24, (R32F, 4, 1)), (D24S8, (R32F, 4, 1))):
            self.assertEqual(self.L.vk_depth_float_fmt(host, C.byref(view), C.byref(b), C.byref(conv)), 1, host)
            self.assertEqual((view.value, b.value, conv.value), want, host)
        for host in (S8, RGBA8, R32F, 0):
            self.assertEqual(self.L.vk_depth_float_fmt(host, C.byref(view), C.byref(b), C.byref(conv)), 0, host)

    def test_bc_row0_of_layer_0_and_slice_0(self):
        # case 2 for block-compressed textures: layer 0 of an array or a cube, slice 0 of a 3D texture; equal to a decode of that layer / slice's first block row
        for target, depth in ((T_2D_ARRAY, 3), (T_CUBE, 1), (T_CUBE_ARRAY, 6), (T_3D, 4)):
            with self.subTest(target=target):
                d = self.desc(target, N_BC1_RGBA, 8, 8, depth); mem, lay = self.random_storage(d, 40 + target); self._mem = mem
                blocks = self.deswizzled(d, 0, 16, 2, depth if target == T_3D else 1)[:32]   # (8x8 BC1: 2 x 2 blocks of 8 bytes; slice / layer 0)
                got, why = self.row0(d, mem, lay.size)
                self.assertIsNone(why)
                self.assertEqual(got[0], self.full_decode(N_BC1_RGBA, 8, 8, blocks, 16, 2, 4)[:32])
        got, why = self.row0(self.desc(T_2D, N_BC1_RGBA, 8, 8, samples=4), (C.c_uint8 * 4096)(), 4096)
        self.assertIsNone(got); self.assertIn('multisampled', why.decode())

if __name__ == '__main__':
    unittest.main()
