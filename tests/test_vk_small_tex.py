"""Small textures read on the CPU (gfx_vk_tex.c "small textures read on the CPU"): the production helpers, compiled with the real deswizzle, texture layout and BC decoder.

vk_tex_value_bits: a colour texture whose texels all share one first component (the default textures a game binds to shadow-map slots that a depth comparison reads;
the Switch's sampler compares against the first component) gives that component in [0, 1]; the other channels and the padding of the block-linear storage do not matter.
vk_tex_bc_row0 / vk_tex_bc_row_check: row 0 of level 0 of a BC texture decoded on the CPU for a texel buffer binding, equal to row 0 of a whole-texture decode."""
import ctypes as C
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
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "nvn.h"
#include "nvn_deswizzle.h"
#include "nvn_bc.h"
typedef int VkFormat;
enum { VK_FORMAT_UNDEFINED = 0, VK_FORMAT_R8_UNORM = 9, VK_FORMAT_R8_SNORM = 10, VK_FORMAT_R8G8_UNORM = 16, VK_FORMAT_R8G8_SNORM = 17, VK_FORMAT_R8G8B8A8_UNORM = 37,
       VK_FORMAT_R8G8B8A8_SRGB = 43, VK_FORMAT_R16_UNORM = 70, VK_FORMAT_R16_SFLOAT = 76, VK_FORMAT_R16G16_SFLOAT = 83, VK_FORMAT_R16G16B16A16_SFLOAT = 97,
       VK_FORMAT_R32_SFLOAT = 100, VK_FORMAT_R32G32_SFLOAT = 103, VK_FORMAT_R32G32B32A32_SFLOAT = 109, VK_FORMAT_R16_SNORM = 71, VK_FORMAT_BC1_RGB_UNORM_BLOCK = 131 };
'''


def cut():
    tex = csrc.read('nxnative/dm/android/gfx_vk_tex.c')
    start = csrc._find(tex, 'static unsigned layers_of(', 0, 'gfx_vk_tex.c')
    layers = tex[start:tex.index('\n', start) + 1]
    block = csrc.between(tex, '// ---- small textures read on the CPU', '// ---- end of the small-texture helpers ----', 'gfx_vk_tex.c')
    return PRELUDE + layers + block


class Desc(C.Structure):
    _fields_ = [('target', C.c_int), ('format', C.c_int), ('flags', C.c_int), ('samples', C.c_int), ('width', C.c_uint32), ('height', C.c_uint32),
                ('depth', C.c_uint32), ('levels', C.c_uint32), ('stride', C.c_uint32), ('pkg_block_h', C.c_int)]


class Layout(C.Structure):
    _fields_ = [('size', C.c_uint64), ('layer_size', C.c_uint64), ('align', C.c_uint32), ('layers', C.c_uint32), ('bpb', C.c_uint32), ('tileH', C.c_uint), ('tileD', C.c_uint)]


# nvn.h: texture flags, targets
LINEAR, SPARSE = 0x10, 0x20
T_1D, T_2D, T_3D, T_2D_ARRAY, T_CUBE, T_CUBE_ARRAY = 0, 1, 2, 4, 8, 9
# the Vulkan formats the helper takes (values of vulkan_core.h)
R8, RG8, RGBA8, R16U, R16F, RG16F, RGBA16F, R32F, RG32F, RGBA32F = 9, 16, 37, 70, 76, 83, 97, 100, 103, 109
RGBA8_SRGB, BC1 = 43, 131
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
        subprocess.run(['cc', '-shared', '-fPIC', '-O1', '-Wall', '-Werror', '-Wno-unused-function', '-I', str(tex), '-I', str(DM / 'gfx/nvn'), '-I', str(DM / 'gfx/nvn/include'),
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

    def test_bc_refusals(self):
        for nvn, text in ((N_BC1_SRGB, 'sRGB'), (N_BC7_SRGB, 'sRGB'), (0x79, 'not a BC one'), (N_RGBA8, 'not a BC one')):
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
        got, why = self.row0(self.desc(T_2D, N_BC1_RGBA, 4096, 4096), mem, 1 << 30)   # level 0 over 4 MB (8 MB of BC1)
        self.assertIsNone(got); self.assertIn('4 MB', why.decode())

    def test_row_check_formats(self):
        for nvn, vk, bpt in ((0x41, RGBA8, 4), (0x42, RGBA8, 4), (0x43, RGBA8, 4), (0x44, RGBA8, 4), (0x49, R8, 1), (0x4b, RG8, 2), (0x4d, RGBA8, 4), (0x4f, RGBA16F, 8), (0x50, RGBA16F, 8)):
            vkf = C.c_int(); b = C.c_uint(); why = C.c_char_p()
            self.assertEqual(self.L.vk_tex_bc_row_check(C.byref(self.desc(T_2D, nvn, 8, 8)), C.byref(vkf), C.byref(b), C.byref(why)), 1, nvn)
            self.assertEqual((vkf.value, b.value), (vk, bpt), nvn)


if __name__ == '__main__':
    unittest.main()
