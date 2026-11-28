"""The memory pools' chunk bridges (gfx_vk_core.c "Ranges across chunks"), with Vulkan and the hardware buffers mocked.

A pool over the chunk size comes in chunks, each a hardware buffer and a memory object of its own; a range that runs from one chunk into the next is bound
through a sparse buffer over the chunks it spans, bound to their own memory. The production pool table, lookup (pool_find and its caches), pool creation
(pool_add_one), removal (mtl_pool_del) and the bridge code are compiled unchanged (tests/vk_pool_bridges_harness.c) and run case by case: a range inside a
chunk, across one chunk end, over three chunks and into a smaller last one, across chunks of a lazy pool not given its buffer yet, a bridge taken over by a
larger one, the bridges dropped with their pool before its chunks' memory, pools inside pools (has_inner), and the fallbacks without sparse binding. The buffer
copy over them (mtl_sub_copy) too: a source with no GPU buffer is read from the CPU's bytes where they can be read (the guest heap, a module's image, a sparse
pool, a lazy chunk with no buffer, chunks with no bridge, a pool finalized since), and dropped with a [RED] line that says where it is otherwise.
"""
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

from porter.toolchain import find_ndk
sys.path.insert(0, str(Path(__file__).resolve().parent))
import csrc  # noqa: E402

CASES = ('inside', 'cross', 'three', 'lazy', 'remove', 'inner', 'off', 'switch', 'noimport', 'fallbacks', 'copy')


def line(text, head):
    """The one line that starts with head (single-line functions and the header's typedef)"""
    for l in text.splitlines():
        if l.startswith(head): return l + '\n'
    raise csrc.CutError(f'{head!r} not found; the code moved or was renamed: update the cut and the stubs in this test')


def harness():
    core = csrc.read('nxnative/dm/android/gfx_vk_core.c')
    header = csrc.read('nxnative/dm/android/gfx_vk.h')
    parts = {
        'VKPOOL': line(header, 'typedef struct { uint64_t lo, hi; VkBuffer buf;'),
        'TABLE': csrc.between(core, '#define MAXPOOL', 'static int recv_fds('),
        'USAGE': csrc.between(core, 'static const VkBufferUsageFlags POOL_USAGE0', 'static VkResult pool_copied_alloc'),
        'SLAB': csrc.between(core, '#define SLAB_POOL_MAX', 'static slab_t *g_slab['),
        'MEMTYPE': csrc.function(core, 'uint32_t vk_mem_type(uint32_t bits'),
        'WITHIN': csrc.function(core, 'static int pool_within('),
        'LIVE': csrc.between(core, 'enum { PL_OWN, PL_SLAB, PL_COPIED, PL_LAZY };', 'static void pool_add_one(const void *mem, uint64_t size, uint64_t base, uint64_t end, int lazy) {'),
        'ADD': csrc.function(core, 'static void pool_add_one(const void *mem, uint64_t size, uint64_t base, uint64_t end, int lazy) {'),
        'BRIDGES': csrc.between(core, '// Ranges across chunks.', 'void mtl_pool_del(const void *mem) {'),
        'DEL': csrc.function(core, 'void mtl_pool_del(const void *mem) {'),
        'FIND': (csrc.function(core, 'static vkpool_t *pool_find(') + line(core, 'vkpool_t *vk_pool_of(') + line(core, 'vkpool_t *vk_pool_bridge(')
                 + csrc.function(core, 'int vk_buf_at(')
                 + csrc.function(core, 'int mtl_addr(')),
        'FLAGS': csrc.function(core, 'void vk_pool_set_flags('),
        'COPY': csrc.between(core, 'void vk_ubd_read(uint64_t a, uint64_t n, uint8_t *dst);\n', 'void mtl_sub_fill(uint64_t dst, uint64_t n, uint32_t value) {'),
    }
    code = (csrc.REPO / 'tests/vk_pool_bridges_harness.c').read_text(encoding='utf-8')
    for marker, value in parts.items():
        tag = '/* ' + marker + ' */'
        if tag not in code: raise csrc.CutError(f'harness marker {tag} missing')
        code = code.replace(tag, value)
    return code


@unittest.skipUnless(shutil.which('cc'), 'a host C compiler is required')
class PoolBridges(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        ndk, _ = find_ndk()
        headers = next(ndk.glob('toolchains/llvm/prebuilt/*/sysroot/usr/include'), None) if ndk else None
        if not headers or not (headers / 'vulkan/vulkan_android.h').is_file():
            raise unittest.SkipTest('the NDK Vulkan headers are required (vulkan_android.h)')
        cls.tmp = tempfile.TemporaryDirectory(prefix='nx2a-pool-bridges-')
        cls.addClassCleanup(cls.tmp.cleanup)
        folder = Path(cls.tmp.name)
        (folder / 'check.c').write_text(harness(), encoding='utf-8')
        cls.exe = folder / 'check'
        subprocess.run(['cc', '-std=gnu11', '-pthread', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function', '-Wno-unused-parameter', '-Wno-unused-variable',
                        '-Wno-missing-field-initializers', '-Wno-dangling-else', '-idirafter', str(headers), str(folder / 'check.c'), '-o', str(cls.exe)], check=True)

    def run_case(self, case):
        r = subprocess.run([str(self.exe), case], capture_output=True, text=True, timeout=30)
        self.assertEqual(r.returncode, 0, f'case {case}: {r.stdout}{r.stderr}')

    def test_range_inside_a_chunk_makes_no_bridge(self):
        self.run_case('inside')

    def test_range_across_one_chunk_end_is_one_sparse_buffer_over_both_chunks(self):
        self.run_case('cross')

    def test_range_over_three_chunks_and_into_a_smaller_last_one(self):
        self.run_case('three')

    def test_lazy_pool_backs_only_the_chunks_the_range_spans(self):
        self.run_case('lazy')

    def test_pool_removal_frees_its_bridges_before_its_chunks(self):
        self.run_case('remove')

    def test_bridges_carry_has_inner_and_the_pools_flags(self):
        self.run_case('inner')

    def test_without_sparse_binding_ranges_have_no_buffer_as_before(self):
        self.run_case('off')

    def test_switch_turns_bridges_off_without_red(self):
        self.run_case('switch')

    def test_driver_without_hardware_buffer_sparse_import(self):
        self.run_case('noimport')

    def test_misaligned_chunks_refused_binds_and_failed_buffers(self):
        self.run_case('fallbacks')

    def test_buffer_copy_from_memory_with_no_gpu_buffer(self):
        self.run_case('copy')

    def test_every_case_is_run(self):
        names = [n for n in dir(self) if n.startswith('test_') and n != 'test_every_case_is_run']
        self.assertEqual(len(names), len(CASES))


if __name__ == '__main__':
    unittest.main()
