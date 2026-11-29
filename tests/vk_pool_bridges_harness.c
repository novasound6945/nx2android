// Fixture for test_vk_pool_bridges.py: gfx_vk_core.c's pool table, lookups, removal and chunk bridges ("Ranges across chunks") compiled unchanged, with Vulkan
// and the hardware buffers mocked, and the buffer copy that uses them (mtl_sub_copy: a source with no GPU buffer read from the CPU's bytes, vk_buf_why). The markers
// are replaced by the production code; argv[1] names the case. A chunk here is 1 MB and the sparse block 64 KB
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan_core.h>
#include <vulkan/vulkan_android.h>
#include <assert.h>
#include <errno.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef struct AHardwareBuffer AHardwareBuffer;

// the log, kept to look for [RED] lines (BRIDGE_LOG=1 also prints it)
static char g_log[1 << 18]; static size_t g_nlog;
static void log_line(const char *fmt, ...) {
    va_list a; va_start(a, fmt); char b[2048]; int k = vsnprintf(b, sizeof b, fmt, a); va_end(a);
    if (k < 0) return; if ((size_t)k >= sizeof b) k = sizeof b - 1;
    if (getenv("BRIDGE_LOG")) fprintf(stderr, "%s\n", b);
    if (g_nlog + (size_t)k + 2 < sizeof g_log) { memcpy(g_log + g_nlog, b, (size_t)k); g_nlog += (size_t)k; g_log[g_nlog++] = '\n'; g_log[g_nlog] = 0; }
}
#define LOG(...) log_line(__VA_ARGS__)
#define VKLOG(...) LOG("[vk] " __VA_ARGS__)
#define VKCHK(x) assert((x) == VK_SUCCESS)
#define die(...) abort()
static int has_red(void) { return strstr(g_log, "[RED]") != NULL; }

/* VKPOOL */
static struct { VkInstance inst; VkPhysicalDevice pd; VkDevice dev; VkQueue q; VkPhysicalDeviceProperties props; VkPhysicalDeviceMemoryProperties mem; int has_xfb; } V;
pthread_mutex_t g_vk_queue_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t g_lazy_mu = PTHREAD_MUTEX_INITIALIZER, g_nest_mu = PTHREAD_MUTEX_INITIALIZER;
static int g_zcb_dev = 1;   // (vk_init's: sparse binding on the queue)
int g_pool_slots = 1;
static uint64_t g_used_bytes, g_zc_bytes, g_cp_bytes, g_lazy_total, g_now = 1000;
static PFN_vkFlushMappedMemoryRanges vkFlushMappedMemoryRanges; static PFN_vkInvalidateMappedMemoryRanges vkInvalidateMappedMemoryRanges;
enum { VKEV_POOL_ADD = 1, VKEV_POOL_DEL };
static uint64_t pool_ns(void) { return g_now; }
static int mem_diag_on(void) { return 0; }
static int pool_log_on(void) { return 0; }
static int zc_off(void) { return 0; }
static int zc_over(uint64_t size) { (void)size; return 0; }
static uint64_t mtl_last_fence(void) { return 0; }
static void pool_note(int kind, uint64_t bytes, uint64_t ns) { (void)kind; (void)bytes; (void)ns; }
static void vk_ev(int kind, uint64_t a, uint64_t b, uint64_t c) { (void)kind; (void)a; (void)b; (void)c; }
__attribute__((noreturn)) static void vk_device_lost(const char *where, int result) { fprintf(stderr, "device lost: %s %d\n", where, result); abort(); }
int nvn_sparse_address_translate(uint64_t a, uint64_t n, uint64_t *physical) { (void)a; (void)n; (void)physical; return 0; }
/* TABLE */

// handles: buffers 0x10000 + k, memory 0x20000 + k, hardware buffers 0x30000 + k (their allocation sizes in g_ahb_size), fences 0x40000 + k
enum { NH = 4096 };
static uint64_t g_ahb_size[NH]; static int g_nobj;
static int obj_new(void) { assert(g_nobj + 1 < NH); return ++g_nobj; }

// chunks get their buffer as pool_zero_copy gives one: a hardware buffer of their own, imported (memory) and bound (buffer)
static int pool_zero_copy(vkpool_t *p, uint8_t *mem, uint64_t size, int lazy, const void *in) {
    (void)mem; (void)lazy; (void)in; int k = obj_new(); g_ahb_size[k] = size;
    p->buf = (VkBuffer)(uintptr_t)(0x10000 + k); p->mem = (VkDeviceMemory)(uintptr_t)(0x20000 + k); p->ahb = (void *)(uintptr_t)(0x30000 + k); p->zero_copy = 1; return 0;
}
static VkResult pool_copied_alloc(vkpool_t *p, uint64_t size, int cached) { (void)p; (void)size; (void)cached; abort(); }
// a lazy chunk given its buffer at first use (gfx_vk_core.c pool_back, here without the copy): g_back_fail makes it fail (tried again a second later)
static int g_nback, g_back_fail; static uint64_t g_backed[64];
static int pool_back(vkpool_t *p, uint64_t serial) {
    pthread_mutex_lock(&g_lazy_mu);
    assert(p->serial == serial && p->lazy == 1);
    int rc = 0;
    if (g_back_fail) { p->lazy_at = g_now + 1000000000ull; rc = -1; }
    else { pool_zero_copy(p, NULL, p->hi - p->lo, 1, NULL); __atomic_store_n(&p->lazy, 0, __ATOMIC_RELEASE); __atomic_fetch_add(&g_pool_gen, 1, __ATOMIC_RELEASE); assert(g_nback < 64); g_backed[g_nback] = p->lo; }
    g_nback++;
    pthread_mutex_unlock(&g_lazy_mu);
    return rc;
}
// mtl_pool_del's: the pages back to anonymous memory, kept buffers, slab slots (nothing here), and the deferred frees and texel view drops, in order
static void pool_copy_back(vkpool_t *p) { (void)p; }
static void copy_back(uint8_t *mem, uint64_t size) { (void)mem; (void)size; }
static int zcf_put(void *ahb, VkBuffer buf, VkDeviceMemory mem, uint64_t size) { (void)ahb; (void)buf; (void)mem; (void)size; return 0; }
static void AHardwareBuffer_release(void *ahb) { (void)ahb; }
typedef struct { int kind; uint64_t a, b; } freed_t;   // kind 0: a buffer (a) with its memory (b); 1: the texel views of serial a
static freed_t g_freed[256]; static int g_nfreed;
void vk_defer_free_buffer(VkBuffer b, VkDeviceMemory m) { assert(g_nfreed < 256); g_freed[g_nfreed++] = (freed_t){0, (uint64_t)(uintptr_t)b, (uint64_t)(uintptr_t)m}; }
void vk_tbuf_drop_pool(uint64_t serial) { assert(g_nfreed < 256); g_freed[g_nfreed++] = (freed_t){1, serial, 0}; }

/* USAGE */
/* SLAB */
static void slab_give(slab_t *s, uint32_t i, uint64_t fence) { (void)s; (void)i; (void)fence; }
/* MEMTYPE */
/* WITHIN */
/* LIVE */
/* ADD */

// Vulkan: buffers made and destroyed, the sparse binds, fences
typedef struct { VkBuffer b; VkBufferCreateFlags flags; VkDeviceSize size; VkBufferUsageFlags usage; int ahb; int destroyed; } made_t;
static made_t g_made[64]; static int g_nmade, g_create_fail, g_fences, g_fences_waited, g_fences_destroyed, g_binds; static uint64_t g_align = 0x10000;
static VkResult g_bind_result = VK_SUCCESS; static uint32_t g_ext_features = VK_EXTERNAL_MEMORY_FEATURE_IMPORTABLE_BIT;
static struct { VkBuffer b; uint32_t n; VkSparseMemoryBind m[64]; } g_bind;
static made_t *made(VkBuffer b) { for (int i = 0; i < g_nmade; i++) if (g_made[i].b == b) return &g_made[i]; return NULL; }
static VkResult vkCreateBuffer(VkDevice d, const VkBufferCreateInfo *ci, const VkAllocationCallbacks *a, VkBuffer *out) {
    (void)d; (void)a; assert(ci->sType == VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO && ci->sharingMode == VK_SHARING_MODE_EXCLUSIVE);
    if (g_create_fail) return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    const VkExternalMemoryBufferCreateInfo *e = ci->pNext; int ahb = e && e->sType == VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO && e->handleTypes == VK_EXTERNAL_MEMORY_HANDLE_TYPE_ANDROID_HARDWARE_BUFFER_BIT_ANDROID;
    assert(g_nmade < 64); *out = (VkBuffer)(uintptr_t)(0x10000 + obj_new()); g_made[g_nmade++] = (made_t){*out, ci->flags, ci->size, ci->usage, ahb, 0}; return VK_SUCCESS;
}
static void vkDestroyBuffer(VkDevice d, VkBuffer b, const VkAllocationCallbacks *a) { (void)d; (void)a; made_t *m = made(b); assert(m && !m->destroyed); m->destroyed = 1; }
static void vkGetBufferMemoryRequirements(VkDevice d, VkBuffer b, VkMemoryRequirements *r) {
    (void)d; made_t *m = made(b); assert(m && (m->flags & VK_BUFFER_CREATE_SPARSE_BINDING_BIT));
    r->alignment = g_align; r->size = (m->size + g_align - 1) / g_align * g_align; r->memoryTypeBits = 0x3;
}
static VkResult vkGetAndroidHardwareBufferPropertiesANDROID(VkDevice d, const struct AHardwareBuffer *h, VkAndroidHardwareBufferPropertiesANDROID *p) {
    (void)d; uintptr_t k = (uintptr_t)h - 0x30000; assert(p->sType == VK_STRUCTURE_TYPE_ANDROID_HARDWARE_BUFFER_PROPERTIES_ANDROID && k > 0 && k < NH && g_ahb_size[k]);
    p->allocationSize = g_ahb_size[k]; p->memoryTypeBits = 0x2; return VK_SUCCESS;
}
static VkResult vkCreateFence(VkDevice d, const VkFenceCreateInfo *ci, const VkAllocationCallbacks *a, VkFence *f) { (void)d; (void)ci; (void)a; *f = (VkFence)(uintptr_t)(0x40000 + ++g_fences); return VK_SUCCESS; }
static uintptr_t g_signalled;
static VkResult vkWaitForFences(VkDevice d, uint32_t n, const VkFence *f, VkBool32 all, uint64_t t) { (void)d; (void)all; (void)t; assert(n == 1 && (uintptr_t)f[0] == g_signalled); g_fences_waited++; return VK_SUCCESS; }
static void vkDestroyFence(VkDevice d, VkFence f, const VkAllocationCallbacks *a) { (void)d; (void)f; (void)a; g_fences_destroyed++; }
static VKAPI_ATTR VkResult VKAPI_CALL mock_bind(VkQueue q, uint32_t n, const VkBindSparseInfo *si, VkFence f) {
    assert(q == V.q && n == 1 && si->sType == VK_STRUCTURE_TYPE_BIND_SPARSE_INFO && si->bufferBindCount == 1 && !si->imageBindCount && !si->imageOpaqueBindCount && !si->waitSemaphoreCount && !si->signalSemaphoreCount && f);
    assert(pthread_mutex_trylock(&g_vk_queue_mu) == EBUSY);   // (the queue's lock held around it)
    made_t *m = made(si->pBufferBinds[0].buffer); assert(m && m->ahb && m->flags == VK_BUFFER_CREATE_SPARSE_BINDING_BIT && si->pBufferBinds[0].bindCount <= 64);
    g_bind.b = si->pBufferBinds[0].buffer; g_bind.n = si->pBufferBinds[0].bindCount; memcpy(g_bind.m, si->pBufferBinds[0].pBinds, g_bind.n * sizeof *g_bind.m); g_binds++;
    if (g_bind_result == VK_SUCCESS) g_signalled = (uintptr_t)f;
    return g_bind_result;
}
static VKAPI_ATTR void VKAPI_CALL mock_ext_props(VkPhysicalDevice pd, const VkPhysicalDeviceExternalBufferInfo *i, VkExternalBufferProperties *p) {
    assert(pd == V.pd && i->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_BUFFER_INFO && i->flags == VK_BUFFER_CREATE_SPARSE_BINDING_BIT && i->handleType == VK_EXTERNAL_MEMORY_HANDLE_TYPE_ANDROID_HARDWARE_BUFFER_BIT_ANDROID);
    assert(p->sType == VK_STRUCTURE_TYPE_EXTERNAL_BUFFER_PROPERTIES && (i->usage & VK_BUFFER_USAGE_STORAGE_BUFFER_BIT));
    p->externalMemoryProperties.externalMemoryFeatures = g_ext_features; p->externalMemoryProperties.compatibleHandleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_ANDROID_HARDWARE_BUFFER_BIT_ANDROID;
}
static PFN_vkVoidFunction vkGetDeviceProcAddr(VkDevice d, const char *n) { assert(d == V.dev); return !strcmp(n, "vkQueueBindSparse") ? (PFN_vkVoidFunction)mock_bind : NULL; }
static PFN_vkVoidFunction p_vkGetInstanceProcAddr(VkInstance i, const char *n) { assert(i == V.inst); return !strcmp(n, "vkGetPhysicalDeviceExternalBufferProperties") ? (PFN_vkVoidFunction)mock_ext_props : NULL; }

/* BRIDGES */
/* DEL */
/* FIND */
/* FLAGS */

// mtl_sub_copy's surroundings: where guest memory is (a heap, the guest's address space, a module's image, a sparse virtual pool), and what it records, in order
// (R vk_cpu_ready, L the pass ended and the uniform updates landed, S scratch taken, U the bytes read into it, B a full barrier, C the copy, W the GPU write noted)
static uint64_t g_heap_lo, g_heap_hi, g_as_lo, g_as_hi, g_mod_lo, g_mod_hi, g_sparse_lo, g_sparse_hi;
int dm_guest_readable(uint64_t a, size_t n) { return a >= g_heap_lo && a + n <= g_heap_hi ? 1 : 0; }
int dm_guest_as_contains(uintptr_t a) { return a >= g_as_lo && a < g_as_hi; }
void dm_guest_write_prepare(void *a, size_t n) { (void)a; (void)n; }   // (mtl_sub_copy's copy into a chunk with no buffer yet writes the game's memory: not reached here, whose pools are not mapped)
const char *dm_module_at(uint64_t a, size_t n) { return a >= g_mod_lo && a + n <= g_mod_hi ? "main" : NULL; }
const void *nvn_sparse_address_pool(uint64_t a, uint64_t n) { return a >= g_sparse_lo && a + n <= g_sparse_hi ? (const void *)(uintptr_t)1 : NULL; }
static char g_seq[512]; static int g_nseq;
static void seq(char c) { assert(g_nseq + 1 < (int)sizeof g_seq); g_seq[g_nseq++] = c; g_seq[g_nseq] = 0; }
static void seq_reset(void) { g_nseq = 0; g_seq[0] = 0; }
static uint64_t g_ready_a, g_read_a, g_wrote_a, g_wrote_n;
#define SCRATCH ((VkBuffer)(uintptr_t)0x5000)
#define MAIN_CB ((VkCommandBuffer)(uintptr_t)0x77)
void vk_cpu_ready(uint64_t a, uint64_t n) { seq('R'); g_ready_a = a; }
static void vk_end_pass_land(void) { seq('L'); }
static VkCommandBuffer vk_cmd(void) { return MAIN_CB; }
static uint8_t g_scr[1 << 16]; static uint8_t *g_scr_last;
static void *vk_scratch(VkDeviceSize n, VkDeviceSize align, VkBuffer *buf, VkDeviceSize *off) { assert(n <= sizeof g_scr - 64 && align == 16); seq('S'); *buf = SCRATCH; *off = 64; return g_scr_last = g_scr + 64; }
void vk_ubd_read(uint64_t a, uint64_t n, uint8_t *dst) { seq('U'); g_read_a = a; assert(dst == g_scr_last); memset(dst, 0xab, n); }
static void vk_img_barrier_all(VkCommandBuffer cb) { assert(cb == MAIN_CB); seq('B'); }
static struct { VkBuffer s, d; VkBufferCopy r; int n; } g_cp;
static void vkCmdCopyBuffer(VkCommandBuffer cb, VkBuffer s, VkBuffer d, uint32_t n, const VkBufferCopy *r) { assert(cb == MAIN_CB && n == 1); seq('C'); g_cp.s = s; g_cp.d = d; g_cp.r = r[0]; g_cp.n++; }
void vk_gpu_wrote(uint64_t a, uint64_t n) { seq('W'); g_wrote_a = a; g_wrote_n = n; }
/* COPY */

// ---- the cases ----
enum { C = 0x100000 };   // the chunk size of these pools
static const uint64_t B = 0x7975000000ull, POOL = 0x380000;   // a pool of 3.5 MB: chunks of 1, 1, 1 and 0.5 MB
static void make_pool(uint64_t base, uint64_t size, int lazy) { for (uint64_t o = 0; o < size; o += C) pool_add_one((const void *)(uintptr_t)(base + o), size - o < C ? size - o : C, base, base + size, lazy); }
static vkpool_t *chunk(uint64_t base, int i) { for (int j = 0; j < g_npool; j++) if (g_pool[j].base == base && g_pool[j].lo == base + (uint64_t)i * C) return &g_pool[j]; abort(); }
static int live_bridges(void) { int n = 0; for (int j = 0; j < g_nzcb; j++) n += g_zcb_live[j] == 1; return n; }
static int all_slots_free(void) { for (int j = 0; j < ZCB_MAX; j++) if (g_zcb_live[j]) return 0; return 1; }
static void bound(int i, uint64_t ro, uint64_t size, const vkpool_t *c) {   // bind i of the last vkQueueBindSparse: that chunk's own memory at its place
    assert((uint32_t)i < g_bind.n); const VkSparseMemoryBind *m = &g_bind.m[i];
    assert(m->resourceOffset == ro && m->size == size && m->memory == c->mem && m->memoryOffset == c->boff && !m->flags);
}
static void check_bridge(const vkpool_t *z, uint64_t lo, uint64_t hi) {
    assert(z && z->lo == lo && z->hi == hi && z->base == B && z->end == B + POOL && z->zero_copy && !z->lazy && !z->boff && !z->shadow && !z->slab && z->used);
    made_t *m = made(z->buf); assert(m && !m->destroyed && m->ahb && m->flags == VK_BUFFER_CREATE_SPARSE_BINDING_BIT && m->size == hi - lo);
    assert((m->usage & VK_BUFFER_USAGE_STORAGE_BUFFER_BIT) && (m->usage & VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT) && (m->usage & VK_BUFFER_USAGE_VERTEX_BUFFER_BIT) && (m->usage & VK_BUFFER_USAGE_INDEX_BUFFER_BIT));
    assert(g_bind.b == z->buf && g_fences_waited == g_binds && g_fences_destroyed == g_fences);
    for (int j = 0; j < g_npool; j++) assert(g_pool[j].serial != z->serial);
}

static void case_inside(void) {
    make_pool(B, POOL, 0);
    vkpool_t *p = vk_pool_of(B + 0x100, 0x1000); assert(p == chunk(B, 0) && p->buf);
    assert(vk_pool_of(B + C + 0x10, C - 0x10) == chunk(B, 1) && vk_pool_of(B + 3 * C, POOL - 3 * C) == chunk(B, 3));
    VkBuffer b; VkDeviceSize o; assert(vk_buf_at(B + 2 * C + 8, 16, &b, &o) && b == chunk(B, 2)->buf && o == 8);
    assert(!g_nmade && !g_binds && !has_red() && !strstr(g_log, "sparse"));   // (no range across chunks: not even the sparse check)
}
static void case_cross(void) {
    make_pool(B, POOL, 0);
    uint64_t a = B + C - 0x100; vkpool_t *z = vk_pool_of(a, 0x400);
    check_bridge(z, B, B + 2 * C); assert(g_nmade == 1 && g_binds == 1 && g_bind.n == 2);
    bound(0, 0, C, chunk(B, 0)); bound(1, C, C, chunk(B, 1));
    // the same range again, another across the same end and one over both chunks whole: the same bridge, nothing more made
    assert(vk_pool_of(a, 0x400) == z && vk_pool_of(B + C - 8, 16) == z && vk_pool_of(B, 2 * C) == z && g_nmade == 1 && g_binds == 1);
    assert(vk_pool_bridge(B + C - 0x40, 0x80) == z && g_nmade == 1);   // (the replay's lookup for a range it found across a chunk end: the same)
    VkBuffer b; VkDeviceSize o; assert(vk_buf_at(a, 0x400, &b, &o) && b == z->buf && o == C - 0x100);
    // a range inside one chunk: that chunk's buffer or the bridge's, the same memory at the same offset
    { vkpool_t *p = vk_pool_of(B + C + 0x200, 0x100); assert(p == chunk(B, 1) || p == z); assert(vk_buf_at(B + C + 0x200, 0x100, &b, &o) && (b == chunk(B, 1)->buf ? o == 0x200 : b == z->buf && o == C + 0x200)); }
    // the GPU's view: the CPU address of a range across chunks is the chunk's (mtl_addr), whether or not a bridge holds it
    void *cpu; uint64_t co; assert(mtl_addr(a, 0x400, &cpu, &co) && cpu == (void *)(uintptr_t)B && co == C - 0x100);
    assert(!mtl_addr(B + POOL - 0x10, 0x20, &cpu, &co));   // (past the pool's end: none)
    assert(!has_red() && strstr(g_log, "bound as one sparse buffer") && strstr(g_log, "bound through sparse buffers over the chunks"));
    // the next chunk end (1|2): a span that meets the bridge over 0-1 takes it over, one bridge over 0-2; the old one is retired, its buffer kept
    vkpool_t *z2 = vk_pool_of(B + 2 * C - 0x10, 0x20);
    check_bridge(z2, B, B + 3 * C); assert(z2 != z && g_nmade == 2 && g_bind.n == 3 && live_bridges() == 1);
    bound(0, 0, C, chunk(B, 0)); bound(1, C, C, chunk(B, 1)); bound(2, 2 * C, C, chunk(B, 2));
    assert(!made(z->buf)->destroyed && g_zcb_live[z - g_zcb] == 2 && vk_pool_of(a, 0x400) == z2);   // (the old range: the new bridge)
    assert(g_zcb_va == 5 * C && !has_red());
}
static void case_three(void) {
    make_pool(B, POOL, 0);
    vkpool_t *z = vk_pool_of(B + C / 2, 2 * C);   // chunks 0, 1 and 2
    check_bridge(z, B, B + 3 * C); assert(g_nmade == 1 && g_bind.n == 3);
    bound(0, 0, C, chunk(B, 0)); bound(1, C, C, chunk(B, 1)); bound(2, 2 * C, C, chunk(B, 2));
    // into the pool's last chunk, half a chunk: one bridge over all four, the last bind running to the buffer's end
    vkpool_t *z2 = vk_pool_of(B + 3 * C - 0x100, 0x200);
    check_bridge(z2, B, B + POOL); assert(g_nmade == 2 && g_bind.n == 4 && live_bridges() == 1);
    bound(3, 3 * C, POOL - 3 * C, chunk(B, 3));
    assert(vk_pool_of(B, POOL) == z2 && !has_red());
}
static void case_lazy(void) {
    make_pool(B, POOL, 1);
    for (int i = 0; i < 4; i++) assert(chunk(B, i)->lazy == 1 && !chunk(B, i)->buf);
    vkpool_t *z = vk_pool_of(B + 2 * C - 0x100, 0x200);   // across 1|2: those two are given their buffer, 0 and 3 stay the game's pages
    assert(g_nback == 2 && g_backed[0] == B + C && g_backed[1] == B + 2 * C);
    assert(chunk(B, 0)->lazy == 1 && chunk(B, 3)->lazy == 1 && !chunk(B, 1)->lazy && !chunk(B, 2)->lazy);
    check_bridge(z, B + C, B + 3 * C); assert(g_bind.n == 2); bound(0, 0, C, chunk(B, 1)); bound(1, C, C, chunk(B, 2));
    assert(!has_red() && strstr(g_log, "(2 of them given their buffer for it"));
    // a lazy pool whose chunk cannot be given its buffer (now): no bridge, the range has none ([RED]), and no try before the second is up
    static const uint64_t B2 = 0x7990000000ull;
    make_pool(B2, POOL, 1); g_back_fail = 1; int before = g_nback, made_before = g_nmade;
    assert(!vk_pool_of(B2 + C - 0x100, 0x200) && g_nback == before + 1 && g_nmade == made_before && strstr(g_log, "no buffer for them"));
    assert(!vk_pool_of(B2 + C - 0x100, 0x200) && g_nback == before + 1);
    g_back_fail = 0; g_now += 2000000000ull;   // a second later it works
    vkpool_t *z2 = vk_pool_of(B2 + C - 0x100, 0x200); assert(z2 && z2->lo == B2 && z2->hi == B2 + 2 * C && g_nback == before + 3);
}
static void case_remove(void) {
    make_pool(B, POOL, 0);
    static const uint64_t B2 = 0x7990000000ull; make_pool(B2, POOL, 0);
    vkpool_t *z = vk_pool_of(B + C - 0x100, 0x200), *z2 = vk_pool_of(B + 2 * C - 0x100, 0x200), *o = vk_pool_of(B2 + C - 0x100, 0x200);   // z2 takes z over
    assert(z && z2 && o && z2 != z && live_bridges() == 2);
    VkBuffer zb = z->buf, z2b = z2->buf, ob = o->buf; uint64_t zs = z->serial, z2s = z2->serial;
    VkBuffer cb[4]; for (int i = 0; i < 4; i++) cb[i] = chunk(B, i)->buf;
    mtl_pool_del((const void *)(uintptr_t)B);
    // both bridges (the live one and the one it took over) go first: their texel views, then their buffers (no memory of their own), then the chunks'
    int first_chunk = -1, seen = 0;
    for (int i = 0; i < g_nfreed; i++) {
        const freed_t *f = &g_freed[i];
        if (f->kind == 0 && (f->a == (uint64_t)(uintptr_t)zb || f->a == (uint64_t)(uintptr_t)z2b)) {
            assert(!f->b && first_chunk < 0 && i > 0 && g_freed[i - 1].kind == 1 && (g_freed[i - 1].a == zs || g_freed[i - 1].a == z2s)); seen++; }
        for (int k = 0; k < 4; k++) if (f->kind == 0 && f->a == (uint64_t)(uintptr_t)cb[k] && first_chunk < 0) first_chunk = i;
    }
    assert(seen == 2 && first_chunk > 0);
    assert(!made(zb)->destroyed && !made(z2b)->destroyed);   // (destroyed by the deferred free, once the GPU is past them: not here)
    assert(live_bridges() == 1 && g_zcb_va == 2 * C && vk_pool_of(B2 + C - 0x100, 0x200) == o && o->buf == ob);   // the other pool's bridge stays
    assert(!vk_pool_of(B + C - 0x100, 0x200));   // (no pool there now)
    mtl_pool_del((const void *)(uintptr_t)B2);
    assert(all_slots_free() && !g_nzcb && !g_zcb_va && !g_npool && !has_red());
}
static void case_inner(void) {
    make_pool(B, POOL, 0);
    pool_add_one((const void *)(uintptr_t)(B + 0x10000), 0x10000, B + 0x10000, B + 0x20000, 0);   // a pool inside chunk 0
    assert(chunk(B, 0)->has_inner && !chunk(B, 1)->has_inner);
    vkpool_t *z = vk_pool_of(B + C - 0x100, 0x200); assert(z && z->lo == B && z->has_inner);   // its chunk's flag: never answered from the caches
    assert(vk_pool_of(B + C - 0x100, 0x200) == z);   // (found again by the locked search)
    vkpool_t *in = vk_pool_of(B + 0x10100, 0x100); assert(in && in->base == B + 0x10000);   // the inner pool's addresses stay its own
    static const uint64_t B2 = 0x7990000000ull; make_pool(B2, POOL, 0);
    vkpool_t *o = vk_pool_of(B2 + C - 0x100, 0x200); assert(o && !o->has_inner);
    pool_add_one((const void *)(uintptr_t)(B2 + C + 0x10000), 0x10000, B2 + C + 0x10000, B2 + C + 0x20000, 0);   // made after the bridge, inside chunk 1
    assert(o->has_inner && chunk(B2, 1)->has_inner);
    vk_pool_set_flags((const void *)(uintptr_t)B2, 2); assert(o->flags == 2 && chunk(B2, 0)->flags == 2);
    assert(!has_red());
}
static void case_off(void) {
    make_pool(B, POOL, 0);
    g_zcb_dev = 0;   // no sparse binding: no bridge, the range has no buffer as before, said once why
    assert(!vk_pool_of(B + C - 0x100, 0x200) && !vk_pool_of(B + C - 0x100, 0x200) && !g_nmade && !g_binds);
    assert(strstr(g_log, "[RED] [vk] ranges across memory pool chunks get no bridge buffer (the device has no sparse binding") && strstr(g_log, "no buffer for them"));
    char *first = strstr(g_log, "get no bridge buffer"); assert(!strstr(first + 1, "get no bridge buffer"));
    VkBuffer b; VkDeviceSize o; assert(!vk_buf_at(B + C - 0x100, 0x200, &b, &o));
    // the replay's own lookup for such a range (vk_pool_bridge) adds nothing to that count: it counts the range itself (vk_cross; a constant buffer is bound from a copy)
    size_t before = g_nlog; assert(!vk_pool_bridge(B + C - 0x100, 0x200) && !vk_pool_bridge(B + C - 0x80, 0x100) && g_nlog == before);
    assert(vk_buf_at(B + C - 0x100, 0x200, &b, &o) == 0 && strstr(g_log + before, "4 ranges across chunks"));   // (a whole-range lookup still counts: the 4th)
    void *cpu; uint64_t co; assert(mtl_addr(B + C - 0x100, 0x200, &cpu, &co) && cpu == (void *)(uintptr_t)B && co == C - 0x100);
    assert(vk_pool_of(B + 0x100, 0x100) == chunk(B, 0));   // (ranges inside a chunk as ever)
}
static void case_switch(void) {
    make_pool(B, POOL, 0);
    setenv("DM_VK_ZC_BRIDGE", "0", 1);
    assert(!vk_pool_of(B + C - 0x100, 0x200) && !g_nmade && strstr(g_log, "get no bridge buffer (DM_VK_ZC_BRIDGE=0)") && !strstr(g_log, "[RED] [vk] ranges across memory pool chunks get"));
}
static void case_noimport(void) {
    make_pool(B, POOL, 0);
    g_ext_features = 0;   // the driver takes no hardware buffer memory for a sparse buffer
    assert(!vk_pool_of(B + C - 0x100, 0x200) && !g_nmade && strstr(g_log, "binds no hardware buffer memory to a sparse buffer"));
}
static void case_fallbacks(void) {
    make_pool(B, POOL, 0);
    // a chunk in a slab's slot off the sparse block size: no bridge, the buffer made for it destroyed at once (never bound)
    static slab_t sl; int k = obj_new(); g_ahb_size[k] = 8 * C; sl.ahb = (AHardwareBuffer *)(uintptr_t)(0x30000 + k); sl.mem = (VkDeviceMemory)(uintptr_t)(0x20000 + k);
    vkpool_t *c1 = chunk(B, 1); c1->slab = &sl; c1->boff = 0x1000; c1->mem = VK_NULL_HANDLE; c1->ahb = NULL; __atomic_fetch_add(&g_pool_gen, 1, __ATOMIC_RELEASE);
    assert(!vk_pool_of(B + C - 0x100, 0x200) && g_nmade == 1 && g_made[0].destroyed && !g_binds && strstr(g_log, "a chunk off the sparse block size"));
    // on the block size it binds the slab's memory at the slot
    c1->boff = 0x20000; __atomic_fetch_add(&g_pool_gen, 1, __ATOMIC_RELEASE);
    vkpool_t *z = vk_pool_of(B + C - 0x100, 0x200); assert(z && g_bind.n == 2 && g_bind.m[1].memory == sl.mem && g_bind.m[1].memoryOffset == 0x20000 && g_bind.m[1].resourceOffset == C);
    // a bind the driver refuses: none, the buffer destroyed; a buffer it cannot make: none
    g_bind_result = VK_ERROR_OUT_OF_DEVICE_MEMORY; int n = g_nmade;
    assert(!vk_pool_of(B + 3 * C - 0x100, 0x200) && g_nmade == n + 1 && g_made[n].destroyed && strstr(g_log, "vkQueueBindSparse"));
    g_bind_result = VK_SUCCESS; g_create_fail = 1;
    assert(!vk_pool_of(B + 3 * C - 0x100, 0x200) && g_nmade == n + 1 && strstr(g_log, "(vkCreateBuffer"));
    g_create_fail = 0; assert(vk_pool_of(B + 3 * C - 0x100, 0x200));   // (tried again at the next lookup)
}

// buffer copies whose source has no GPU buffer: from the CPU's bytes where it can read them (in command order, after vk_cpu_ready), dropped with a [RED] line that
// says where the range is otherwise; a copy inside the pools as ever
static const char *log_from(size_t at) { return g_log + at; }
static void case_copy(void) {
    make_pool(B, POOL, 0);
    g_heap_lo = 0x7a00000000ull; g_heap_hi = 0x7b00000000ull; g_as_lo = 0x7900000000ull; g_as_hi = 0x7c00000000ull; g_mod_lo = 0x5500000000ull; g_mod_hi = g_mod_lo + 0x100000;
    // inside the pool: the GPU copies between its buffers, nothing read on the CPU's side, nothing logged
    size_t at = g_nlog; seq_reset(); mtl_sub_copy(B + 0x1000, B + 0x2000, 0x100);
    assert(!strcmp(g_seq, "LBCBW") && g_cp.s == chunk(B, 0)->buf && g_cp.d == chunk(B, 0)->buf && g_cp.r.srcOffset == 0x1000 && g_cp.r.dstOffset == 0x2000 && g_cp.r.size == 0x100);
    assert(g_wrote_a == B + 0x2000 && g_wrote_n == 0x100 && g_nlog == at);
    // the source in the guest heap, in no pool (ROMANCE OF THE THREE KINGDOMS 8 REMAKE's 1,024 bytes from 0x7a1e424000): the GPU writes to it waited for, the bytes read
    // into scratch, then copied from there into the pool in command order; a line that says where they were, no [RED]
    const uint64_t S = 0x7a1e424000ull, D = B + 0x67400; at = g_nlog;
    seq_reset(); mtl_sub_copy(S, D, 1024);
    assert(!strcmp(g_seq, "RLSUBCBW") && g_ready_a == S && g_read_a == S && g_cp.s == SCRATCH && g_cp.r.srcOffset == 64 && g_cp.r.size == 1024);
    assert(g_cp.d == chunk(B, 0)->buf && g_cp.r.dstOffset == 0x67400 && g_wrote_a == D && g_wrote_n == 1024 && g_scr[64] == 0xab && g_scr[64 + 1023] == 0xab);
    assert(!has_red() && strstr(log_from(at), "[vk] buffer copy 0x7a1e424000 → 0x7975067400, 1024 bytes: its source is in the guest heap, in no memory pool (the nearest below: 0x7975300000 +0x80000"));
    assert(strstr(log_from(at), "copied from the CPU's bytes (1 copies so far, 1.0 KB)"));
    // a module's image and a sparse virtual pool's pages (read through its page table by vk_ubd_read): the same
    at = g_nlog; seq_reset(); mtl_sub_copy(g_mod_lo + 0x40, D, 64); assert(!strcmp(g_seq, "RLSUBCBW") && strstr(log_from(at), "its source is in a module's image main, in no memory pool (no pool below it)"));
    g_sparse_lo = 0x7b80000000ull; g_sparse_hi = g_sparse_lo + 0x1000000;
    at = g_nlog; seq_reset(); mtl_sub_copy(g_sparse_lo + 0x10, D, 256); assert(!strcmp(g_seq, "RLSUBCBW") && strstr(log_from(at), "its source is in a sparse virtual pool, its pages there not one physical run"));
    // a lazy chunk that could not be given its buffer: its pages are the game's own, read the same way
    static const uint64_t B2 = 0x7990000000ull; make_pool(B2, POOL, 1); g_back_fail = 1;
    at = g_nlog; seq_reset(); mtl_sub_copy(B2 + 0x100, D, 64); g_back_fail = 0;
    assert(!strcmp(g_seq, "RLSUBCBW") && g_read_a == B2 + 0x100 && strstr(log_from(at), "its source is in the memory pool 0x7990000000 +0x380000, its chunk 0x7990000000 +0x100000 without a buffer (lazy, not given one yet)"));
    // a pool finalized since, in the heap: read, with a [RED] line (a command that ran after its pool went)
    static const uint64_t B3 = 0x7a20000000ull; pool_add_one((const void *)(uintptr_t)B3, 0x10000, B3, B3 + 0x10000, 0); mtl_pool_del((const void *)(uintptr_t)B3);
    at = g_nlog; seq_reset(); mtl_sub_copy(B3 + 0x100, D, 16);
    assert(!strcmp(g_seq, "RLSUBCBW") && strstr(log_from(at), "[RED] [vk] buffer copy 0x7a20000100 → 0x7975067400, 16 bytes: its source is in the memory pool 0x7a20000000 +0x10000, finalized in submission 1 (this is 1), in the guest heap; copied"));
    // memory the CPU cannot read, a copy over the cap, a destination with no buffer: dropped, nothing recorded, a [RED] line that says where and why
    int cps = g_cp.n;
    at = g_nlog; seq_reset(); mtl_sub_copy(0x7950000000ull, D, 64);
    assert(!g_nseq && g_cp.n == cps && strstr(log_from(at), "[RED] [vk] buffer copy outside the memory pools (0x7950000000 → 0x7975067400, 64 bytes): its source is in the guest's address space outside its open heap, mapped alias pages and every memory pool (no pool below it); dropped (1 so far)"));
    at = g_nlog; mtl_sub_copy(0x1000, D, 64); assert(!g_nseq && strstr(log_from(at), "its source is outside the guest's address space, every module's image and every memory pool; dropped (2 so far)"));
    at = g_nlog; mtl_sub_copy(B + POOL - 0x10, D, 0x20); assert(!g_nseq && strstr(log_from(at), "its source is from the memory pool 0x7975000000 +0x380000 0x10 bytes past its end, where the CPU cannot read it"));
    static const uint64_t B4 = 0x7960000000ull; pool_add_one((const void *)(uintptr_t)B4, 32u << 20, B4, B4 + (32u << 20), 0);   // (a destination for 16 MB: one chunk of 32)
    at = g_nlog; mtl_sub_copy(g_heap_lo, B4, (16u << 20) + 1);
    assert(!g_nseq && strstr(log_from(at), "its source is in the guest heap, in no memory pool (the nearest below: 0x7990300000 +0x80000, ends 0x6fc80000 before it), over the 16 MB a copy is taken from the CPU's bytes; dropped (4 so far)"));
    at = g_nlog; mtl_sub_copy(B + 0x100, 0x7a30000000ull, 64); assert(!g_nseq && g_cp.n == cps && strstr(log_from(at), "(0x7975000100 → 0x7a30000000, 64 bytes): its destination is in the guest heap, in no memory pool"));
    // the lines after the 8th come at powers of two of the count
    at = g_nlog; for (int i = 0; i < 20; i++) mtl_sub_copy(0x1000, D, 4);
    int lines = 0; for (const char *q = log_from(at); (q = strstr(q, "dropped (")); q++) lines++;
    assert(lines == 4 && strstr(log_from(at), "dropped (8 so far)") && strstr(log_from(at), "dropped (16 so far)") && !strstr(log_from(at), "dropped (17 so far)"));   // (6, 7, 8, 16)
    // across two chunks with no bridge (no sparse binding): the chunks' pages, read the same way
    g_zcb_dev = 0; at = g_nlog; seq_reset(); mtl_sub_copy(B + C - 0x10, D, 0x20);
    assert(!strcmp(g_seq, "RLSUBCBW") && strstr(log_from(at), "its source is across chunks of the memory pool 0x7975000000 +0x380000 with no bridge buffer over them (from its chunk 0x7975000000 +0x100000)"));
}

int main(int argc, char **argv) {
    assert(argc == 2);
    V.inst = (VkInstance)(uintptr_t)1; V.pd = (VkPhysicalDevice)(uintptr_t)2; V.dev = (VkDevice)(uintptr_t)3; V.q = (VkQueue)(uintptr_t)4;
    V.props.limits.sparseAddressSpaceSize = 1ull << 40; V.mem.memoryTypeCount = 2;
    V.mem.memoryTypes[0].propertyFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT; V.mem.memoryTypes[1].propertyFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT | VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT;
    static const struct { const char *name; void (*run)(void); } cases[] = {{"inside", case_inside}, {"cross", case_cross}, {"three", case_three}, {"lazy", case_lazy}, {"remove", case_remove},
        {"inner", case_inner}, {"off", case_off}, {"switch", case_switch}, {"noimport", case_noimport}, {"fallbacks", case_fallbacks}, {"copy", case_copy}};
    for (size_t i = 0; i < sizeof cases / sizeof *cases; i++) if (!strcmp(argv[1], cases[i].name)) { cases[i].run(); return 0; }
    fprintf(stderr, "no case %s\n", argv[1]); return 2;
}
