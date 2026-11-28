"""Romance of the Three Kingdoms XIV with Power Up Kit 1.0.10 main: the resource pump's loop edges, and the polls of the zlib stream its loads read through, sleep instead of
yielding (dm/games/01006C5012DCE000/patches.py).

The game's main is not in the repository, so the original bytes are asserted by patch_nso.py at port time; this checks what the cut's new bytes do."""
import glob
import importlib.util
from pathlib import Path
import re
import sys
import unittest

from capstone import Cs, CS_ARCH_ARM64, CS_MODE_ARM

GAMES = Path(__file__).resolve().parents[1] / 'nxnative/dm/games'
sys.path.insert(0, str(GAMES.parent / 'tools'))   # patch files import nso_asm, as patch_nso.py runs them
BUILD = 'c00aa2ebf01d3a48500e641e03c7d884'   # 1.0.10 (v786432) main
HEAD, PASS, CAVE_A, CAVE_B = 0x338890, 0x33889c, 0x338fa4, 0x3387e4   # loop head (ldr ctx; cbnz; bl YieldThread), the pass after the yield, the two padding stubs
SLEEP_PLT = 0x18075b0   # nn::os::SleepThread(TimeSpan) in main's PLT (the loop head calls nn::os::YieldThread's, 0x1807110)


def load(path):
    spec = importlib.util.spec_from_file_location(f'patches_{path.parent.name}', path); m = importlib.util.module_from_spec(spec); spec.loader.exec_module(m)
    return m


def dis(off, hexbytes):
    return [(i.address, i.mnemonic, i.op_str) for i in Cs(CS_ARCH_ARM64, CS_MODE_ARM).disasm(bytes.fromhex(hexbytes), off)]


class ResourcePumpCut(unittest.TestCase):
    def setUp(self):
        self.cuts = {off: (old, new) for off, old, new, _ in load(GAMES / '01006C5012DCE000/patches.py').CUTS[BUILD]}

    def test_build_claimed_once(self):   # patch_nso.py load_patches stops the rewrite on a build ID claimed by two patch files
        owners = [p for p in glob.glob(str(GAMES / '*/patches.py')) if BUILD in getattr(load(Path(p)), 'CUTS', {})]
        self.assertEqual([Path(p).parent.name for p in owners], ['01006C5012DCE000'])

    def test_sizes_and_no_overlap(self):
        spans = sorted((off, off + len(bytes.fromhex(old))) for off, (old, new) in self.cuts.items())
        for off, (old, new) in self.cuts.items(): self.assertEqual(len(old), len(new), hex(off))
        for (_, end), (start, _) in zip(spans, spans[1:]): self.assertLessEqual(end, start)

    def test_loop_edges(self):   # both b.ne back to the loop head now go to the first stub
        for off in (0x338ec4, 0x338ed4):
            old, new = self.cuts[off]
            self.assertEqual(dis(off, old), [(off, 'b.ne', f'#{HEAD:#x}')])
            self.assertEqual(dis(off, new), [(off, 'b.ne', f'#{CAVE_A:#x}')])

    def test_stubs(self):   # padding (zero words) only; a job context skips the sleep as it skipped the yield; otherwise SleepThread(0x40000 ns), then the pass
        for off in (CAVE_A, CAVE_B): self.assertEqual(self.cuts[off][0], '00' * 12)
        self.assertEqual(dis(CAVE_A, self.cuts[CAVE_A][1]), [(CAVE_A, 'ldr', 'x8, [sp, #0x40]'), (CAVE_A + 4, 'cbnz', f'x8, #{PASS:#x}'), (CAVE_A + 8, 'b', f'#{CAVE_B:#x}')])
        self.assertEqual(dis(CAVE_B, self.cuts[CAVE_B][1]), [(CAVE_B, 'mov', 'w0, #0x40000'), (CAVE_B + 4, 'bl', f'#{SLEEP_PLT:#x}'), (CAVE_B + 8, 'b', f'#{PASS:#x}')])

    def test_head_sleeps(self):   # the loop head's yield (the first pass after each wake) goes to the sleep stub too; its job-context test (ldr / cbnz) stays
        for off, (old, _) in self.cuts.items(): self.assertFalse(off < HEAD + 8 and HEAD < off + len(bytes.fromhex(old)), hex(off))
        old, new = self.cuts[HEAD + 8]
        self.assertEqual(dis(HEAD + 8, old), [(HEAD + 8, 'bl', '#0x1807110')])
        self.assertEqual(dis(HEAD + 8, new), [(HEAD + 8, 'b', f'#{CAVE_B:#x}')])


YIELD_PLT = 0x1807110   # nn::os::YieldThread in main's PLT
ZLIB_STUB, ZLIB_SLEEP_NS = 0xecd4, 50000   # the poll stub in the padding after the zlib stream's read (main+0xe970, ret at 0xecd0; the next function at 0xece0)
ZLIB_POLLS = (0xdf7c, 0xdfec, 0xe2f0, 0xe3e4, 0xe664, 0xe6e8, 0xe834, 0xe9fc, 0xeb88)   # close main+0xdf20, detach 0xe270, skip 0xe360, read 0xe970: bl SignalEvent; bl YieldThread
HLE_THREAD = GAMES.parent / 'host/hle_thread.c'


class ZlibStreamPollCut(unittest.TestCase):
    def setUp(self):
        self.cuts = {off: (old, new) for off, old, new, _ in load(GAMES / '01006C5012DCE000/patches.py').CUTS[BUILD]}

    def test_polls_call_the_stub(self):   # each poll's yield, and nothing else of the loop, becomes a call of the stub (a call: the stub's tail branch returns to the poll)
        for off in ZLIB_POLLS:
            old, new = self.cuts[off]
            self.assertEqual(dis(off, old), [(off, 'bl', f'#{YIELD_PLT:#x}')], hex(off))
            self.assertEqual(dis(off, new), [(off, 'bl', f'#{ZLIB_STUB:#x}')], hex(off))
        self.assertTrue(all(0xdf20 <= off < ZLIB_STUB for off in ZLIB_POLLS))
        self.assertEqual(sorted(off for off, (old, new) in self.cuts.items() if dis(off, old) == [(off, 'bl', f'#{YIELD_PLT:#x}')]), sorted(ZLIB_POLLS + (HEAD + 8,)))

    def test_stub(self):   # padding (zero words) before the next function; SleepThread(50 µs) as a tail branch, so it returns to the bl's poll loop
        old, new = self.cuts[ZLIB_STUB]
        self.assertEqual(old, '00' * 8)
        self.assertLessEqual(ZLIB_STUB + len(bytes.fromhex(new)), 0xece0)
        self.assertEqual(dis(ZLIB_STUB, new), [(ZLIB_STUB, 'mov', f'w0, #{ZLIB_SLEEP_NS:#x}'), (ZLIB_STUB + 4, 'b', f'#{SLEEP_PLT:#x}')])

    def test_host_sleeps_it(self):   # the host sleeps a SleepThread of 50 µs (svc 0x0B: from 20 µs it is a sleep, below a yield with the back-off) and sleep_precise does not return at once
        src = HLE_THREAD.read_text()
        floor = int(re.search(r'\|\| ns >= (\d+)\) dm_guest_sleep_ns\(ns\)', src).group(1))
        early = int(re.search(r'if \(now \+ (\d+) >= dl\) return;', src).group(1))
        self.assertGreaterEqual(ZLIB_SLEEP_NS, floor)
        self.assertGreater(ZLIB_SLEEP_NS, early)


if __name__ == '__main__':
    unittest.main()
