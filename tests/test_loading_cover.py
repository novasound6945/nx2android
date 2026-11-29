# The loading cover between the launcher's Start and the game's first frame (nxnative/dm/android/loading_cover.h, loading_cover_android.c): its timing and icon run on
# the computer (loading_cover_fixture.c); the first frame's signal is wired once and stays off the JNI (the present thread calls nothing of Java); every Java method and
# field the cover reaches through JNI exists, with that descriptor, in an Android SDK's android.jar (when this computer has one: a wrong descriptor would only show on a
# device, as a [RED] line and no cover); its colours are the start screen's. python -m unittest tests.test_loading_cover
import os, re, shutil, subprocess, sys, tempfile, unittest
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
ANDROID = REPO / 'nxnative/dm/android'
sys.path.insert(0, str(REPO / 'tests'))
import csrc   # noqa: E402


def read(name): return (ANDROID / name).read_text(encoding='utf-8')


class LoadingCoverLogic(unittest.TestCase):
    def test_timing_and_icon(self):
        cc = shutil.which('cc') or shutil.which('clang')
        if not cc: self.skipTest('C compiler required')
        with tempfile.TemporaryDirectory(prefix='nx2a_cover_') as t:
            exe = Path(t) / 'cover'
            r = subprocess.run([cc, '-std=c11', '-Wall', '-Werror', '-I', str(ANDROID), str(REPO / 'tests/loading_cover_fixture.c'), '-o', str(exe), '-lm'], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr)
            r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)
            self.assertEqual(r.returncode, 0, r.stderr + r.stdout)
            self.assertIn('loading cover ok', r.stdout)


class LoadingCoverWiring(unittest.TestCase):
    def test_begins_at_the_start_before_the_start_screen_closes(self):
        run = csrc.function(read('fork_hooks_android.inc'), 'static void fork_game_run(void) {')
        self.assertIn('dm_cover_begin(g_act);', run)
        self.assertLess(run.index('dm_cover_begin(g_act);'), run.index('dm_start_screen_close();'), 'the time starts at the Start, the start screen closing included')
        self.assertIn('void dm_cover_begin(ANativeActivity *act);', read('fork_hooks_android.h'))

    def test_first_frame_signalled_once_after_a_present(self):
        present = read('gfx_vk_present.c')
        self.assertEqual(present.count('fork_presented('), 1, 'one call: in present_window, after vkQueuePresentKHR')
        win = csrc.function(present, 'static void present_window(')
        self.assertIn('fork_presented(r);', win)
        self.assertLess(win.index('r = vkQueuePresentKHR(V.q, &pi);'), win.index('fork_presented(r);'))
        self.assertLess(win.index('pthread_mutex_unlock(&g_vk_queue_mu);', win.index('r = vkQueuePresentKHR(V.q, &pi);')), win.index('fork_presented(r);'), 'after the queue is let go')
        line = next(l for l in read('fork_draw_android.inc').splitlines() if l.startswith('static void fork_presented('))
        self.assertIn('static int n; if (r >= 0 && n < FORK_COVER_PRESENTS && ++n == FORK_COVER_PRESENTS) dm_cover_frame(); }', line,
                      'once, at the third present the display took (a game presents one blank frame, then can spend seconds in its next)')
        self.assertIn('#define FORK_COVER_PRESENTS 3', read('fork_draw_android.inc'))
        self.assertIn('__attribute__((weak)) void dm_cover_frame(void) {}', read('fork_draw_android.inc'))

    def test_frame_signal_calls_no_java(self):
        src = read('loading_cover_android.c')
        frame = csrc.function(src, 'void dm_cover_frame(void) {')
        for bad in ('JNIEnv', '(*E)', 'LOG(', 'Attach'):
            self.assertNotIn(bad, frame, 'the present thread only stores the time and writes the eventfd once')
        self.assertIn('atomic_compare_exchange_strong(&g_frame_ms, &z, now_ms())', frame)
        self.assertEqual(frame.count('write('), 1)

    def test_window_takes_no_input_and_no_focus(self):
        src = read('loading_cover_android.c')
        self.assertIn('"android/view/WindowManager$LayoutParams", "(IIIII)V", -1, -1, 1000,', src, 'MATCH_PARENT, TYPE_APPLICATION_PANEL (a child of the activity\'s window)')
        flags = re.search(r'\n\s+(0x8 \| 0x10 \|[^,]+), -3\);', src)
        self.assertTrue(flags, 'the window flags literal moved')
        value = eval(flags.group(1))
        self.assertEqual(value & 0x18, 0x18, 'FLAG_NOT_FOCUSABLE | FLAG_NOT_TOUCHABLE')
        self.assertFalse(value & 0x20000, 'no FLAG_ALT_FOCUSABLE_IM: with NOT_FOCUSABLE it would make the cover an input method target')
        self.assertNotIn('"setContentView"', src); self.assertNotIn('"takeSurface"', src)   # (its own window: the activity's view tree is never drawn)

    def test_colours_are_the_start_screens(self):
        ss = dict(re.findall(r'^#define (BG|INK|DIM|DIM2|ACC) (0x[0-9A-Fa-f]+)u', read('startscreen.c'), re.M))
        lc = dict(re.findall(r'^#define LC_(SCRIM|INK|DIM|DIM2|ACC) (0x[0-9A-Fa-f]+)u', read('loading_cover_android.c'), re.M))
        self.assertEqual(int(lc['SCRIM'], 16) & 0xFFFFFF, int(ss['BG'], 16))
        for k in ('INK', 'DIM', 'DIM2', 'ACC'): self.assertEqual(int(lc[k], 16), int(ss[k], 16), k)
        src = read('loading_cover_android.c')
        for asset in ('font/start-regular.ttf', 'font/start-bold.ttf', 'start/icon.bin'): self.assertIn(f'"{asset}"', src)
        self.assertIn('"DM_LOADING_COVER"', src)


def android_jar():
    sdk = Path(os.environ.get('ANDROID_HOME') or os.environ.get('ANDROID_SDK_ROOT') or Path.home() / 'Library/Android/sdk')
    jars = sorted(sdk.glob('platforms/android-*/android.jar'), key=lambda p: int(re.sub(r'\D', '', p.parent.name) or 0))
    return jars[-1] if jars else None


def jni_uses(src):
    """(class, name, descriptor) of every method and field the cover reaches: the helpers take them as three string literals; jnew takes the class and the constructor's"""
    uses = set(re.findall(r'"((?:android|java)/[\w/$]+)", "([\w<>]+)", "([^"]+)"', src))
    uses |= {(c, '<init>', d) for c, d in re.findall(r'\bjnew\(E, "([\w/$]+)", "(\([^"]*\)V)"', src)}
    return uses


def javap(classes):
    """{class: (parents, {(name, descriptor)})} for the classes (slash names), from one javap run: what each declares, and its superclass and interfaces"""
    out = subprocess.run(['javap', '-classpath', str(android_jar()), '-public', '-s', *[c.replace('/', '.') for c in classes]], capture_output=True, text=True, timeout=300)
    if out.returncode: raise AssertionError(out.stderr.strip())
    res, cur, lines = {}, None, out.stdout.splitlines()
    for i, l in enumerate(lines):
        flat = l
        while True:
            f = re.sub(r'<[^<>]*>', '', flat)
            if f == flat: break
            flat = f
        h = re.match(r'(?:[a-z-]+ )*(?:class|interface) (\S+)(?: extends (.+?))?(?: implements (.+?))?(?: permits .+?)? \{$', flat)
        if h:
            cur = h.group(1).replace('.', '/'); parents = [p.strip().replace('.', '/') for g in h.groups()[1:] if g for p in g.split(',')]
            res[cur] = (parents, set()); continue
        if cur and i + 1 < len(lines) and lines[i + 1].strip().startswith('descriptor: '):
            d = lines[i + 1].strip()[len('descriptor: '):]; decl = flat.strip().rstrip(';')
            if '(' in decl:
                name = decl[:decl.index('(')].split()[-1]
                res[cur][1].add(('<init>' if name.replace('.', '/') == cur else name, d))
            else: res[cur][1].add((decl.split()[-1], d))
    return res


@unittest.skipUnless(android_jar() and shutil.which('javap'), 'an Android SDK platform (android.jar) and javap are required')
class LoadingCoverJni(unittest.TestCase):
    def test_every_method_and_field_exists(self):
        uses = jni_uses(read('loading_cover_android.c'))
        self.assertGreater(len(uses), 40, 'the cover\'s JNI calls were not found: the helpers\' form changed')
        known = javap(sorted({c for c, _, _ in uses}))
        missing = []
        for c, n, d in sorted(uses):   # the class named, or one it inherits from (JNI finds an inherited method through the subclass)
            todo, seen, ok = [c], set(), False
            while todo and not ok:
                for k in todo:
                    if k not in known: known.update(javap([k]))
                    self.assertIn(k, known, f'javap printed no header this test reads for {k}')
                level = []
                for k in todo:
                    seen.add(k); parents, members = known[k]
                    if (n, d) in members: ok = True
                    level += [p for p in parents if p not in seen and p != 'java/lang/Object']
                todo = level
            if not ok: missing.append(f'{c}.{n} {d}')
        self.assertFalse(missing, f'not in {android_jar()}: ' + ', '.join(missing))


if __name__ == '__main__':
    unittest.main()
