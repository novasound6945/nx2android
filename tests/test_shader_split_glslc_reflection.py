"""shader_split.glslc_reflection: the texture types a GLSLC output's reflection section (section type 3) gives each stage's sampler slots, through synthetic outputs laid out as the
ROMANCE OF THE THREE KINGDOMS games' are (shader_split.py has the layout). Covers the record layout, images and block members left out, unknown types, a section of another layout,
a program of two stages, a compute shader, the merge of two outputs of one key, scan_file's hand-over, and main()'s facts table with a profile's shader_glslc_reflection on and off."""
import collections, importlib.util, json, os, struct, subprocess, sys, tempfile, unittest
from pathlib import Path
from unittest.mock import patch

TOOLS = Path(__file__).resolve().parents[1] / 'nxnative/dm/gfx/tools'
NONE = (-1,) * 6


def binds(**stage):   # NVN stage order: vertex, fragment, geometry, tess control, tess evaluation, compute
    order = ('vs', 'ps', 'gs', 'hs', 'ds', 'cs')
    return tuple(stage.get(s, -1) for s in order)


@unittest.skipUnless(importlib.util.find_spec('lz4'), 'no lz4')
class GlslcReflection(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        sys.path.insert(0, str(TOOLS))
        spec = importlib.util.spec_from_file_location('shader_split_glslc_refl', TOOLS / 'shader_split.py')
        cls.s = importlib.util.module_from_spec(spec)
        with patch.dict(os.environ, {'DM_GAME': '0100000000010000'}):   # the module reads a profile at import; Super Mario Odyssey has no shader_glslc_reflection row
            spec.loader.exec_module(cls.s)

    def setUp(self): self.s.glslc_take()

    # ---- synthetic GLSLC outputs ----
    def ctl(self, ncode, local=None):
        c = bytearray(0x880); c[:4] = self.s.CTL_MAGIC; struct.pack_into('<I', c, 0x20, len(c)); struct.pack_into('<I', c, 0x704, ncode)
        if local: struct.pack_into('<3I', c, 0x748, *local)
        return bytes(c)

    def gfx(self, sph_type, fill):   # a graphics code area (SPH word 0: the stage in bits 10..13) and its control section
        code = bytearray(0x100); code[:4] = self.s.GFX_MAGIC; struct.pack_into('<I', code, 0x30, sph_type << 10 | 1); code[0x80:] = bytes([fill]) * 0x80
        return self.ctl(len(code)), bytes(code)

    def compute(self, fill):
        code = bytearray(0x100); code[:4] = self.s.CS_MAGIC; code[0x80:] = bytes([fill]) * 0x80
        return self.ctl(len(code), (64, 1, 1)), bytes(code)

    def refl(self, uniforms, chain=True, magic=0x19292919):
        """The reflection section's data and its header words from +0x2c: one uniform block, the uniforms (name, type, block, kind, bindings, array length), no inputs or outputs, the pool"""
        pool = bytearray()
        def name(s): o = len(pool); pool.extend(s.encode() + b'\0'); return o, len(s) + 1
        blk = bytearray(0x6c); struct.pack_into('<2I', blk, 0, *name('ktglShaderConstants'))
        recs = []
        for nm, typ, block, kind, b, count in uniforms:
            u = bytearray(0xa4); struct.pack_into('<2I', u, 0, *name(nm)); struct.pack_into('<IiiI', u, 0x28, typ, block, -1 if block < 0 else 0x10, count)
            struct.pack_into('<I', u, 0x44, sum(1 << i for i, x in enumerate(b) if x >= 0)); struct.pack_into('<6i', u, 0x48, *b); struct.pack_into('<I', u, 0x60, kind)
            recs.append(bytes(u))
        ouni = 4 + len(blk); oin = ouni + 0xa4 * len(recs) + (0 if chain else 4)
        body = struct.pack('<I', magic) + bytes(blk) + b''.join(recs) + bytes(oin - ouni - 0xa4 * len(recs)) + bytes(pool)
        return body, [1, 4, len(recs), ouni, 0, oin, 0, oin, 0, oin, 0, oin, 0, oin, len(pool), oin]

    def output(self, stages, uniforms, **kw):
        """A GLSLC output: the 0x90-byte header (+0x44 length, +0x4c section count), a section header per GPU code section (type 0; +0x30 control offset, +0x34 code offset,
        +0x38 code length, +0x3c control length) and the reflection section's (type 3), then their data"""
        n = len(stages) + 1; off = 0x90 + 0x90 * n; heads, data = [], b''
        for ctl, code in stages:
            h = bytearray(0x90); struct.pack_into('<3I', h, 0, len(ctl) + len(code), off, 0); struct.pack_into('<4I', h, 0x30, 0, len(ctl), len(code), len(ctl))
            heads.append(bytes(h)); data += ctl + code; off += len(ctl) + len(code)
        body, words = self.refl(uniforms, **kw)
        h = bytearray(0x90); struct.pack_into('<3I', h, 0, len(body), off, 3); struct.pack_into(f'<{len(words)}I', h, 0x2c, *words); heads.append(bytes(h)); data += body
        top = bytearray(0x90); top[:4] = bytes.fromhex('91688619'); struct.pack_into('<I', top, 0x8, 0x2200015); struct.pack_into('<I', top, 0x44, 0x90 + 0x90 * n + len(data)); struct.pack_into('<I', top, 0x4c, n)
        return bytes(top) + b''.join(heads) + data

    def zone(self):   # 49d506647491f861's interface: a 2D texture in slot 0, the zone IDs' integer texture buffer in slot 15, constants in a block
        return [('fCurvature', 0x24, 0, 0, NONE, 1), ('sDepth', 0x43, -1, 1, binds(ps=0), 1), ('tZoneIDIBuffer', 0x64, -1, 1, binds(ps=15), 1)]

    # ---- the reader ----
    def test_sampler_slots_of_the_stage(self):
        d = bytes(0x20) + self.output([self.gfx(5, 0xa1)], self.zone())
        st = collections.Counter()
        self.assertEqual(self.s.glslc_reflection(d, 0x20, len(d) - 0x20, st), {'ps': {0: '2d', 15: 'buffer'}})
        self.assertEqual(st, collections.Counter())

    def test_every_known_type(self):
        types = sorted(self.s.GLSLC_SAMPLER)
        us = [(f's{t:x}', t, -1, 1, binds(ps=i), 1) for i, t in enumerate(types)]
        d = self.output([self.gfx(5, 0xa2)], us)
        got = self.s.glslc_reflection(d, 0, len(d))['ps']
        self.assertEqual(got, {i: self.s.GLSLC_SAMPLER[t] for i, t in enumerate(types)})
        self.assertEqual({got[types.index(t)] for t in (0x4f, 0x5a, 0x64)}, {'buffer'})   # the float and both integer texture buffers

    def test_images_and_block_members_answer_nothing(self):
        # an image numbers its bindings apart (4675ea0dbfbc7bdc: image 0 and sampler 0), so it must not answer texture slot 0 or 1
        us = [('g_RwExposureScale', 0x67, -1, 2, binds(cs=1), 1), ('g_sHistogram', 0x64, -1, 1, binds(cs=0), 1), ('fWeight', 0x24, 0, 0, NONE, 4)]
        d = self.output([self.compute(0xb1)], us)
        self.assertEqual(self.s.glslc_reflection(d, 0, len(d)), {'cs': {0: 'buffer'}})

    def test_unknown_type_is_counted_and_left_out(self):
        st = collections.Counter()
        d = self.output([self.gfx(5, 0xa3)], self.zone() + [('sRamp', 0x42, -1, 1, binds(ps=3), 1)])
        self.assertEqual(self.s.glslc_reflection(d, 0, len(d), st), {'ps': {0: '2d', 15: 'buffer'}})
        self.assertEqual(st, collections.Counter({'unknown type 0x42': 1}))

    def test_an_array_takes_consecutive_slots(self):
        d = self.output([self.gfx(5, 0xa4)], [('sLayers[0]', 0x49, -1, 1, binds(ps=4), 3)])
        self.assertEqual(self.s.glslc_reflection(d, 0, len(d)), {'ps': {4: '2darray', 5: '2darray', 6: '2darray'}})

    def test_another_layout_is_not_read(self):
        for kw in ({'chain': False}, {'magic': 0x12345678}):
            st = collections.Counter()
            d = self.output([self.gfx(5, 0xa5)], self.zone(), **kw)
            self.assertIsNone(self.s.glslc_reflection(d, 0, len(d), st), kw)
            self.assertEqual(st['unread'], 1, kw)

    def test_no_reflection_section(self):   # Unity's 11 outputs in main hold GPU code only
        d = bytearray(self.output([self.gfx(5, 0xa6)], self.zone())); struct.pack_into('<I', d, 0x4c, 1)
        self.assertIsNone(self.s.glslc_reflection(bytes(d), 0, len(d)))

    # ---- through glslc_shaders, by key ----
    def keyed(self, d, reflect=True):
        with patch.object(self.s, 'REFLECT', reflect): found = self.s.glslc_shaders(d, '/t.bin', need=False)
        return {self.s.skey(c, k): st for _, st, c, k in found}, self.s.glslc_take()

    def test_single_stage_output_by_key(self):
        ctl, code = self.gfx(5, 0xa7)
        keys, (tex, bad, st) = self.keyed(bytes(16) + self.output([(ctl, code)], self.zone()))
        self.assertEqual(keys, {self.s.skey(ctl, code): 'ps'})
        self.assertEqual(tex, {self.s.skey(ctl, code): {0: '2d', 15: 'buffer'}}); self.assertFalse(bad); self.assertEqual(st['outputs'], 1)

    def test_off_nothing_is_recorded(self):
        keys, (tex, bad, st) = self.keyed(self.output([self.gfx(5, 0xa8)], self.zone()), reflect=False)
        self.assertEqual(len(keys), 1); self.assertEqual((tex, bad, st), ({}, set(), collections.Counter()))

    def test_a_program_of_two_stages(self):   # one reflection for both: each stage takes its own binding of a sampler both read
        vs, ps = self.gfx(1, 0xa9), self.gfx(5, 0xaa)
        us = [('sWind', 0x44, -1, 1, binds(vs=8), 1), ('sShared', 0x43, -1, 1, binds(vs=2, ps=5), 1), ('tLights', 0x4f, -1, 1, binds(ps=17), 1)]
        keys, (tex, _, _) = self.keyed(self.output([vs, ps], us))
        self.assertEqual(sorted(keys.values()), ['ps', 'vs'])
        self.assertEqual(tex, {self.s.skey(*vs): {8: '3d', 2: '2d'}, self.s.skey(*ps): {5: '2d', 17: 'buffer'}})

    def test_compute_output(self):
        cs = self.compute(0xb2)
        us = [('EffectObjectBuffer', 0x64, -1, 1, binds(cs=0), 1), ('_permutation_table', 0x5a, -1, 1, binds(cs=29), 1), ('texVolumeField[0]', 0x44, -1, 1, binds(cs=2), 1)]
        _, (tex, _, _) = self.keyed(self.output([cs], us))
        self.assertEqual(tex, {self.s.skey(*cs): {0: 'buffer', 29: 'buffer', 2: '3d'}})

    def test_two_outputs_of_one_key_that_disagree(self):
        ps = self.gfx(5, 0xab)
        a = self.output([ps], self.zone())
        b = self.output([ps], [('sDepth', 0x43, -1, 1, binds(ps=0), 1), ('tZone1D', 0x49, -1, 1, binds(ps=15), 1), ('sMore', 0x45, -1, 1, binds(ps=2), 1)])
        for d in (a + b, b + a):   # either order: slot 15 is left unanswered, the others stand
            _, (tex, bad, _) = self.keyed(d)
            self.assertEqual(tex, {self.s.skey(*ps): {0: '2d', 2: 'cube'}}); self.assertEqual(bad, {(self.s.skey(*ps), 15)})

    def test_scan_file_hands_the_answers_over(self):
        ps = self.gfx(5, 0xac)
        with tempfile.TemporaryDirectory() as tmp:
            p = os.path.join(tmp, 'shaders.bin'); Path(p).write_bytes(bytes(64) + self.output([ps], self.zone()))
            for on in (True, False):
                with patch.object(self.s, 'REFLECT', on): rel, uniq, _, extra = self.s.scan_file((p, 'data/shaders.bin'))
                self.assertEqual(list(uniq), [self.s.skey(*ps)])
                if on: self.assertEqual(extra[self.s.GLSLC_TEX_JOB][0], {self.s.skey(*ps): {0: '2d', 15: 'buffer'}})
                else: self.assertNotIn(self.s.GLSLC_TEX_JOB, extra)

    # ---- main(): the facts table, with the profile switch on and off ----
    def split(self, tmp, files, on, manual=''):
        prof = Path(tmp) / 'profiles' / '0100000000099000'; prof.mkdir(parents=True, exist_ok=True)
        (prof / 'game.tsv').write_text('title_id\t0100000000099000\nshader_groups\t/data/=data\nshader_note\ttest\n' + ('shader_glslc_reflection\ton\n' if on else ''), encoding='utf-8')
        if manual: (prof / 'shader_facts_manual.tsv').write_text(manual, encoding='utf-8')
        romfs = Path(tmp) / 'RomFS'
        for rel, d in files.items(): (romfs / rel).parent.mkdir(parents=True, exist_ok=True); (romfs / rel).write_bytes(d)
        nso = Path(tmp) / 'main'; nso.write_bytes(bytes(0x100))   # no segments: an empty main
        out = Path(tmp) / 'out'; out.mkdir(exist_ok=True)
        env = dict(os.environ, DM_GAME='0100000000099000', DM_GAMES_DIR=str(Path(tmp) / 'profiles'), DM_GAMES_FIRST='1', J='1', PYTHONUTF8='1')
        r = subprocess.run([sys.executable, str(TOOLS / 'shader_split.py'), str(romfs), str(nso), str(out / 'pkg'), str(out / 'map.tsv'), str(out / 'facts.tsv'), str(out / 'pairs.tsv')],
                           env=env, capture_output=True, text=True, timeout=300)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        lines = (out / 'facts.tsv').read_text(encoding='utf-8').splitlines()
        return lines[0], {k: json.loads(v) for k, v in (l.split('\t', 1) for l in lines[1:])}, r.stdout

    def test_main_writes_the_answers_and_the_manual_table_overrides_by_slot(self):
        ps, cs = self.gfx(5, 0xc1), self.compute(0xc2)
        kp, kc = self.s.skey(*ps), self.s.skey(*cs)
        files = {'data/a.bin': bytes(32) + self.output([ps], self.zone()) + self.output([cs], [('tPntLights', 0x4f, -1, 1, binds(cs=0), 1)])}
        manual = f'# test\n{kp}\t{{"tex":{{"15":"1d","3":"2d"}}}}\n'
        with tempfile.TemporaryDirectory() as tmp:
            head, facts, log = self.split(tmp, files, True, manual)
        self.assertIn('shader_glslc_reflection', head)
        self.assertEqual(facts[kp], {'tex': {'0': '2d', '15': '1d', '3': '2d'}})   # slot 0 from the reflection, 15 and 3 from the manual row
        self.assertEqual(facts[kc], {'local': [64, 1, 1], 'shared': 0, 'tex': {'0': 'buffer'}})
        self.assertIn('texture types for 2 shaders (3 slots', log)
        self.assertIn(f'[RED] GLSLC reflection: the manual table answers otherwise: {kp} slot 15 buffer → 1d', log)

    def test_main_off_writes_the_table_as_before(self):
        ps, cs = self.gfx(5, 0xc3), self.compute(0xc4)
        kp, kc = self.s.skey(*ps), self.s.skey(*cs)
        files = {'data/a.bin': self.output([ps], self.zone()) + self.output([cs], [('tPntLights', 0x4f, -1, 1, binds(cs=0), 1)])}
        with tempfile.TemporaryDirectory() as tmp:
            head, facts, log = self.split(tmp, files, False, f'{kp}\t{{"tex":{{"15":"buffer"}}}}\n')
        self.assertNotIn('shader_glslc_reflection', head)
        self.assertEqual(facts, {kp: {'tex': {'15': 'buffer'}}, kc: {'local': [64, 1, 1], 'shared': 0}})
        self.assertIn('compute shader answers 2 rows', log); self.assertNotIn('GLSLC reflection', log)


if __name__ == '__main__':
    unittest.main()
