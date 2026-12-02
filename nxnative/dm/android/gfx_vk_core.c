// Android port, Vulkan backend: device, memory pools, submissions, completion (see gfx_vk.h).
//   Memory pools: NVN gives the GPU the game's own memory (GPU address = CPU address). Each pool's pages are replaced by an AHardwareBuffer mapped at the same
//   address (its dma-buf mmapped MAP_FIXED, contents copied over), and the same AHardwareBuffer is imported as a VkBuffer: the game's pointer is GPU memory,
//   CPU-cached and coherent on Adreno (measured: probes/vkzc.c). A pool the allocator refuses keeps its anonymous pages and gets a GPU copy refreshed before
//   every submission (vk_pools_sync), correct but slow, reported once.
//   Submissions: a ring of slots, each with a command pool (upload + main command buffers), descriptor pools, scratch memory and objects freed once the GPU has
//   passed it. A submission signals a timeline semaphore with its fence; a completion thread waits for it and then applies what the CPU may see of its work
//   (event writes, counter reports), as nvn_mtl.m does in its completion handler.
#define _GNU_SOURCE
#include "gfx_vk.h"
#include "vk_occ.h"
#include "nvn_hmap.h"
#include "nvn_dirty.h"
#include <android/hardware_buffer.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <malloc.h>
#include <stdatomic.h>
#include <string.h>
#include <math.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define VK_DEF(f) PFN_##f f;
VK_FNS(VK_DEF) VK_DEV_FNS(VK_DEF)
static PFN_vkGetInstanceProcAddr p_vkGetInstanceProcAddr;
vkdev_t V;
char g_vk_driver[32] = "VULKAN";   // (gfx_vk.h)
#include "gfx_vk_pipeline_cache.inc"
pthread_mutex_t g_vk_queue_mu = PTHREAD_MUTEX_INITIALIZER;   // VkQueue access is externally synchronized: submissions and presents
static int g_zcb_dev;   // vk_init: sparseBinding is on (en = ff.features) and the queue binds sparse memory: the memory pools' chunk bridges can be made (zcb_ready)

// DM_VK_MEM_DIAG=1 at startup: observe copied-pool costs without changing memory protection or rendering.
static int mem_diag_on(void) {
    static _Thread_local int on = -1;
    if (on < 0) { const char *e = getenv("DM_VK_MEM_DIAG"); on = e && atoi(e); }
    return on;
}
static uint64_t mem_diag_ns(void) {
    struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec;
}
static void mem_diag_zc(unsigned stage, const char *name, uint64_t size, const char *kind, int error) {
    if (!mem_diag_on()) return;
    static _Atomic unsigned seen;
    if (atomic_fetch_or(&seen, 1u << stage) & (1u << stage)) return;
    VKLOG("[memdiag] zero-copy failed at %s: %s=%d, size=%llu, page_size=%d", name, kind, error, (unsigned long long)size, getpagesize());
}
static void mem_diag_note(unsigned phase, uint64_t start, uint64_t bytes) {
    static const char *const names[] = {"completion-wait", "cpu-to-gpu", "gpu-to-cpu", "pool-flush", "pool-invalidate", "merge-scan", "sync-scan", "sync-protect", "sync-upload", "sync-baseline"};
    static _Thread_local struct { uint64_t calls, ns, bytes, last; } stats[10];
    uint64_t end = mem_diag_ns(), elapsed = end - start;
    stats[phase].calls++; stats[phase].ns += elapsed; stats[phase].bytes += bytes;
    if (stats[phase].calls > 3 && end - stats[phase].last < 1000000000ull) return;
    uint64_t faults, preps; nvn_dirty_stats(&faults, &preps);
    // These page counts are process-wide, may overlap other threads, and are not SIGSEGV event counts.
    VKLOG("[memdiag] %s: last %.2f ms / %.2f MiB, mean %.2f ms / %.2f MiB (%llu calls); process fault-released-pages=%llu prep-pages=%llu",
          names[phase], elapsed / 1e6, bytes / 1048576.0, stats[phase].ns / 1e6 / stats[phase].calls,
          stats[phase].bytes / 1048576.0 / stats[phase].calls, (unsigned long long)stats[phase].calls,
          (unsigned long long)faults, (unsigned long long)preps);
    stats[phase].last = end;
}

static void mem_diag_copyback(uint64_t total, uint64_t invalidate, uint64_t calls, uint64_t bytes) {
    static _Thread_local uint64_t n, last, total_ns, invalidate_ns, total_bytes;
    n++; total_ns += total; invalidate_ns += invalidate; total_bytes += bytes;
    uint64_t now = mem_diag_ns(); if (n > 3 && now - last < 1000000000ull) return;
    last = now;
    // Invalidation includes its existing wrapper diagnostics; bytes are logical ranges, not allocation padding.
    VKLOG("[memdiag] copyback-breakdown: last total %.2f ms, invalidate %.2f ms (%.1f%%, %llu calls / %.2f MiB), other %.2f ms; mean total %.2f ms, invalidate %.2f ms (%.1f%%, %.2f MiB), %llu submissions",
        total / 1e6, invalidate / 1e6, total ? 100.0 * invalidate / total : 0.0,
        (unsigned long long)calls, bytes / 1048576.0, (total - invalidate) / 1e6,
        total_ns / 1e6 / n, invalidate_ns / 1e6 / n, total_ns ? 100.0 * invalidate_ns / total_ns : 0.0,
        total_bytes / 1048576.0 / n, (unsigned long long)n);
}

static void mem_diag_baselines(const uint64_t count[4], const uint64_t bytes[4]) {
    static _Thread_local uint64_t calls, last, total_count[4], total_bytes[4];
    for (int i = 0; i < 4; i++) { total_count[i] += count[i]; total_bytes[i] += bytes[i]; }
    uint64_t now = mem_diag_ns(); if (++calls > 3 && now - last < 1000000000ull) return;
    last = now;
    static const char *const names[] = {"resync", "untracked", "incomplete-uncached", "incomplete-other"};
    for (int i = 0; i < 4; i++) VKLOG("[memdiag] baseline-reason %s: last %llu copies / %.2f MiB; total %llu copies / %.2f MiB (%llu syncs)",
        names[i], (unsigned long long)count[i], bytes[i] / 1048576.0, (unsigned long long)total_count[i], total_bytes[i] / 1048576.0, (unsigned long long)calls);
}

uint32_t vk_mem_type(uint32_t bits, VkMemoryPropertyFlags want, VkMemoryPropertyFlags avoid) {
    for (uint32_t i = 0; i < V.mem.memoryTypeCount; i++)
        if ((bits >> i & 1) && (V.mem.memoryTypes[i].propertyFlags & want) == want && !(V.mem.memoryTypes[i].propertyFlags & avoid)) return i;
    for (uint32_t i = 0; i < V.mem.memoryTypeCount; i++) if ((bits >> i & 1) && (V.mem.memoryTypes[i].propertyFlags & want) == want) return i;
    return UINT32_MAX;
}
static void mem_diag_pool(uint64_t size, uint32_t bits, uint32_t selected) {
    if (!mem_diag_on()) return;
    VkMemoryPropertyFlags flags = V.mem.memoryTypes[selected].propertyFlags;
    uint32_t cached = vk_mem_type(bits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT, 0);
    VKLOG("[memdiag] copied buffer %.2f MiB: allowed-types %#x, selected type %u flags %#x (host-cached %s); cached candidate %d (candidate lookup only)",
        size / 1048576.0, bits, selected, flags, flags & VK_MEMORY_PROPERTY_HOST_CACHED_BIT ? "yes" : "no", cached == UINT32_MAX ? -1 : (int)cached);
}

static PFN_vkGetDeviceFaultInfoEXT g_fault_info;   // V.has_fault (vk_device_lost)
static int has_ext(const VkExtensionProperties *e, uint32_t n, const char *name) { for (uint32_t i = 0; i < n; i++) if (!strcmp(e[i].extensionName, name)) return 1; return 0; }
static int is_on(const char *const *on, uint32_t n, const char *name) { for (uint32_t i = 0; i < n; i++) if (!strcmp(on[i], name)) return 1; return 0; }
// a feature struct as vk_init queries it (sType, pNext, then VkBool32s; the largest, descriptor indexing, has 20); featx: its VkBool32s, all off if it is not chained
typedef struct { VkBaseOutStructure h; VkBool32 b[24]; } featx_t;
static VkBool32 *featx(featx_t *x, uint32_t n, VkStructureType s) { static VkBool32 off[24]; for (uint32_t i = 0; i < n; i++) if (x[i].h.sType == s) return x[i].b; return off; }   // (off: only 0 is written to it)

static void completion_start(void);
static void memlog_start(void);
static void slots_init(void);
static VKAPI_ATTR VkBool32 VKAPI_CALL vk_validation_msg(VkDebugUtilsMessageSeverityFlagBitsEXT sev, VkDebugUtilsMessageTypeFlagsEXT type, const VkDebugUtilsMessengerCallbackDataEXT *d, void *u) {
    (void)type; (void)u;   // each distinct message ID logged its first 3 times
    enum { NID = 512 }; static int32_t ids[NID]; static uint8_t cnt[NID]; static int nid; static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
    pthread_mutex_lock(&mu); int k = 0; for (; k < nid; k++) if (ids[k] == d->messageIdNumber) break;
    if (k == nid && nid < NID) ids[nid++] = d->messageIdNumber;
    int show = k < NID && cnt[k] < 3; if (k < NID && cnt[k] < 255) cnt[k]++; pthread_mutex_unlock(&mu);
    if (show) VKLOG("[RED] validation %s: %s", sev & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT ? "error" : "warning", d->pMessage);
    return VK_FALSE;
}

// Whether a driver offers a Vulkan 1.3 GPU (DM_VK_DRIVER: a Turnip built for another Adreno generation loads and then has none)
static int drv_has_gpu(PFN_vkGetInstanceProcAddr g) {
    PFN_vkCreateInstance ci = (PFN_vkCreateInstance)g(NULL, "vkCreateInstance"); VkInstance in; int ok = 0;
    VkApplicationInfo app = {VK_STRUCTURE_TYPE_APPLICATION_INFO, NULL, "dmhost", 1, "nxnative", 1, VK_API_VERSION_1_3};
    VkInstanceCreateInfo ici = {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, NULL, 0, &app, 0, NULL, 0, NULL};
    if (!ci || ci(&ici, NULL, &in)) return 0;
    PFN_vkEnumeratePhysicalDevices ep = (PFN_vkEnumeratePhysicalDevices)g(in, "vkEnumeratePhysicalDevices");
    PFN_vkGetPhysicalDeviceProperties gp = (PFN_vkGetPhysicalDeviceProperties)g(in, "vkGetPhysicalDeviceProperties");
    PFN_vkDestroyInstance di = (PFN_vkDestroyInstance)g(in, "vkDestroyInstance");
    VkPhysicalDevice pd[8]; uint32_t n = 8;
    if (ep && gp && ep(in, &n, pd) >= 0) for (uint32_t i = 0; i < n && !ok; i++) { VkPhysicalDeviceProperties p; gp(pd[i], &p); ok = p.apiVersion >= VK_API_VERSION_1_3;
        VKLOG("DM_VK_DRIVER: %s, Vulkan %u.%u, driver version 0x%x", p.deviceName, VK_API_VERSION_MAJOR(p.apiVersion), VK_API_VERSION_MINOR(p.apiVersion), p.driverVersion); }
    if (di) di(in, NULL);
    return ok;
}

// DM_VK_DRIVER naming a file in the files folder's drivers/ (porter driver --push / --select): a driver to test beside the APK's, which stays the reference. Shared storage is
// mounted noexec, so the file is copied into the app's own storage (DM_INTERNAL: ANativeActivity's internalDataPath, front_android.c) and loaded from there by adrenotools (its
// hooks still from the APK's library folder); the copy is kept while the file's size and modification time stay the same. A name the folder cannot hold (a / or .., not *.so,
// over 100 characters) is not looked for there. 1: the copy is in dir (ending in '/'); 0: no such file, the APK's library as before; -1: the file is there and could not be
// copied (logged): the system's driver, never the APK's under the test's name
static int drv_slot(const char *drv, char *dir, size_t cap) {
    const char *root = getenv("DM_ROOT"), *in = getenv("DM_INTERNAL"); size_t n = strlen(drv); char src[700], dst[700], tmp[720]; struct stat ss, ds;
    if (!root || !*root) return 0;
    if (strchr(drv, '/') || strstr(drv, "..") || n < 4 || n > 100 || strcmp(drv + n - 3, ".so")) {
        VKLOG("[RED] DM_VK_DRIVER %s: not a name the drivers folder takes (no / or .., ending in .so, at most 100 characters): not looked for there", drv); return 0; }
    if ((size_t)snprintf(src, sizeof src, "%s/drivers/%s", root, drv) >= sizeof src || stat(src, &ss) || !S_ISREG(ss.st_mode)) return 0;
    if (!in || !*in || (size_t)snprintf(dir, cap, "%s/drivers/", in) >= cap || (size_t)snprintf(dst, sizeof dst, "%s%s", dir, drv) >= sizeof dst ||
        (size_t)snprintf(tmp, sizeof tmp, "%s.%s.part", dir, drv) >= sizeof tmp) {
        VKLOG("[RED] DM_VK_DRIVER %s: in the drivers folder, but the app's storage is not known: the system's driver instead", drv); return -1; }
    mkdir(dir, 0700);
    if (!stat(dst, &ds) && S_ISREG(ds.st_mode) && ds.st_size == ss.st_size && ds.st_mtim.tv_sec == ss.st_mtim.tv_sec && ds.st_mtim.tv_nsec == ss.st_mtim.tv_nsec) return 1;
    unlink(tmp);   // a copy cut short (read-only once written: it is not opened over)
    int fi = open(src, O_RDONLY | O_CLOEXEC), fo = fi < 0 ? -1 : open(tmp, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0700), err = fi < 0 || fo < 0 ? errno : 0;
    long long got = 0; static char buf[1 << 16];   // (vk_init runs once)
    while (!err) {
        ssize_t r = read(fi, buf, sizeof buf); if (r < 0 && errno == EINTR) continue;
        if (r <= 0) { if (r < 0) err = errno; break; }
        for (ssize_t w = 0; w < r && !err;) { ssize_t k = write(fo, buf + w, (size_t)(r - w)); if (k > 0) w += k; else if (k < 0 && errno != EINTR) err = errno; }
        got += r;
    }
    if (!err && got != (long long)ss.st_size) err = EIO;   // the file changed while it was copied
    struct timespec t[2] = {ss.st_atim, ss.st_mtim};   // its time, which the next start compares
    if (!err && (futimens(fo, t) || fchmod(fo, 0500) || fsync(fo))) err = errno;
    if (fo >= 0 && close(fo) && !err) err = errno;
    if (fi >= 0) close(fi);
    if (!err && rename(tmp, dst)) err = errno;
    if (err) { unlink(tmp); VKLOG("[RED] DM_VK_DRIVER %s: in the drivers folder, but it could not be copied into the app's storage (%s, errno %d): the system's driver instead", drv, dst, err); return -1; }
    VKLOG("DM_VK_DRIVER %s: copied from the drivers folder into the app's storage (%lld bytes)", drv, got);
    return 1;
}

// The frame rate counter's driver row (g_vk_driver), from the driver the quirk table named (g_vk_gpu, vk_driver_kind): "TURNIP 27.0.0", "QCOM 512.676.53",
// a short vendor name or "ID <vendor id>" with the version decoded as the GPU log line does
static void driver_row(void) {
    const char *kind = vk_driver_kind(); uint32_t d = V.props.driverVersion, vid = V.props.vendorID; unsigned mj, mn, pt;
    if (!strcmp(kind, "turnip")) {   // driverInfo ("Mesa 27.0.0-devel (git-2648b2059f)") has the release; the numeric version (26.99.99) is Mesa's encoding of a development build
        for (const char *c = g_vk_gpu.info; *c; c++)
            if (*c >= '0' && *c <= '9' && (c == g_vk_gpu.info || c[-1] < '0' || c[-1] > '9') && sscanf(c, "%u.%u.%u", &mj, &mn, &pt) == 3) {
                snprintf(g_vk_driver, sizeof g_vk_driver, "TURNIP %u.%u.%u", mj, mn, pt); return; }
    }
    const char *nm = !strcmp(kind, "turnip") ? "TURNIP" : vid == 0x5143 ? "QCOM" : vid == 0x13B5 ? "ARM" : vid == 0x1010 ? "IMG" : vid == 0x10DE ? "NVIDIA" : vid == 0x1002 ? "AMD" : vid == 0x8086 ? "INTEL" : NULL;
    if (nm) snprintf(g_vk_driver, sizeof g_vk_driver, "%s %u.%u.%u", nm, d >> 22, d >> 12 & 0x3ff, d & 0xfff);
    else snprintf(g_vk_driver, sizeof g_vk_driver, "ID %04X %u.%u.%u", vid & 0xffff, d >> 22, d >> 12 & 0x3ff, d & 0xfff);
}

#include "fork_vk_bake.inc"   // this fork's: the driver's shader cache on disk and the bake's files
// The GPUs whose Turnip (the APK's, DM_VK_DRIVER) is started with TU_DEBUG=sysmem: Mesa's switch to render without the tiled GMEM path. On the Retroid Pocket Duo's Adreno 722 the
// PurpleVK build breaks tiled rendering: screen-aligned blocks of Unicorn Overlord's 2D backgrounds came out black or showed another block's content (46 of 201 recorded frames;
// with sysmem 0 of 296, at the same 60 fps). The Adreno 740 of the Retroid Pocket 6 is fine. The model is read from /sys/class/kgsl/kgsl-3d0/gpu_model (Adreno722 there).
// DM_VK_TU_SYSMEM_GPUS=<model>[,<model>...] (exact, case-sensitive) replaces the default Adreno722; empty turns it off. Turnip reads TU_DEBUG once per process, at instance
// creation, so this runs before adrenotools loads the library. A TU_DEBUG that is set already is left as it is
static void tu_gpu_rules(void) {
    char model[64]; int fd = open("/sys/class/kgsl/kgsl-3d0/gpu_model", O_RDONLY | O_CLOEXEC); ssize_t n = fd < 0 ? -1 : read(fd, model, sizeof model - 1);
    if (fd >= 0) close(fd);
    if (n < 0) { VKLOG("turnip GPU rules: /sys/class/kgsl/kgsl-3d0/gpu_model not readable (errno %d): none applied", errno); return; }
    while (n > 0 && (model[n - 1] == '\n' || model[n - 1] == '\r' || model[n - 1] == ' ' || model[n - 1] == '\t')) n--;
    model[n] = 0;
    const char *list = getenv("DM_VK_TU_SYSMEM_GPUS"); if (!list) list = "Adreno722";
    int hit = 0; size_t ml = strlen(model);
    for (const char *e = list; *e && !hit;) {
        const char *c = strchr(e, ','); size_t el = c ? (size_t)(c - e) : strlen(e);
        hit = el == ml && !memcmp(e, model, el); e += el + (c ? 1 : 0);
    }
    if (!hit) return;
    const char *tu = getenv("TU_DEBUG");
    if (tu && *tu) { VKLOG("turnip on %s: TU_DEBUG is set already (%s): left as it is", model, tu); return; }
    setenv("TU_DEBUG", "sysmem", 1);
    VKLOG("turnip on %s: TU_DEBUG=sysmem (DM_VK_TU_SYSMEM_GPUS): tiled GMEM rendering left screen-aligned blocks of Unicorn Overlord's 2D backgrounds black on the Retroid Pocket Duo's Adreno 722 (46 of 201 frames; sysmem 0 of 296); DM_VK_TU_SYSMEM_GPUS= (empty) turns it off", model);
}
void vk_init(void) {
    static int done; if (done) return; done = 1;
    vk_mesa_cache_env();
    // DM_VK_DRIVER=<library>: a Vulkan driver the APK carries (Mesa's Turnip for Adreno; porter --vulkan-driver), loaded through libadrenotools (BSD-2-Clause), which the
    // APK carries beside it with its hook libraries: a second copy of the system's loader in a linker namespace of its own, whose driver is this library. The loader keeps
    // making the surface and the swapchain, which Turnip on Android has none of (the platform loader makes them over VK_ANDROID_native_buffer). TOTKDroid, a port of Tears
    // of the Kingdom 1.4.3 that also replays NVN on Vulkan, measured its Great Sky Island forest at GPU 16-17 ms a frame on Turnip on an Adreno 830 (docs/FPS-2026-10-31.md),
    // against 22-27 ms here on Qualcomm's driver. A driver that does not load, or offers no Vulkan 1.3 GPU, leaves the system's. A file of that name in the files folder's
    // drivers/ is loaded instead of the APK's (drv_slot: a test of another driver build without rebuilding the APK)
    const char *drv = getenv("DM_VK_DRIVER"); void *lib = NULL;
    if (drv && *drv) {
        Dl_info di; char dir[512] = "", dirs[520] = "", sdir[600] = "";   // the APK's extracted libraries (mkapk.py: extractNativeLibs), where adrenotools finds its hooks and the driver
        if (dladdr((void *)vk_init, &di) && di.dli_fname && strrchr(di.dli_fname, '/')) {
            snprintf(dir, sizeof dir, "%.*s", (int)(strrchr(di.dli_fname, '/') - di.dli_fname), di.dli_fname); snprintf(dirs, sizeof dirs, "%s/", dir); }
        int slot = drv_slot(drv, sdir, sizeof sdir);   // 1: the drivers folder's, copied into sdir; -1: that one, not copied (logged)
        void *at = slot < 0 ? NULL : dlopen("libadrenotools.so", RTLD_NOW | RTLD_LOCAL);
        void *(*open_vk)(int, int, const char *, const char *, const char *, const char *, const char *, void **) =
            at ? (void *(*)(int, int, const char *, const char *, const char *, const char *, const char *, void **))dlsym(at, "adrenotools_open_libvulkan") : NULL;
        if (slot == 0 && open_vk && *dir) tu_gpu_rules();   // the APK's own driver only: not a drivers/ test driver, not the system's
        if (slot < 0) {}
        else if (!open_vk || !*dir) VKLOG("[RED] DM_VK_DRIVER %s: no libadrenotools in the APK (%s); the system's driver instead", drv, at ? "no adrenotools_open_libvulkan" : dlerror());
        else if (!(lib = open_vk(RTLD_NOW | RTLD_LOCAL, 1 /* ADRENOTOOLS_DRIVER_CUSTOM */, NULL, dir, slot ? sdir : dirs, drv, NULL, NULL)))
            VKLOG("[RED] DM_VK_DRIVER %s: adrenotools could not load it from %s; the system's driver instead", drv, slot ? sdir : dir);
        else if (!(p_vkGetInstanceProcAddr = (PFN_vkGetInstanceProcAddr)dlsym(lib, "vkGetInstanceProcAddr")) || !drv_has_gpu(p_vkGetInstanceProcAddr)) {
            VKLOG("[RED] DM_VK_DRIVER %s: no Vulkan 1.3 GPU through it; the system's driver instead", drv); lib = NULL; }   // (left loaded: a driver does not always unload cleanly)
        else if (slot) VKLOG("Vulkan driver %s through adrenotools from the drivers folder (copied to the app's storage, %s), not the APK's or the system's", drv, sdir);
        else VKLOG("Vulkan driver %s through adrenotools, not the system's (%s)", drv, dir);
    }
    if (!lib) {
        if (!(lib = dlopen("libvulkan.so", RTLD_NOW | RTLD_LOCAL))) die("[vk] libvulkan.so: %s", dlerror());
        p_vkGetInstanceProcAddr = (PFN_vkGetInstanceProcAddr)dlsym(lib, "vkGetInstanceProcAddr");
    }
    vkCreateInstance = (PFN_vkCreateInstance)p_vkGetInstanceProcAddr(NULL, "vkCreateInstance");
    const char *iext[] = {"VK_KHR_surface", "VK_KHR_android_surface", "VK_EXT_debug_utils"};
    VkApplicationInfo app = {VK_STRUCTURE_TYPE_APPLICATION_INFO, NULL, "dmhost", 1, "nxnative", 1, VK_API_VERSION_1_3};
    // DM_VK_VALIDATE=1: Khronos's validation layer, which the APK carries only when built with it (mkapk.py --extra-so); its messages go to the log
    int validate = getenv("DM_VK_VALIDATE") && atoi(getenv("DM_VK_VALIDATE"));
    const char *layers[] = {"VK_LAYER_KHRONOS_validation"};
    VkInstanceCreateInfo ici = {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, NULL, 0, &app, validate ? 1u : 0u, layers, validate ? 3u : 2u, iext};
    VkResult ir = vkCreateInstance(&ici, NULL, &V.inst);
    if (ir && validate) { VKLOG("[RED] validation layer not available (%d): running without it", ir); validate = 0; ici.enabledLayerCount = 0; ici.enabledExtensionCount = 2; ir = vkCreateInstance(&ici, NULL, &V.inst); }
    VKCHK(ir);
    if (validate) {
        PFN_vkCreateDebugUtilsMessengerEXT mk = (PFN_vkCreateDebugUtilsMessengerEXT)p_vkGetInstanceProcAddr(V.inst, "vkCreateDebugUtilsMessengerEXT");
        VkDebugUtilsMessengerCreateInfoEXT mi = {VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT, NULL, 0,
            VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT,
            VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT, vk_validation_msg, NULL};
        VkDebugUtilsMessengerEXT m; if (mk && !mk(V.inst, &mi, NULL, &m)) VKLOG("validation layer on");
    }
#define VK_LOADI(f) f = (PFN_##f)p_vkGetInstanceProcAddr(V.inst, #f);
    VK_FNS(VK_LOADI)
    uint32_t n = 1; VKCHK(vkEnumeratePhysicalDevices(V.inst, &n, &V.pd)); if (!n) die("[vk] no GPU");
    vkGetPhysicalDeviceProperties(V.pd, &V.props); vkGetPhysicalDeviceMemoryProperties(V.pd, &V.mem);
    // the device names itself before any check below can stop: a Moto g 5G 2024's log (Adreno 619) ended at the timeline check with no GPU or driver named.
    // driver: as Qualcomm encodes it (VK_MAKE_VERSION: 512.530.0), with the raw value for other vendors
    { uint32_t d = V.props.driverVersion;
      VKLOG("GPU %s (vendor %#x, device %#x), Vulkan %u.%u.%u, driver %u.%u.%u (%#x)", V.props.deviceName, V.props.vendorID, V.props.deviceID, VK_API_VERSION_MAJOR(V.props.apiVersion),
            VK_API_VERSION_MINOR(V.props.apiVersion), VK_API_VERSION_PATCH(V.props.apiVersion), d >> 22, d >> 12 & 0x3ff, d & 0xfff, d); }
    vk_quirks_init(V.pd, &V.props);   // the driver and its quirk table (gfx_vk_quirks.c), before anything that depends on them
    driver_row();
    uint32_t qn = 0; vkGetPhysicalDeviceQueueFamilyProperties(V.pd, &qn, NULL);
    VkQueueFamilyProperties qp[16]; if (qn > 16) qn = 16; vkGetPhysicalDeviceQueueFamilyProperties(V.pd, &qn, qp);
    V.qf = 0; while (V.qf < qn && (qp[V.qf].queueFlags & (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT)) != (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT)) V.qf++;
    if (V.qf == qn) die("[vk] no graphics + compute queue");
    uint32_t ne = 0; vkEnumerateDeviceExtensionProperties(V.pd, NULL, &ne, NULL);
    VkExtensionProperties *ex = calloc(ne, sizeof *ex); vkEnumerateDeviceExtensionProperties(V.pd, NULL, &ne, ex);
    const char *want[] = {"VK_KHR_swapchain", "VK_ANDROID_external_memory_android_hardware_buffer", "VK_EXT_queue_family_foreign", "VK_EXT_custom_border_color",
                          "VK_EXT_robustness2", "VK_EXT_depth_clip_control", "VK_EXT_provoking_vertex", "VK_EXT_index_type_uint8", "VK_EXT_transform_feedback",
                          "VK_GOOGLE_display_timing"};
    const char *on[64]; uint32_t non = 0;
    for (unsigned i = 0; i < sizeof want / sizeof *want; i++) if (has_ext(ex, ne, want[i])) on[non++] = want[i]; else VKLOG("device has no %s", want[i]);
    // NVN vertex streams step per N instances (gfx_vk_exec.c build_pipeline's divisor state): VK_EXT_vertex_attribute_divisor, or the KHR one (core in Vulkan 1.4, the same
    // structures and type values) on a device that offers only that (the Mali-G715). Not enabled before, while pipelines chained its state all the same (invalid usage)
    const char *div_ext = has_ext(ex, ne, "VK_EXT_vertex_attribute_divisor") ? "VK_EXT_vertex_attribute_divisor" : has_ext(ex, ne, "VK_KHR_vertex_attribute_divisor") ? "VK_KHR_vertex_attribute_divisor" : NULL;
    if (div_ext) on[non++] = div_ext;
    // A Vulkan 1.1 or 1.2 device (Legion Y700 2023, Adreno 730: its stock driver reports 1.1) has what the replay uses from 1.2 / 1.3 as extensions: they are enabled
    // when present, so the features chained below and the functions loaded by their KHR names are valid there. A 1.3 device needs none of them
    int v12 = V.props.apiVersion >= VK_API_VERSION_1_2, v13 = V.props.apiVersion >= VK_API_VERSION_1_3; uint32_t npromo = 0;
    static const char *promo12[] = {"VK_KHR_create_renderpass2", "VK_KHR_imageless_framebuffer", "VK_KHR_image_format_list", "VK_KHR_depth_stencil_resolve", "VK_KHR_timeline_semaphore",
        "VK_KHR_shader_float16_int8", "VK_KHR_8bit_storage", "VK_EXT_descriptor_indexing", "VK_EXT_scalar_block_layout", "VK_KHR_uniform_buffer_standard_layout",
        "VK_KHR_shader_float_controls", "VK_KHR_spirv_1_4", "VK_KHR_vulkan_memory_model", "VK_KHR_separate_depth_stencil_layouts", "VK_EXT_host_query_reset",
        "VK_KHR_sampler_mirror_clamp_to_edge", "VK_KHR_draw_indirect_count", "VK_KHR_buffer_device_address", "VK_EXT_shader_viewport_index_layer", "VK_EXT_sampler_filter_minmax",
        "VK_KHR_shader_subgroup_extended_types", "VK_KHR_shader_atomic_int64", "VK_KHR_driver_properties"};
    static const char *promo13[] = {"VK_EXT_image_robustness", "VK_KHR_dynamic_rendering", "VK_KHR_synchronization2", "VK_EXT_shader_demote_to_helper_invocation",
        "VK_EXT_subgroup_size_control", "VK_KHR_copy_commands2", "VK_KHR_maintenance4", "VK_KHR_format_feature_flags2", "VK_EXT_extended_dynamic_state",
        "VK_KHR_zero_initialize_workgroup_memory", "VK_KHR_shader_terminate_invocation", "VK_EXT_inline_uniform_block", "VK_EXT_pipeline_creation_cache_control",
        "VK_EXT_texel_buffer_alignment", "VK_EXT_4444_formats", "VK_KHR_shader_integer_dot_product", "VK_EXT_private_data"};
    for (unsigned i = 0; !v12 && i < sizeof promo12 / sizeof *promo12 && non < 64; i++) if (has_ext(ex, ne, promo12[i])) { on[non++] = promo12[i]; npromo++; }
    for (unsigned i = 0; !v13 && i < sizeof promo13 / sizeof *promo13 && non < 64; i++) if (has_ext(ex, ne, promo13[i])) { on[non++] = promo13[i]; npromo++; }
    // features: what the replay uses when the device has it. VkPhysicalDeviceVulkan11/12/13Features are valid only on a 1.2 / 1.3 device (a 1.1 driver ignores
    // them and nothing would be enabled); below that, the same features come through Vulkan 1.1's own structs and those of the extensions enabled above (xf)
    static const struct { const char *ext; VkStructureType s; } XF[] = {   // ext NULL: Vulkan 1.1 core, VkPhysicalDeviceVulkan11Features's members
        {NULL, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_16BIT_STORAGE_FEATURES}, {NULL, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MULTIVIEW_FEATURES},
        {NULL, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VARIABLE_POINTERS_FEATURES}, {NULL, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROTECTED_MEMORY_FEATURES},
        {NULL, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SAMPLER_YCBCR_CONVERSION_FEATURES}, {NULL, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_DRAW_PARAMETERS_FEATURES},
        {"VK_KHR_imageless_framebuffer", VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGELESS_FRAMEBUFFER_FEATURES}, {"VK_KHR_timeline_semaphore", VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES},
        {"VK_KHR_shader_float16_int8", VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_FLOAT16_INT8_FEATURES}, {"VK_KHR_8bit_storage", VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_8BIT_STORAGE_FEATURES},
        {"VK_EXT_descriptor_indexing", VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_INDEXING_FEATURES}, {"VK_EXT_scalar_block_layout", VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SCALAR_BLOCK_LAYOUT_FEATURES},
        {"VK_KHR_uniform_buffer_standard_layout", VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_UNIFORM_BUFFER_STANDARD_LAYOUT_FEATURES}, {"VK_KHR_vulkan_memory_model", VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_MEMORY_MODEL_FEATURES},
        {"VK_KHR_separate_depth_stencil_layouts", VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SEPARATE_DEPTH_STENCIL_LAYOUTS_FEATURES}, {"VK_EXT_host_query_reset", VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_HOST_QUERY_RESET_FEATURES},
        {"VK_KHR_buffer_device_address", VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_BUFFER_DEVICE_ADDRESS_FEATURES}, {"VK_KHR_shader_subgroup_extended_types", VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_SUBGROUP_EXTENDED_TYPES_FEATURES},
        {"VK_KHR_shader_atomic_int64", VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_ATOMIC_INT64_FEATURES},   // (mirror clamp, indirect count, minmax, viewport layer: the extension is the feature)
        {"VK_KHR_dynamic_rendering", VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_FEATURES}, {"VK_KHR_synchronization2", VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SYNCHRONIZATION_2_FEATURES},
        {"VK_EXT_shader_demote_to_helper_invocation", VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_DEMOTE_TO_HELPER_INVOCATION_FEATURES}, {"VK_EXT_subgroup_size_control", VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_SIZE_CONTROL_FEATURES},
        {"VK_KHR_maintenance4", VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_4_FEATURES}, {"VK_KHR_zero_initialize_workgroup_memory", VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ZERO_INITIALIZE_WORKGROUP_MEMORY_FEATURES},
        {"VK_KHR_shader_terminate_invocation", VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_TERMINATE_INVOCATION_FEATURES}, {"VK_EXT_inline_uniform_block", VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_INLINE_UNIFORM_BLOCK_FEATURES},
        {"VK_EXT_pipeline_creation_cache_control", VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PIPELINE_CREATION_CACHE_CONTROL_FEATURES}, {"VK_KHR_shader_integer_dot_product", VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_INTEGER_DOT_PRODUCT_FEATURES},
        {"VK_EXT_private_data", VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRIVATE_DATA_FEATURES},
        {"VK_EXT_texel_buffer_alignment", VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TEXEL_BUFFER_ALIGNMENT_FEATURES_EXT}};   // (VK_EXT_image_robustness: robustImageAccess stays off, as on 1.3)
    uint32_t nxf = sizeof XF / sizeof *XF; featx_t xf[sizeof XF / sizeof *XF]; memset(xf, 0, sizeof xf); VkBaseOutStructure *xs = NULL;
    for (int i = (int)nxf - 1; i >= 0; i--) if (XF[i].ext ? is_on(on, non, XF[i].ext) : !v12) { xf[i].h.sType = XF[i].s; xf[i].h.pNext = xs; xs = &xf[i].h; }
    VkPhysicalDeviceVulkan13Features f13 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES, xs};
    VkPhysicalDeviceVulkan12Features f12 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, v13 ? (void *)&f13 : xs};
    VkPhysicalDeviceVulkan11Features f11 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES, &f12};
    VkPhysicalDeviceFeatures2 ff = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, v12 ? (void *)&f11 : xs};
    vkGetPhysicalDeviceFeatures2(V.pd, &ff);
    // without timeline semaphores (Vulkan 1.1 drivers: the Adreno 618 / 619 of 2021, 512.530) each submission signals a fence of a ring instead (slots_init).
    // DM_VK_X_FENCES=1 (start-up): the fences on a device that has them; with DM_VK_X_BC_CPU=1 below, a device of today stands in for those drivers
    { const char *e = getenv("DM_VK_X_FENCES");
      V.has_timeline = (v12 ? f12.timelineSemaphore : featx(xf, nxf, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES)[0]) && !(e && atoi(e)); }
    if (!V.has_timeline) VKLOG("no timeline semaphores (Vulkan 1.2 or VK_KHR_timeline_semaphore): submissions signal fences");
    // dynamic rendering is 1.3 or its extension with the feature on; a loaded pointer does not tell, since the loader hands out a trampoline for core functions the driver lacks
    V.has_dynrender = v13 ? f13.dynamicRendering : featx(xf, nxf, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_FEATURES)[0];
    // imageless framebuffers need render pass 2 (gfx_vk_exec.c rp_get): core in 1.2, else its extension
    V.has_draw_count = v12 ? f12.drawIndirectCount : is_on(on, non, "VK_KHR_draw_indirect_count");
    V.has_imageless = v12 ? f12.imagelessFramebuffer : featx(xf, nxf, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGELESS_FRAMEBUFFER_FEATURES)[0] && is_on(on, non, "VK_KHR_create_renderpass2");
    if (!V.has_imageless && !V.has_dynrender) die("[vk] the device has neither dynamic rendering nor imageless framebuffers with render pass 2: passes cannot be begun");
    if (!v13) VKLOG("Vulkan %u.%u device: %u extensions enabled for the features promoted to 1.2 / 1.3; dynamic rendering %s", VK_API_VERSION_MAJOR(V.props.apiVersion),
                    VK_API_VERSION_MINOR(V.props.apiVersion), npromo, V.has_dynrender ? "yes" : "no (render pass objects only)");
    VkPhysicalDeviceCustomBorderColorFeaturesEXT fcb = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_CUSTOM_BORDER_COLOR_FEATURES_EXT};
    VkPhysicalDeviceRobustness2FeaturesEXT fr2 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ROBUSTNESS_2_FEATURES_EXT, &fcb};
    VkPhysicalDeviceDepthClipControlFeaturesEXT fdc = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DEPTH_CLIP_CONTROL_FEATURES_EXT, &fr2};
    VkPhysicalDeviceIndexTypeUint8FeaturesEXT fu8 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_INDEX_TYPE_UINT8_FEATURES_EXT, &fdc};
    VkPhysicalDeviceTransformFeedbackFeaturesEXT fxf = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TRANSFORM_FEEDBACK_FEATURES_EXT, &fu8};
    VkPhysicalDeviceVertexAttributeDivisorFeaturesEXT fdv = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VERTEX_ATTRIBUTE_DIVISOR_FEATURES_EXT, &fxf};
    VkPhysicalDeviceFeatures2 fx = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &fdv};
    vkGetPhysicalDeviceFeatures2(V.pd, &fx);
    V.has_divisor = div_ext && fdv.vertexAttributeInstanceRateDivisor;
    if (!V.has_divisor) VKLOG("no vertexAttributeInstanceRateDivisor (%s): vertex streams stepping per N > 1 instances are read per instance", div_ext ? div_ext : "no vertex attribute divisor extension");
    else if (div_ext[3] == 'K') {   // the KHR one says whether a draw may start past instance 0 with such a stream (the EXT one always may)
        VkPhysicalDeviceVertexAttributeDivisorPropertiesKHR dvp = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VERTEX_ATTRIBUTE_DIVISOR_PROPERTIES_KHR};
        VkPhysicalDeviceProperties2 p2 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &dvp}; vkGetPhysicalDeviceProperties2(V.pd, &p2);
        VKLOG("%svertex streams stepping per N instances: VK_KHR_vertex_attribute_divisor%s", dvp.supportsNonZeroFirstInstance ? "" : "[RED] ",
              dvp.supportsNonZeroFirstInstance ? "" : ", without supportsNonZeroFirstInstance: a draw with such a stream past instance 0 reads elements counted from instance 0");
    }
    // transform feedback (NVN BeginTransformFeedback; gfx_vk_exec.c xfb_*): Xenoblade Chronicles 3 captures particle state with it
    V.has_xfb = fxf.transformFeedback && has_ext(ex, ne, "VK_EXT_transform_feedback"); fxf.geometryStreams = 0;
    // Graphics pipeline libraries (gfx_vk_exec.c gpl_*): a pipeline met for the first time is linked at the draw from four parts, its two shader parts made beforehand
    // (gfx_vk_exec.c vk_gpl_prepare), and the whole pipeline is compiled in the background to take its place. They need Vulkan 1.3 (extended dynamic state 1 and 2,
    // dynamic rendering), fast linking, and pass with dynamic rendering (a library's render pass would tie its shaders to the pass's formats). DM_VK_GPL=0 (start-up):
    // off, as before; so does DM_VK_RP=1 (render pass objects asked for) and DM_VK_MT_REPLAY (its recorder does not wrap the dynamic-state calls the libraries need)
    VkPhysicalDeviceGraphicsPipelineLibraryFeaturesEXT gplf = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_GRAPHICS_PIPELINE_LIBRARY_FEATURES_EXT};
    VkPhysicalDeviceExtendedDynamicState3FeaturesEXT e3f = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_3_FEATURES_EXT};
    VkPhysicalDeviceGraphicsPipelineLibraryPropertiesEXT gplp = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_GRAPHICS_PIPELINE_LIBRARY_PROPERTIES_EXT};
    int has_gpl = has_ext(ex, ne, "VK_EXT_graphics_pipeline_library") && has_ext(ex, ne, "VK_KHR_pipeline_library"), has_e3 = has_ext(ex, ne, "VK_EXT_extended_dynamic_state3");
    { if (has_gpl) gplf.pNext = has_e3 ? (void *)&e3f : NULL;
      VkPhysicalDeviceFeatures2 fg = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = has_gpl ? (void *)&gplf : has_e3 ? (void *)&e3f : NULL};
      if (has_gpl || has_e3) vkGetPhysicalDeviceFeatures2(V.pd, &fg);
      VkPhysicalDeviceProperties2 pg = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &gplp}; if (has_gpl) vkGetPhysicalDeviceProperties2(V.pd, &pg); }
    { const char *e = getenv("DM_VK_GPL"), *rp = getenv("DM_VK_RP"), *mt = getenv("DM_VK_MT_REPLAY");
      int want = !(e && !atoi(e)), ok = has_gpl && gplf.graphicsPipelineLibrary && gplp.graphicsPipelineLibraryFastLinking && v13 && V.has_dynrender;
      V.gpl_eds3 = has_e3 ? (e3f.extendedDynamicState3DepthClampEnable ? 1 : 0) | (e3f.extendedDynamicState3PolygonMode ? 2 : 0) | (e3f.extendedDynamicState3DepthClipNegativeOneToOne && fdc.depthClipControl && has_ext(ex, ne, "VK_EXT_depth_clip_control") ? 4 : 0) : 0;
      V.gpl_interp = gplp.graphicsPipelineLibraryIndependentInterpolationDecoration;
      const char *why = !want ? "off (DM_VK_GPL=0)" : !has_gpl ? "off (no VK_EXT_graphics_pipeline_library)" : !gplf.graphicsPipelineLibrary ? "off (feature graphicsPipelineLibrary not offered)"
                      : !gplp.graphicsPipelineLibraryFastLinking ? "off (no fast linking)" : !v13 ? "off (not a Vulkan 1.3 device: no extended dynamic state 1 / 2)" : !V.has_dynrender ? "off (no dynamic rendering)"
                      : rp && atoi(rp) ? "off (DM_VK_RP=1: render pass objects)" : mt && atoi(mt) > 0 ? "off (DM_VK_MT_REPLAY)" : "on";
      V.gpl = want && ok && !(rp && atoi(rp)) && !(mt && atoi(mt) > 0);
      if (!V.gpl) V.gpl_eds3 = 0;
      VKLOG("GPL: graphics pipeline library %s, fast linking %s, independent interpolation %s; extended dynamic state 1+2 %s, 3 %s (depth clamp %s, polygon mode %s, depth clip -1..1 %s): %s",
            has_gpl && gplf.graphicsPipelineLibrary ? "yes" : "no", gplp.graphicsPipelineLibraryFastLinking ? "yes" : "no", gplp.graphicsPipelineLibraryIndependentInterpolationDecoration ? "yes" : "no",
            v13 ? "yes (Vulkan 1.3)" : "no", has_e3 ? "yes" : "no", e3f.extendedDynamicState3DepthClampEnable ? "yes" : "no", e3f.extendedDynamicState3PolygonMode ? "yes" : "no",
            e3f.extendedDynamicState3DepthClipNegativeOneToOne ? "yes" : "no", why); }
    if (V.gpl) { on[non++] = "VK_KHR_pipeline_library"; on[non++] = "VK_EXT_graphics_pipeline_library"; if (V.gpl_eds3) on[non++] = "VK_EXT_extended_dynamic_state3"; }
    int rb2_ok = fr2.robustBufferAccess2 && ff.features.robustBufferAccess;
    int robust = 0; { const char *e = getenv("DM_VK_ROBUST"); robust = e ? atoi(e) : 0; }   // DM_VK_ROBUST (start-up, A/B): 1 robust buffer access, 2 also robust image access and robustness2's
    if (robust < 2) { fr2.robustBufferAccess2 = 0; fr2.robustImageAccess2 = 0; }   // nullDescriptor only: unbound slots read 0 without a dummy
    // DM_VK_ROBUST_UBO=1 (start-up, A/B): robustBufferAccess + robustBufferAccess2, so a read past a binding's range gives 0 as on Maxwell (tried for Fire Emblem Engage's
    // battle grass with point lights, 2026-11-16: no change, its light table binding is the whole 20 KB)
    int robust_ubo = 0; { const char *e = getenv("DM_VK_ROBUST_UBO"); if (e && atoi(e) && rb2_ok) { fr2.robustBufferAccess2 = 1; robust_ubo = 1; } }
    VKLOG("robustBufferAccess2: %s", robust_ubo ? "on (DM_VK_ROBUST_UBO)" : rb2_ok ? "off (offered)" : "off (not offered)");
    V.has_custom_border = fcb.customBorderColors && has_ext(ex, ne, "VK_EXT_custom_border_color");
    V.has_robust2 = fr2.nullDescriptor && has_ext(ex, ne, "VK_EXT_robustness2");
    V.has_depth_clip_ctl = fdc.depthClipControl && has_ext(ex, ne, "VK_EXT_depth_clip_control");
    V.has_dtiming = has_ext(ex, ne, "VK_GOOGLE_display_timing");   // frame pacing on the display (gfx_vk_present.c pace_*)
    V.has_bc = ff.features.textureCompressionBC; V.has_astc = ff.features.textureCompressionASTC_LDR; V.has_gs = ff.features.geometryShader;
    V.has_oq_precise = ff.features.occlusionQueryPrecise;   // (enabled with the rest: en = ff.features)
    g_zcb_dev = ff.features.sparseBinding && (qp[V.qf].queueFlags & VK_QUEUE_SPARSE_BINDING_BIT);   // (enabled with the rest) ranges across pool chunks (zcb_ready)
    V.has_nu_img = v12 && f12.shaderSampledImageArrayNonUniformIndexing;   // (enabled below with the rest of f12)
    V.has_hqr = v12 ? f12.hostQueryReset : featx(xf, nxf, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_HOST_QUERY_RESET_FEATURES)[0];   // (checked against the entry point below)
    V.has_gs_pointsize = ff.features.shaderTessellationAndGeometryPointSize;
    { const char *e = getenv("DM_VK_X_BC_CPU"); if (e && atoi(e)) V.has_bc = 0; }   // (start-up) BC textures decoded on the CPU as on a device without them (gfx_vk_tex.c bc_decode)
    V.max_aniso = ff.features.samplerAnisotropy ? fminf(16, V.props.limits.maxSamplerAnisotropy) : 1;
    // subgroups: where the shaders' votes, ballots and shuffles may run; a module whose stage lacks them runs as subgroups of one invocation (gfx_vk_shader.c, spv_one_lane).
    // Turnip lists graphics stages and quad operations only on a GPU with getfiberid (tu_device.cc): the Adreno 7xx have it, the Adreno 650 (a6xx gen3) not (compute alone).
    // DM_VK_SUBGROUP_PIN=<lanes> (start-up): game pipelines' fragment and compute stages run at that subgroup size (VkPipelineShaderStageRequiredSubgroupSizeCreateInfo)
    // where requiredSubgroupSizeStages allows it; by default the driver picks per pipeline (Turnip on Adreno 6xx / 7xx: 64 or 128, only those two stages pinnable)
    { VkPhysicalDeviceTexelBufferAlignmentProperties tba = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TEXEL_BUFFER_ALIGNMENT_PROPERTIES};
      VkPhysicalDeviceSubgroupSizeControlProperties sc = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_SIZE_CONTROL_PROPERTIES};
      VkPhysicalDeviceSubgroupProperties sg = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES, v13 || has_ext(ex, ne, "VK_EXT_subgroup_size_control") ? (void *)&sc : NULL};
      if (v13 || has_ext(ex, ne, "VK_EXT_texel_buffer_alignment")) {
          tba.pNext = (void *)sg.pNext;
          sg.pNext = (void *)&tba;
      }
      VkPhysicalDeviceProperties2 p2 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &sg}; vkGetPhysicalDeviceProperties2(V.pd, &p2);
      int tbuf_feat = v13 || featx(xf, nxf, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TEXEL_BUFFER_ALIGNMENT_FEATURES_EXT)[0];   // on 1.1/1.2 the relaxed offsets are valid only with the feature enabled (VUID-VkBufferViewCreateInfo-offset-02749); without it V.tbuf_* stay 0 and minTexelBufferOffsetAlignment applies
      if (tbuf_feat) {
          V.tbuf_align_uniform = tba.uniformTexelBufferOffsetAlignmentBytes;
          V.tbuf_single_uniform = tba.uniformTexelBufferOffsetSingleTexelAlignment;
          V.tbuf_align_storage = tba.storageTexelBufferOffsetAlignmentBytes;
          V.tbuf_single_storage = tba.storageTexelBufferOffsetSingleTexelAlignment;
          VKLOG("texel buffer alignment: uniform %llu B (single: %s), storage %llu B (single: %s), minTexelBufferOffsetAlignment %llu B",
                (unsigned long long)V.tbuf_align_uniform, V.tbuf_single_uniform ? "yes" : "no",
                (unsigned long long)V.tbuf_align_storage, V.tbuf_single_storage ? "yes" : "no",
                (unsigned long long)V.props.limits.minTexelBufferOffsetAlignment);
      }
      int ctl = v13 ? f13.subgroupSizeControl : featx(xf, nxf, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_SIZE_CONTROL_FEATURES)[0];   // (enabled below with the rest of the chain)
      V.sg_size = sg.subgroupSize; V.sg_stages = sg.supportedStages; V.sg_ops = sg.supportedOperations; V.sg_quad_all = sg.quadOperationsInAllStages;
      V.sg_min = sc.minSubgroupSize ? sc.minSubgroupSize : sg.subgroupSize; V.sg_max = sc.maxSubgroupSize ? sc.maxSubgroupSize : sg.subgroupSize; V.sg_maxwgs = sc.maxComputeWorkgroupSubgroups;
      uint32_t pinnable = ctl ? sc.requiredSubgroupSizeStages : 0, st = pinnable & (VK_SHADER_STAGE_FRAGMENT_BIT | VK_SHADER_STAGE_COMPUTE_BIT);
      VKLOG("subgroups: size %u (%u-%u), stages %#x, ops %#x, quad all stages %s, pinnable %#x", V.sg_size, V.sg_min, V.sg_max, V.sg_stages, V.sg_ops, V.sg_quad_all ? "yes" : "no", pinnable);
      const char *e = getenv("DM_VK_SUBGROUP_PIN"); uint32_t pin = e ? (uint32_t)atoi(e) : 0;
      if (pin && (!st || (pin & (pin - 1)) || pin < V.sg_min || pin > V.sg_max)) VKLOG("[RED] DM_VK_SUBGROUP_PIN=%u: the device cannot pin fragment or compute shaders to it (sizes %u-%u, pinnable stages %#x): the driver picks", pin, V.sg_min, V.sg_max, pinnable);
      else if (pin) { V.sg_pin_stages = st; V.sg_pin = (VkPipelineShaderStageRequiredSubgroupSizeCreateInfo){VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_REQUIRED_SUBGROUP_SIZE_CREATE_INFO, NULL, pin};
                      VKLOG("subgroups: stages %#x pinned to %u lanes (DM_VK_SUBGROUP_PIN)", st, pin); } }
    // enable: everything the shaders may use that the device has
    VkPhysicalDeviceFeatures en = ff.features; en.robustBufferAccess = (VkBool32)robust_ubo; en.shaderFloat64 = 0;
    // DM_VK_ROBUST=1 (start-up, A/B): robust buffer access, so a buffer, texel buffer or vertex read past its range reads 0 instead of faulting the GPU (a device lost)
    if (robust && ff.features.robustBufferAccess) { en.robustBufferAccess = 1; VKLOG("robust buffer access on (DM_VK_ROBUST)%s", robust >= 2 ? ", with robust image access and robustness2 where the device has them" : ""); }
    else if (!robust_ubo) fr2.robustBufferAccess2 = 0;   // (robustBufferAccess2 needs robustBufferAccess; DM_VK_ROBUST_UBO turned both on)
    f12.bufferDeviceAddressCaptureReplay = 0; f12.bufferDeviceAddressMultiDevice = 0;
    featx(xf, nxf, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_BUFFER_DEVICE_ADDRESS_FEATURES)[1] = featx(xf, nxf, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_BUFFER_DEVICE_ADDRESS_FEATURES)[2] = 0;   // (its extension's: the same two)
    if (robust < 2) f13.robustImageAccess = 0;
    fcb.pNext = NULL; fr2.pNext = V.has_custom_border ? (void *)&fcb : NULL; fdc.pNext = V.has_robust2 ? (void *)&fr2 : (V.has_custom_border ? (void *)&fcb : NULL);
    fu8.pNext = V.has_depth_clip_ctl ? (void *)&fdc : fdc.pNext;
    fxf.pNext = &fu8;
    VkBaseOutStructure *t = ff.pNext; while (t->pNext) t = t->pNext;   // the queried chain (core / promoted features), then the extensions'
    fdv.pNext = V.has_xfb ? (void *)&fxf : (void *)&fu8;
    t->pNext = V.has_divisor ? (VkBaseOutStructure *)&fdv : V.has_xfb ? (VkBaseOutStructure *)&fxf : (VkBaseOutStructure *)&fu8;
    VkPhysicalDeviceFeatures2 enf = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, ff.pNext, en};
    if (V.gpl) {   // (in front of the chain) the library feature, and only the dynamic states the libraries use
        VkBool32 c = (V.gpl_eds3 & 1) != 0, pm = (V.gpl_eds3 & 2) != 0, cn = (V.gpl_eds3 & 4) != 0;
        memset((uint8_t *)&e3f + offsetof(VkPhysicalDeviceExtendedDynamicState3FeaturesEXT, extendedDynamicState3TessellationDomainOrigin), 0, sizeof e3f - offsetof(VkPhysicalDeviceExtendedDynamicState3FeaturesEXT, extendedDynamicState3TessellationDomainOrigin));
        e3f.extendedDynamicState3DepthClampEnable = c; e3f.extendedDynamicState3PolygonMode = pm; e3f.extendedDynamicState3DepthClipNegativeOneToOne = cn;
        gplf.graphicsPipelineLibrary = VK_TRUE; e3f.pNext = enf.pNext; gplf.pNext = V.gpl_eds3 ? (void *)&e3f : enf.pNext; enf.pNext = &gplf; }
    // VK_EXT_device_fault (vk_device_lost): the driver's account of a device lost, the faulting address and its kind, where the drivers keep one. A device lost
    // was one line ("GPU timeline wait did not complete: -4") with nothing to tell a page fault from a hang (Fire Emblem Engage on Turnip, scene changes).
    // DM_VK_DEVICE_FAULT=0 (start-up): not enabled
    VkPhysicalDeviceFaultFeaturesEXT fdf = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FAULT_FEATURES_EXT};
    { const char *e = getenv("DM_VK_DEVICE_FAULT"); int offered = has_ext(ex, ne, "VK_EXT_device_fault");
      if (offered && !(e && !atoi(e)) && non < 64) { VkPhysicalDeviceFeatures2 fq = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = &fdf}; vkGetPhysicalDeviceFeatures2(V.pd, &fq); }
      V.has_fault = fdf.deviceFault == VK_TRUE;
      if (V.has_fault) { fdf.deviceFaultVendorBinary = VK_FALSE; fdf.pNext = enf.pNext; enf.pNext = &fdf; on[non++] = "VK_EXT_device_fault"; }
      VKLOG("device fault reports (VK_EXT_device_fault): %s", V.has_fault ? "on" : offered ? "offered, not enabled" : "not offered by the driver"); }
    float prio = 1;
    VkDeviceQueueCreateInfo qci = {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, NULL, 0, V.qf, 1, &prio};
    VkDeviceCreateInfo dci = {VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &enf, 0, 1, &qci, 0, NULL, non, on, NULL};
    VKCHK(vkCreateDevice(V.pd, &dci, NULL, &V.dev));
    vkGetDeviceProcAddr = (PFN_vkGetDeviceProcAddr)p_vkGetInstanceProcAddr(V.inst, "vkGetDeviceProcAddr");
#define VK_LOADD(f) f = (PFN_##f)vkGetDeviceProcAddr(V.dev, #f); if (!f) f = (PFN_##f)vkGetDeviceProcAddr(V.dev, #f "KHR"); if (!f) f = (PFN_##f)p_vkGetInstanceProcAddr(V.inst, #f);   // a promoted function by its extension's name (Vulkan 1.1 / 1.2 devices)
    VK_DEV_FNS(VK_LOADD)
    if (V.has_fault && !(g_fault_info = (PFN_vkGetDeviceFaultInfoEXT)vkGetDeviceProcAddr(V.dev, "vkGetDeviceFaultInfoEXT"))) { V.has_fault = 0; VKLOG("[RED] vkGetDeviceFaultInfoEXT did not load: no fault report"); }
    if (!vkResetQueryPool) vkResetQueryPool = (PFN_vkResetQueryPool)vkGetDeviceProcAddr(V.dev, "vkResetQueryPoolEXT");   // (VK_EXT_host_query_reset on a 1.1 device)
    V.has_hqr = V.has_hqr && vkResetQueryPool;
    if (V.gpl && (!vkCmdSetCullMode || !vkCmdSetFrontFace || !vkCmdSetDepthTestEnable || !vkCmdSetDepthWriteEnable || !vkCmdSetDepthCompareOp || !vkCmdSetStencilTestEnable || !vkCmdSetStencilOp || !vkCmdSetDepthBiasEnable)) {
        VKLOG("[RED] GPL: the extended dynamic state 1 / 2 entry points did not load: off"); V.gpl = 0; V.gpl_eds3 = 0; }
    if (!vkCmdSetDepthClampEnableEXT) V.gpl_eds3 &= ~1; if (!vkCmdSetPolygonModeEXT) V.gpl_eds3 &= ~2; if (!vkCmdSetDepthClipNegativeOneToOneEXT) V.gpl_eds3 &= ~4;
    // A driver can report the timeline-semaphore feature (and Vulkan 1.3) and still export no vkWaitSemaphores: the emulator's ranchu / gfxstream driver does
    // (both the device and the instance dispatcher return null for it and for vkGetSemaphoreCounterValue), and the first wait then called address 0
    // (SIGSEGV pc=0, lr=wait_fence+0x70, thread 'dm-vk-complete', South Park: The Stick of Truth). The feature query is not proof the entry points load:
    // without them the fence ring is used for both the submit and the wait, which V.has_timeline decides.
    if (V.has_timeline && (!vkWaitSemaphores || !vkGetSemaphoreCounterValue)) {
        VKLOG("[vk] timeline semaphores reported but vkWaitSemaphores / vkGetSemaphoreCounterValue did not load: submissions signal fences");
        V.has_timeline = 0;
    }
    { void vk_dq_init(void); vk_dq_init(); }   // DM_VK_MT_REPLAY: the vkCmd* calls through the recorder thread (gfx_vk_dq.c)
    vkGetDeviceQueue(V.dev, V.qf, 0, &V.q);
    size_t dn = pcache_load(); free(ex);
    VKLOG("%s, Vulkan %u.%u, driver %#x; timeline semaphores %s, BC %s, ASTC %s, geometry shaders %s, nullDescriptor %s, custom border colours %s, depth clip control %s, transform feedback %s; pipeline cache %zu bytes",
          V.props.deviceName, VK_API_VERSION_MAJOR(V.props.apiVersion), VK_API_VERSION_MINOR(V.props.apiVersion), V.props.driverVersion, V.has_timeline ? "yes" : "no (fences)",
          V.has_bc ? "yes" : "no (decoded on the CPU)", V.has_astc ? "yes" : "no", V.has_gs ? "yes" : "no", V.has_robust2 ? "yes" : "no", V.has_custom_border ? "yes" : "no", V.has_depth_clip_ctl ? "yes" : "no", V.has_xfb ? "yes" : "no", dn);
    if (mem_diag_on()) VKLOG("[memdiag] enabled storage-image features: extended-formats %s, read-without-format %s, write-without-format %s",
        en.shaderStorageImageExtendedFormats ? "yes" : "no", en.shaderStorageImageReadWithoutFormat ? "yes" : "no", en.shaderStorageImageWriteWithoutFormat ? "yes" : "no");
    slots_init();
    completion_start();
    memlog_start();
    { extern int g_vk_early; void crash_handlers_check(const char *when); if (!g_vk_early) crash_handlers_check("after the Vulkan device was made"); }   // (g_vk_early: made for the shader preparation, before the host installs them)   // (again at present 600, gfx_vk_present.c: the shader compiler loads with the first pipelines)
}
const void *vk_sg_pin(VkShaderStageFlagBits stage, const uint32_t *local) {
    if (!(V.sg_pin_stages & stage)) return NULL;
    // a compute workgroup must fit in maxComputeWorkgroupSubgroups subgroups of the pinned size (VUID-VkPipelineShaderStageCreateInfo-pNext-02756): a larger one keeps the driver's size
    if (local && (uint64_t)local[0] * local[1] * local[2] > (uint64_t)V.sg_pin.requiredSubgroupSize * V.sg_maxwgs) return NULL;
    return &V.sg_pin;
}

// ---------------- memory pools ----------------
// DARK SOULS: REMASTERED made more than 4,096 pools within 3 s of boot (FromSoftware's engine gives many resources a small pool of its own: 0x1000, 0x12000 bytes), which stopped it
// with "too many memory pools"; the index (g_pool_ord) is 16-bit, so up to 65,535
#define MAXPOOL 32768
static vkpool_t g_pool[MAXPOOL]; static int g_npool;
static pthread_rwlock_t g_pool_mu = PTHREAD_RWLOCK_INITIALIZER;
static uint32_t g_pool_gen;   // bumped under the write lock when a pool is added or removed: vk_pool_of's per-thread cache holds while it is unchanged
static uint64_t g_pool_serial;   // the last vkpool_t.serial given (pool_add_one, zcb_new; under the write lock)
// The chunk bridges (see "Ranges across chunks"): sparse buffers over the chunks of one pool that a range spans, apart from g_pool, so that every scan of the pool table
// (removal, remaps, pools inside pools, the copied pools' sync) sees chunks only; pool_find looks here only for a range no chunk holds. Changed under the write lock.
// A slot is in use while g_zcb_live says so; a slot that leaves keeps its fields (a pointer the replay was given still names that buffer, freed once the GPU is past
// the open submission) and is taken again only after the others (g_zcb_next)
enum { ZCB_MAX = 256, ZCB_SPAN = 64 };   // bridges live at most; chunks one bridge spans at most
static vkpool_t g_zcb[ZCB_MAX]; static uint8_t g_zcb_live[ZCB_MAX]; static int g_nzcb, g_zcb_next;   // g_nzcb: one past the last slot in use
// g_pool's indices by lo, remade under the write lock whenever a pool is added or removed: vk_pool_of searches it. A linear scan of g_pool behind the per-thread
// cache was 18% of the profiler's samples of Super Mario Bros. Wonder's replay in its first level (a draw looks up more pools than the cache holds); with the
// search its world map's replay took 4.2 ms a frame instead of 4.6-4.9
static uint16_t g_pool_ord[MAXPOOL];
// The index kept in order one pool at a time (sorting it whole at every add is O(n log n) a pool, which thousands of pools made slow): pool k (just appended) goes in at its place
static void pool_ord_insert(int k) {
    int lo = 0, hi = k; uint64_t a = g_pool[k].lo;
    while (lo < hi) { int m = (lo + hi) / 2; if (g_pool[g_pool_ord[m]].lo <= a) lo = m + 1; else hi = m; }
    memmove(g_pool_ord + lo + 1, g_pool_ord + lo, (size_t)(k - lo) * sizeof *g_pool_ord); g_pool_ord[lo] = (uint16_t)k;
}
// pool i removed and the last pool (index g_npool, already decremented) moved into its place: i leaves the index and the moved pool's entry takes index i
static void pool_ord_remove(int i) {
    int n = g_npool + 1, w = 0;
    for (int r = 0; r < n; r++) { uint16_t v = g_pool_ord[r]; if (v == i) continue; g_pool_ord[w++] = v == g_npool ? (uint16_t)i : v; }
}
// The game pools removed last, with the submission open when they went (mtl_pool_del, under the write lock): a buffer copy that finds no buffer for its range says
// when that range was a pool's (vk_buf_why)
enum { POOL_GONE = 32 };
static struct { uint64_t base, end, fence; } g_pool_gone[POOL_GONE]; static unsigned g_npool_gone;
static int recv_fds(int sock, int *fds, int max) {
    char data[4096], ctl[CMSG_SPACE(sizeof(int) * 16)]; struct iovec iov = {data, sizeof data};
    struct msghdr m = {0}; m.msg_iov = &iov; m.msg_iovlen = 1; m.msg_control = ctl; m.msg_controllen = sizeof ctl;
    if (recvmsg(sock, &m, 0) < 0) return -1;
    int n = 0;
    for (struct cmsghdr *c = CMSG_FIRSTHDR(&m); c; c = CMSG_NXTHDR(&m, c))
        if (c->cmsg_level == SOL_SOCKET && c->cmsg_type == SCM_RIGHTS)
            for (size_t i = 0; i < (c->cmsg_len - CMSG_LEN(0)) / sizeof(int) && n < max; i++) fds[n++] = ((int *)CMSG_DATA(c))[i];
    return n;
}
// Extract the mappable dma-buf fd from an AHardwareBuffer's native handle. Adreno sends 1 fd; MediaTek gralloc_extra sends 3 (metadata at 0, dma-buf at 1).
static int ahb_fd(AHardwareBuffer *ahb, int *why) {
    int sv[2], fds[16], nfd = -1;
    if (why) *why = 4;   // the caller's diagnostic stage: 2 socketpair, 3 the handle never arrived, 4 nothing usable came back
    if (!ahb || socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, sv)) { if (why) *why = 2; return -1; }
    if (!AHardwareBuffer_sendHandleToUnixSocket(ahb, sv[0])) nfd = recv_fds(sv[1], fds, 16);
    else if (why) *why = 3;
    close(sv[0]); close(sv[1]);
    if (nfd < 1) return -1;   // (still 4: the receive brought nothing back)
    int pick = -1;
    if (nfd == 1) {
        pick = 0;
    } else {
        int first = -1;   // a dma-buf names itself: prefer it to another mappable fd (an ashmem region also maps read-write on some grallocs)
        for (int i = 0; i < nfd; i++) {
            void *p = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, fds[i], 0);
            if (p == MAP_FAILED) continue;
            munmap(p, 4096);
            if (first < 0) first = i;
            char link[64], tgt[128] = "";
            snprintf(link, sizeof link, "/proc/self/fd/%d", fds[i]);
            ssize_t r = readlink(link, tgt, sizeof tgt - 1);
            if (r > 0) { tgt[r] = 0; if (strstr(tgt, "dmabuf") || strstr(tgt, "gralloc")) { pick = i; break; } }
        }
        if (pick < 0) pick = first;
    }
    if (pick >= 0) {
        static int said;
        if (!said) {
            said = 1;
            char link[64], target[128] = "?";
            snprintf(link, sizeof link, "/proc/self/fd/%d", fds[pick]);
            ssize_t r = readlink(link, target, sizeof target - 1);
            if (r > 0) target[r] = 0;
            VKLOG("hardware buffer handle (%d fd%s): selected fd[%d] (%s)", nfd, nfd == 1 ? "" : "s", pick, target);
        }
    }
    int chosen = pick >= 0 ? fds[pick] : -1;
    for (int i = 0; i < nfd; i++) if (i != pick) close(fds[i]);
    return chosen;
}
static const VkBufferUsageFlags POOL_USAGE0 = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT |
    VK_BUFFER_USAGE_STORAGE_TEXEL_BUFFER_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT |
    VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT;
#define POOL_USAGE (POOL_USAGE0 | (V.has_xfb ? VK_BUFFER_USAGE_TRANSFORM_FEEDBACK_BUFFER_BIT_EXT : 0))   // any pool range may be a transform feedback buffer
static VkResult pool_copied_alloc(vkpool_t *p, uint64_t size, int cached) {
    VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, NULL, 0, size, POOL_USAGE, VK_SHARING_MODE_EXCLUSIVE};
    VkBuffer b; VkResult r = vkCreateBuffer(V.dev, &bi, NULL, &b); if (r) return r;
    VkMemoryRequirements req; vkGetBufferMemoryRequirements(V.dev, b, &req);
    uint32_t type = vk_mem_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
        (cached ? VK_MEMORY_PROPERTY_HOST_CACHED_BIT : VK_MEMORY_PROPERTY_HOST_COHERENT_BIT), 0);
    if (type == UINT32_MAX) { vkDestroyBuffer(V.dev, b, NULL); return VK_ERROR_FEATURE_NOT_PRESENT; }
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, req.size, type};
    VkDeviceMemory m; r = vkAllocateMemory(V.dev, &ai, NULL, &m);
    if (r) { vkDestroyBuffer(V.dev, b, NULL); return r; }
    void *map; r = vkBindBufferMemory(V.dev, b, m, 0);
    if (!r) r = vkMapMemory(V.dev, m, 0, VK_WHOLE_SIZE, 0, &map);
    if (r) { vkDestroyBuffer(V.dev, b, NULL); vkFreeMemory(V.dev, m, NULL); return r; }
    p->buf = b; p->mem = m; p->shadow = map;
    p->noncoherent = !(V.mem.memoryTypes[type].propertyFlags & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    mem_diag_pool(size, req.memoryTypeBits, type); return VK_SUCCESS;
}
static void pool_cache_sync(vkpool_t *p, int invalidate, uint64_t lo, uint64_t hi) {
    if (!p->noncoherent) return;
    // Each pool owns/maps its allocation; round cache ranges out to whole atoms.
    VkMappedMemoryRange range = {VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE, NULL, p->mem, 0, VK_WHOLE_SIZE};
    uint64_t atom = V.props.limits.nonCoherentAtomSize, size = p->hi - p->lo;
    range.offset = lo - lo % atom;
    uint64_t pad = (atom - hi % atom) % atom;
    // Use the allocation's end at the pool tail; subtract before rounding to avoid overflow.
    if (hi < size && pad < size - hi) range.size = hi + pad - range.offset;
    int diag = mem_diag_on(); uint64_t t = diag ? mem_diag_ns() : 0;
    if (invalidate) { VKCHK(vkInvalidateMappedMemoryRanges(V.dev, 1, &range)); }
    else { VKCHK(vkFlushMappedMemoryRanges(V.dev, 1, &range)); }
    if (diag) mem_diag_note(invalidate ? 4 : 3, t, range.size == VK_WHOLE_SIZE ? p->hi - p->lo - range.offset : range.size);
}
// Freed zero-copy pools' buffers, kept for the next pool of the same size (DM_VK_POOL_REUSE=0 turns it off): a pool made from one skips the hardware buffer's
// allocation (a binder call to the allocator service) and the driver's import, which took Pokémon Scarlet's three loading threads ~130 + ~100 ms each while a thrown
// ball's capture assets load (they drop old pools as they make new ones; the game waits on them, frames of 100-220 ms), and a pool dropped from a game thread no longer
// waits for the GPU (df_add outside a submission waits for every submission so far). An entry is taken only once the GPU has passed the submission open or next when
// it was kept; the oldest the GPU is done with make room
typedef struct { AHardwareBuffer *ahb; VkBuffer buf; VkDeviceMemory mem; uint64_t size, fence; } zcfree_t;
enum { ZCF_N = 128 };
#define ZCF_BYTES (384ull << 20)
static zcfree_t g_zcf[ZCF_N]; static int g_nzcf; static uint64_t g_zcf_bytes; static pthread_mutex_t g_zcf_mu = PTHREAD_MUTEX_INITIALIZER;
static uint64_t g_zcf_hit, g_zcf_miss, g_zcf_kept;   // under g_zcf_mu (the pool line)
uint64_t mtl_last_fence(void);
static int pool_log_on(void) { const char *e = getenv("DM_VK_POOL_LOG"); return e && atoi(e); }   // DM_VK_POOL_LOG=1 (live, debugging): every pool made and finalized, logged
static int zcf_on(void) { static int v = -1; if (v < 0) { const char *e = getenv("DM_VK_POOL_REUSE"); v = !(e && !atoi(e)); } return v; }
static void zcf_free_now(const zcfree_t *e) { vkDestroyBuffer(V.dev, e->buf, NULL); vkFreeMemory(V.dev, e->mem, NULL); AHardwareBuffer_release(e->ahb); }
static int zcf_take(uint64_t size, zcfree_t *out) {
    if (!zcf_on()) return 0;
    uint64_t done = vk_fence_done(); int r = 0;
    pthread_mutex_lock(&g_zcf_mu);
    for (int i = 0; i < g_nzcf; i++) if (g_zcf[i].size == size && g_zcf[i].fence <= done) {
        *out = g_zcf[i]; memmove(g_zcf + i, g_zcf + i + 1, (size_t)(g_nzcf - i - 1) * sizeof *g_zcf); g_nzcf--; g_zcf_bytes -= size; r = 1; break; }
    if (r) g_zcf_hit++; else g_zcf_miss++;
    pthread_mutex_unlock(&g_zcf_mu);
    return r;
}
static int zcf_put(AHardwareBuffer *ahb, VkBuffer buf, VkDeviceMemory mem, uint64_t size) {   // 1: kept (the caller frees nothing)
    if (!zcf_on() || size > ZCF_BYTES / 4) return 0;
    zcfree_t e = {ahb, buf, mem, size, mtl_last_fence() + 1}, old[ZCF_N]; int nold = 0;
    uint64_t done = vk_fence_done();
    pthread_mutex_lock(&g_zcf_mu);
    while (g_nzcf == ZCF_N || g_zcf_bytes + size > ZCF_BYTES) {   // the oldest the GPU is done with go
        int i = 0; while (i < g_nzcf && g_zcf[i].fence > done) i++;
        if (i == g_nzcf) break;
        old[nold++] = g_zcf[i]; g_zcf_bytes -= g_zcf[i].size; memmove(g_zcf + i, g_zcf + i + 1, (size_t)(g_nzcf - i - 1) * sizeof *g_zcf); g_nzcf--;
    }
    int kept = g_nzcf < ZCF_N && g_zcf_bytes + size <= ZCF_BYTES;
    if (kept) { g_zcf[g_nzcf++] = e; g_zcf_bytes += size; g_zcf_kept++; }
    pthread_mutex_unlock(&g_zcf_mu);
    for (int i = 0; i < nold; i++) zcf_free_now(&old[i]);
    return kept;
}
// Small pools take a slot of a slab (DM_VK_POOL_SLABS=0 turns it off): one hardware buffer allocated and imported once, its slots mapped at the pools' addresses
// (its dma-buf mmapped at the slot's offset) and bound at the slot's offset (vkpool_t.boff). A hardware buffer of its own cost a 48 KB pool ~170 us to allocate (a binder
// call to the allocator service) and ~180 us to import on an AYN Thor, Turnip and Qualcomm's driver alike, ~0.9 ms a pool with the mappings, and Pokémon Scarlet makes
// ~1,000 pools of 4-256 KB a second while a thrown ball's capture assets load (1,500 a second while a save loads): its loading threads spent ~0.5 s a throw on them while
// the game waited, in frames of 100-190 ms. Neither driver offers VK_EXT_external_memory_host, which would take the game's own pages. Slots are 1, 2, 3, 4, 6, 8 ... 64 pages
// (at most 50% larger than the pool), 64 a slab, between 2 and 8 MB; slabs are kept for good, as the image blocks are, and a freed slot is taken again once the GPU has
// passed the submission open or next when it was freed
#define SLAB_POOL_MAX (256ull << 10)
static const uint32_t SLAB_PAGES[] = {1, 2, 3, 4, 6, 8, 12, 16, 24, 32, 48, 64};
enum { SLAB_NCLS = sizeof SLAB_PAGES / sizeof *SLAB_PAGES, SLAB_SLOTS = 512 };
typedef struct slab_t { struct slab_t *next; AHardwareBuffer *ahb; int fd; uint8_t *map; VkBuffer buf; VkDeviceMemory mem; uint64_t slot_bytes; uint32_t nslot, nfree;
                        uint64_t bits[SLAB_SLOTS / 64], fence[SLAB_SLOTS]; } slab_t;   // bits: 1 = slot free; fence: the submission the GPU must have passed before it is taken
static slab_t *g_slab[SLAB_NCLS]; static pthread_mutex_t g_slab_mu = PTHREAD_MUTEX_INITIALIZER;
static uint64_t g_slab_used, g_slab_bytes;   // pools placed in slabs so far, slab memory (under g_slab_mu: the pool line)
static int slab_on(void) { static int v = -1; if (v < 0) { const char *e = getenv("DM_VK_POOL_SLABS"); v = !(e && !atoi(e)); } return v; }
static uint64_t zc_cpu_usage(void) {   // (after vk_init: the quirks are known)
    return vk_quirk(VQ_ZC_UNCACHED) ? AHARDWAREBUFFER_USAGE_CPU_READ_RARELY | AHARDWAREBUFFER_USAGE_CPU_WRITE_RARELY
                                    : AHARDWAREBUFFER_USAGE_CPU_READ_OFTEN | AHARDWAREBUFFER_USAGE_CPU_WRITE_OFTEN;
}
static slab_t *slab_new(int c) {   // a slab of class c, allocated and imported (no lock held)
    uint64_t sb = (uint64_t)SLAB_PAGES[c] << 12; uint32_t n = 64;
    if (sb * n < (2u << 20)) n = (uint32_t)((2u << 20) / sb); if (sb * n > (8u << 20)) n = (uint32_t)((8u << 20) / sb); if (n > SLAB_SLOTS) n = SLAB_SLOTS;
    uint64_t size = sb * n; slab_t *s = calloc(1, sizeof *s); if (!s) return NULL;
    s->slot_bytes = sb; s->nslot = s->nfree = n; s->fd = -1;
    AHardwareBuffer_Desc d = {(uint32_t)size, 1, 1, AHARDWAREBUFFER_FORMAT_BLOB, zc_cpu_usage() | AHARDWAREBUFFER_USAGE_GPU_DATA_BUFFER, 0, 0, 0};
    if (AHardwareBuffer_allocate(&d, &s->ahb)) { free(s); return NULL; }
    s->fd = ahb_fd(s->ahb, NULL);
    s->map = s->fd >= 0 ? mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, s->fd, 0) : MAP_FAILED;
    VkAndroidHardwareBufferPropertiesANDROID ap = {VK_STRUCTURE_TYPE_ANDROID_HARDWARE_BUFFER_PROPERTIES_ANDROID};
    VkExternalMemoryBufferCreateInfo eb = {VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO, NULL, VK_EXTERNAL_MEMORY_HANDLE_TYPE_ANDROID_HARDWARE_BUFFER_BIT_ANDROID};
    VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, &eb, 0, size, POOL_USAGE, VK_SHARING_MODE_EXCLUSIVE};
    int ok = s->map != MAP_FAILED && !vkGetAndroidHardwareBufferPropertiesANDROID(V.dev, s->ahb, &ap) && !vkCreateBuffer(V.dev, &bi, NULL, &s->buf);
    if (ok) {
        VkMemoryDedicatedAllocateInfo ded = {VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO, NULL, VK_NULL_HANDLE, s->buf};
        VkImportAndroidHardwareBufferInfoANDROID imp = {VK_STRUCTURE_TYPE_IMPORT_ANDROID_HARDWARE_BUFFER_INFO_ANDROID, &ded, s->ahb};
        VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &imp, ap.allocationSize, vk_mem_type(ap.memoryTypeBits, 0, 0)};
        ok = !vkAllocateMemory(V.dev, &ai, NULL, &s->mem);
        if (ok && vkBindBufferMemory(V.dev, s->buf, s->mem, 0)) { vkFreeMemory(V.dev, s->mem, NULL); ok = 0; }
        if (!ok) vkDestroyBuffer(V.dev, s->buf, NULL);
    }
    if (!ok) {
        static int said; if (!said++) VKLOG("[RED] memory pool slab of %llu KB could not be made: small pools get hardware buffers of their own", (unsigned long long)(size >> 10));
        if (s->map != MAP_FAILED) munmap(s->map, size); if (s->fd >= 0) close(s->fd); AHardwareBuffer_release(s->ahb); free(s); return NULL;
    }
    for (uint32_t i = 0; i < n; i++) s->bits[i >> 6] |= 1ull << (i & 63);
    return s;
}
static int slab_take(uint64_t size, slab_t **out, uint32_t *slot) {   // 1: a slot of at least size bytes
    if (!slab_on() || size > SLAB_POOL_MAX) return 0;
    uint64_t pages = (size + 4095) >> 12; int c = 0; while (c < SLAB_NCLS && SLAB_PAGES[c] < pages) c++;
    if (c == SLAB_NCLS) return 0;
    uint64_t done = vk_fence_done();
    for (int pass = 0; pass < 2; pass++) {
        pthread_mutex_lock(&g_slab_mu);
        for (slab_t *s = g_slab[c]; s; s = s->next) {
            if (!s->nfree) continue;
            for (uint32_t w = 0; w < (s->nslot + 63) / 64; w++) for (uint64_t b = s->bits[w]; b; b &= b - 1) {
                uint32_t i = w * 64 + (uint32_t)__builtin_ctzll(b); if (s->fence[i] > done) continue;
                s->bits[w] &= ~(1ull << (i & 63)); s->nfree--; g_slab_used++; pthread_mutex_unlock(&g_slab_mu); *out = s; *slot = i; return 1;
            }
        }
        pthread_mutex_unlock(&g_slab_mu);
        if (pass) break;
        slab_t *s = slab_new(c); if (!s) return 0;   // every slot taken or still the GPU's: a new slab, made outside the lock
        pthread_mutex_lock(&g_slab_mu); s->next = g_slab[c]; g_slab[c] = s; g_slab_bytes += s->slot_bytes * s->nslot; pthread_mutex_unlock(&g_slab_mu);
    }
    return 0;
}
static void slab_give(slab_t *s, uint32_t i, uint64_t fence) {
    pthread_mutex_lock(&g_slab_mu); s->fence[i] = fence; s->bits[i >> 6] |= 1ull << (i & 63); s->nfree++; pthread_mutex_unlock(&g_slab_mu);
}
// The pools inside a lazy pool that pool_back gives its buffer (see "Pools inside pools" below): n ranges [r[2i], r[2i+1]), by address and apart, whose pages stay their own
typedef struct { const uint64_t *r; int n; } zcin_t;
static void zc_next_in(const zcin_t *in, uint64_t a, uint64_t e, uint64_t *lo, uint64_t *hi) {   // the first of them in [a, e), cut to it; none: *lo = *hi = e
    *lo = *hi = e;
    for (int i = 0; in && i < in->n; i++) if (in->r[2 * i + 1] > a && in->r[2 * i] < e) { *lo = in->r[2 * i] > a ? in->r[2 * i] : a; *hi = in->r[2 * i + 1] < e ? in->r[2 * i + 1] : e; return; }
}
static int zc_anon_fill(void *at, size_t n, size_t off, void *ctx);
// [at, at+n), off bytes into the pool, copied into its buffer, then the buffer's pages mapped over it (also nvn_dirty_swap's fill), but for the pools inside it (in), whose
// pages stay their own: the buffer gets their bytes too. map: the buffer's own mapping (a slab's), else a temporary one is made. 0 on success; -5 / -6: the temporary / a
// fixed mapping failed (the pieces of [at, at+n) mapped before it go back on anonymous pages first, so a failed slice is on no buffer's pages)
typedef struct { int fd; uint64_t off; uint8_t *map; int prot; const zcin_t *in; } zcfill_t;   // off: the pool's offset in the buffer (a slab slot's)
static int zc_fill(void *at, size_t n, size_t off, void *ctx) {
    const zcfill_t *f = ctx; uint64_t o = f->off + off; uint8_t *tmp = f->map ? f->map + o : mmap(NULL, n, PROT_READ | PROT_WRITE, MAP_SHARED, f->fd, (off_t)o);
    if (tmp == MAP_FAILED) return -5;
    memcpy(tmp, at, n); if (!f->map) munmap(tmp, n);
    for (uint64_t a = (uintptr_t)at, e = a + n, lo, hi; a < e; a = hi) {   // [a, lo): the piece up to the next pool inside it, [lo, hi)
        zc_next_in(f->in, a, e, &lo, &hi);
        if (lo > a && mmap((void *)(uintptr_t)a, lo - a, f->prot, MAP_SHARED | MAP_FIXED, f->fd, (off_t)(o + (a - (uintptr_t)at))) != (void *)(uintptr_t)a) {
            if (a > (uintptr_t)at) zc_anon_fill(at, a - (uintptr_t)at, 0, (void *)f->in);
            return -6;
        }
    }
    return 0;
}
// lazy: the game runs on, so the pages are replaced under the dirty-page tracker (nvn_dirty_swap: no write lost, 16 MB at a time; 1 = it does not hold them, nothing done;
// 2 = a system call is writing into them now, try later) and mapped read-only for it. done: the bytes from mem now on the buffer's pages, also when it failed part way (a later slice).
// A pool of one slice is swapped whole or not at all, so a slab's slot (SLAB_POOL_MAX) is never left half mapped when it goes back to its slab
static int zc_place(void *mem, size_t len, zcfill_t *f, int lazy, size_t *done) {
    f->prot = lazy ? PROT_READ : PROT_READ | PROT_WRITE;
    if (lazy) return nvn_dirty_swap(mem, len, zc_fill, f, done);
    int rc = zc_fill(mem, len, 0, f); *done = rc ? 0 : len; return rc;
}
// Copies guest pages, leaving out the ones the game has unmapped: they carry nothing to carry over, and reading them faults (hle_svc.c dm_alias_unmapped)
extern int64_t dm_alias_unmapped(uint64_t a, size_t n);
static void copy_guest(uint8_t *dst, const uint8_t *src, uint64_t n) {
    if (!dm_alias_unmapped((uint64_t)(uintptr_t)src, n)) { memcpy(dst, src, n); return; }
    for (uint64_t o = 0; o < n; o += 0x1000) {
        uint64_t k = n - o < 0x1000 ? n - o : 0x1000;
        if (!dm_alias_unmapped((uint64_t)(uintptr_t)src + o, k)) memcpy(dst + o, src + o, k);
    }
}
// Pages that were a hardware buffer's put back on anonymous memory with their contents, before the buffer is dropped (a lazy pool's swap that failed part way, or an import
// that failed after the copy): left on the dropped buffer, they would stay pinned and, on a Retroid Pocket 5, uncached for the CPU while the game goes on using the memory
static void copy_back(uint8_t *mem, uint64_t size) {   // no game write under it: a pool being made, or one the game has removed
    uint8_t *save = calloc(size, 1); if (save) copy_guest(save, mem, size);   // (calloc: a page left out reads zero back)
    mmap(mem, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
    if (save) { memcpy(mem, save, size); free(save); }
}
// nvn_dirty_swap's fill: anonymous pages, filled, then moved over [at, at+n) read-only in one call per piece between the pools inside it (ctx: zcin_t, or NULL for none)
static int zc_anon_fill(void *at, size_t n, size_t off, void *ctx) {
    (void)off;
    for (uint64_t a = (uintptr_t)at, e = a + n, lo, hi; a < e; a = hi) {
        zc_next_in(ctx, a, e, &lo, &hi); if (lo == a) continue;
        size_t m = lo - a; void *to = (void *)(uintptr_t)a; uint8_t *tmp = mmap(NULL, m, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (tmp == MAP_FAILED) return -5;
        memcpy(tmp, to, m);
        if (mprotect(tmp, m, PROT_READ) || mremap(tmp, m, m, MREMAP_MAYMOVE | MREMAP_FIXED, to) != to) { munmap(tmp, m); return -6; }
    }
    return 0;
}
// [mem, mem+n) back on anonymous pages. lazy: the game is running, so under the tracker as the swap was (nvn_dirty_swap with zc_anon_fill, which may also say try later);
// → a length from mem (vkpool_t left), which mtl_pool_del copies back when the game removes the pool if no later try covered it: 0 when all went back, else n. A put-back
// that stops part way leaves [mem+back, mem+n) on the buffer's pages, and copy_back and pool_back's merge read left from mem, so the slices already back are copied again too
// (anonymous pages copied onto anonymous pages: no harm)
static uint64_t zc_unplace(uint8_t *mem, uint64_t n, int lazy, const zcin_t *in) {   // (in: the pools inside it keep their pages, as in zc_fill)
    if (!n) return 0;
    if (!lazy) { copy_back(mem, n); return 0; }
    size_t back = 0; nvn_dirty_swap(mem, n, zc_anon_fill, (void *)in, &back); return back < n ? n : 0;
}
// Zero copy: the pages of [mem, mem+size) become an AHardwareBuffer's, imported as a VkBuffer (a slab's slot for a small pool, or a kept buffer of a freed pool of that size).
// lazy: a pool given its buffer when the GPU first uses it (pool_back). 0 on success; 1: lazy, and the dirty-page tracker does not hold the pages (nothing done); 2: lazy, and
// a system call is writing into them now (nothing done, try later). On a failure p->left is the bytes from mem still on a dropped buffer's pages (zc_unplace). in: the pools
// inside a lazy one, whose pages stay their own (pool_back; NULL: none); such a pool takes no slab's slot, which would go back to its slab half mapped if a piece failed
static int pool_zero_copy(vkpool_t *p, uint8_t *mem, uint64_t size, int lazy, const zcin_t *in) {
    slab_t *sl; uint32_t si; size_t done = 0;
    // lazy: the tracker's answer before a slab's slot, a kept buffer or a new one is taken. Asked only inside the swap, a pool the host keeps writing into (the game's
    // streaming) cost an allocation of its size, up to 256 MB, on the replay's thread each second it was tried again, and dropping it destroyed a kept buffer another pool
    // could use; try later is not a counted try, so with no limit. (nvn_dirty_swap asks again with each slice's pages BUSY, for a write prepared in between.)
    if (lazy) { int q = nvn_dirty_quiet(mem, size); if (q) return q == 1 || q == 2 ? q : -1; }
    if (!(in && in->n) && slab_take(size, &sl, &si)) {
        uint64_t off = (uint64_t)si * sl->slot_bytes; zcfill_t f = {sl->fd, off, sl->map, 0, NULL};
        int rc = zc_place(mem, size, &f, lazy, &done);
        if (!rc) { p->buf = sl->buf; p->mem = VK_NULL_HANDLE; p->ahb = NULL; p->boff = off; p->slab = sl; p->slot = si; p->zero_copy = 1; return 0; }
        slab_give(sl, si, 0);   // (one slice: nothing of it was swapped)
        if (rc != -5 && rc != -6) return rc == 1 || rc == 2 ? rc : -1;   // the tracker's answer, the same for a buffer of its own
        mem_diag_zc(11, "mmap-fixed slab", size, "errno", errno);   // (the old pages are still there: a buffer of its own)
    }
    AHardwareBuffer_Desc d = {(uint32_t)size, 1, 1, AHARDWAREBUFFER_FORMAT_BLOB,
        zc_cpu_usage() | AHARDWAREBUFFER_USAGE_GPU_DATA_BUFFER, 0, 0, 0};
    if (size > 0xffffffffull) { mem_diag_zc(0, "size", size, "limit", -1); return -1; }
    zcfree_t re; int reuse = zcf_take(size, &re);
    AHardwareBuffer *ahb = reuse ? re.ahb : NULL; int ar = reuse ? 0 : AHardwareBuffer_allocate(&d, &ahb);
    if (ar) { mem_diag_zc(1, "AHardwareBuffer_allocate", size, "return", ar); return -1; }
#define ZC_DROP() do { if (reuse) zcf_free_now(&re); else AHardwareBuffer_release(ahb); } while (0)
    int why = 4; int fd = ahb_fd(ahb, &why);
    if (fd < 0) {   // the stage says which step of ahb_fd it was, and the name says the same: 2 socketpair, 3 the handle never arrived, 4 nothing usable came back
        static const char *const stage_name[] = {"ahb_fd", "ahb_fd", "socketpair", "AHardwareBuffer_sendHandleToUnixSocket", "recv_fds"};
        mem_diag_zc(why, why >= 0 && why < 5 ? stage_name[why] : "ahb_fd", size, "return", fd); ZC_DROP(); return -1; }
    // copy the pool's current contents into the buffer through a temporary mapping, then put the buffer's pages at the pool's address
    zcfill_t f = {fd, 0, NULL, 0, in}; int rc = zc_place(mem, size, &f, lazy, &done);
    if (rc == -5) mem_diag_zc(5, "mmap-temporary", size, "errno", errno);
    else if (rc == -6) mem_diag_zc(6, "mmap-fixed", size, "errno", errno);
    close(fd);
    if (rc) { p->left = zc_unplace(mem, done, lazy, in); ZC_DROP(); return rc == 1 || rc == 2 ? rc : -1; }   // (a slice swapped before the failing one goes back first)
#undef ZC_DROP
    if (reuse) { p->buf = re.buf; p->mem = re.mem; p->ahb = ahb; p->zero_copy = 1; return 0; }   // imported already
    VkAndroidHardwareBufferPropertiesANDROID ap = {VK_STRUCTURE_TYPE_ANDROID_HARDWARE_BUFFER_PROPERTIES_ANDROID};
    VkExternalMemoryBufferCreateInfo eb = {VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO, NULL, VK_EXTERNAL_MEMORY_HANDLE_TYPE_ANDROID_HARDWARE_BUFFER_BIT_ANDROID};
    VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, &eb, 0, size, POOL_USAGE, VK_SHARING_MODE_EXCLUSIVE};
    VkResult vr = vkGetAndroidHardwareBufferPropertiesANDROID(V.dev, ahb, &ap);
    if (vr) mem_diag_zc(7, "vkGetAndroidHardwareBufferPropertiesANDROID", size, "VkResult", vr);
    else if ((vr = vkCreateBuffer(V.dev, &bi, NULL, &p->buf))) { mem_diag_zc(8, "vkCreateBuffer", size, "VkResult", vr); p->buf = VK_NULL_HANDLE; }
    else {
        VkMemoryDedicatedAllocateInfo ded = {VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO, NULL, VK_NULL_HANDLE, p->buf};   // the driver requires a dedicated allocation for an imported AHardwareBuffer
        VkImportAndroidHardwareBufferInfoANDROID imp = {VK_STRUCTURE_TYPE_IMPORT_ANDROID_HARDWARE_BUFFER_INFO_ANDROID, &ded, ahb};
        VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &imp, ap.allocationSize, vk_mem_type(ap.memoryTypeBits, 0, 0)};
        if ((vr = vkAllocateMemory(V.dev, &ai, NULL, &p->mem))) { mem_diag_zc(9, "vkAllocateMemory", size, "VkResult", vr); p->mem = VK_NULL_HANDLE; }
        else if ((vr = vkBindBufferMemory(V.dev, p->buf, p->mem, 0))) { mem_diag_zc(10, "vkBindBufferMemory", size, "VkResult", vr); vkFreeMemory(V.dev, p->mem, NULL); p->mem = VK_NULL_HANDLE; }   // (as slab_new)
        if (vr) { vkDestroyBuffer(V.dev, p->buf, NULL); p->buf = VK_NULL_HANDLE; }
    }
    if (vr) { p->left = zc_unplace(mem, size, lazy, in); AHardwareBuffer_release(ahb); return -2; }   // the pool's pages back off the buffer before it goes
    p->ahb = ahb; p->zero_copy = 1;
    return 0;
}
// Pools inside pools. A game may make a pool over memory that lies inside another of its pools: Kirby and the Forgotten Land keeps its resource heap (1.4 GB) in one
// pool, loads each model file into it and makes a small pool over the file's vertex data, and its movie player's textures come and go the same way. The inner pool's pages
// are its own buffer's while it lives, and the outer buffer's again when it goes (pool_copy_back): left as anonymous memory, they were no longer the outer buffer's, and
// the next vk_pool_remap_ro of the outer pool put the buffer's pages back there with what they held when the inner pool was made. The game then found files it had loaded
// since in an older state (a model file relocated twice, or not relocated after ResCast: a hang in the SDK's relocation loop, crashes at main+0x506c30 and others, each
// shortly after a movie, whose frames' uploads bring the mprotect count to the defragmenting's threshold). A live inner pool lost its pages the same way, so the outer
// pool is mapped again only around them.
// g_nest_mu: an inner pool is made (its pages mapped, then the entry added) and dropped (the entry removed, then its pages given back) as one step against the outer
// pool's remap. Taken before g_pool_mu; nothing waits on the dirty-page tracking under it (nvn_dirty_defrag calls the remap with its pages busy)
static pthread_mutex_t g_nest_mu = PTHREAD_MUTEX_INITIALIZER;
static int pool_within(const vkpool_t *q, const vkpool_t *p) {   // q: a chunk of a zero-copy pool that overlaps p and belongs to a smaller pool than p's
    return q->zero_copy && q->base != p->base && q->end - q->base < p->end - p->base && q->lo < p->hi && q->hi > p->lo;
}
// The dma-buf behind a zero-copy pool's pages, whose offset p->boff is p->lo's: a slab's file, or the hardware buffer's (*own: the caller closes it). -1: none
static int pool_fd(const vkpool_t *p, int *own) {
    *own = 0;
    if (!p->zero_copy) return -1;
    if (p->slab) return ((slab_t *)p->slab)->fd;
    int fd = ahb_fd(p->ahb, NULL);
    if (fd < 0) return -1;
    *own = 1; return fd;
}
// A zero-copy pool's dma-buf mapped again over [mem, mem+len) in one piece per chunk, read-only (nvn_dirty_defrag: the mappings its protection split never merge), but for
// the pools inside it, whose pages stay their own. 0 = done; 1 = nothing mapped (no pool is exactly [mem, mem+len): a pool not whole host pages, whose tracked range is
// rounded up to them; or the first mmap failed); -1 = failed after mapping a part read-only (nvn_dirty_defrag makes the writable pages writable again)
int vk_pool_remap_ro(void *mem, size_t len) {
    int rc = 0, mapped = 0; uint64_t done = 0;
    pthread_mutex_lock(&g_nest_mu);
    pthread_rwlock_rdlock(&g_pool_mu);
    for (int i = 0; i < g_npool && !rc; i++) {
        vkpool_t *p = &g_pool[i]; if (p->base != (uint64_t)(uintptr_t)mem || p->end - p->base != len) continue;
        if (__atomic_load_n(&p->lazy, __ATOMIC_ACQUIRE)) { done += p->hi - p->lo; continue; }   // no buffer yet: anonymous pages, which the kernel merges again by itself
        if (!p->zero_copy) { if (!p->shadow) { rc = -1; break; } done += p->hi - p->lo; continue; }   // a copied pool: nothing to map again (its protection stays as it is), and done, so defrag stops taking its pages busy
        int own, fd = pool_fd(p, &own); if (fd < 0) { rc = -1; break; }
        for (uint64_t a = p->lo; a < p->hi && !rc; ) {   // [a, lo): the piece up to the next inner pool [lo, hi)
            uint64_t lo = p->hi, hi = p->hi;
            for (int j = 0; j < g_npool; j++) {
                const vkpool_t *q = &g_pool[j]; if (!pool_within(q, p) || q->hi <= a) continue;
                uint64_t ql = q->lo > a ? q->lo : a, qh = q->hi < p->hi ? q->hi : p->hi;
                if (ql < lo) { lo = ql; hi = qh; } else if (ql == lo && qh > hi) hi = qh;
            }
            if (lo > a) { void *at = (void *)(uintptr_t)a; rc = mmap(at, lo - a, PROT_READ, MAP_SHARED | MAP_FIXED, fd, (off_t)(a - p->lo + p->boff)) == at ? 0 : -1; mapped |= !rc; }
            a = hi;
        }
        if (own) close(fd);
        if (!rc) done += p->hi - p->lo;
    }
    pthread_rwlock_unlock(&g_pool_mu);
    pthread_mutex_unlock(&g_nest_mu);
    return !rc && done == len ? 0 : mapped ? -1 : 1;
}
// A pool that goes: its pages take the buffer's contents with them (the game may reuse the memory), as the pages of the pool they lie inside (see "Pools inside pools":
// written into that pool's buffer first, then mapped from it, so the bytes are there at every moment) or else as anonymous memory. p has left the table
static void pool_copy_back(vkpool_t *p) {
    for (uint64_t a = p->lo; a < p->hi; ) {
        uint8_t *mem = (uint8_t *)(uintptr_t)a; uint64_t e = p->hi, next = p->hi; int fd = -1, own = 0; off_t off = 0;
        pthread_rwlock_rdlock(&g_pool_mu);
        const vkpool_t *o = NULL;   // the smallest pool around a
        for (int j = 0; j < g_npool; j++) {
            const vkpool_t *q = &g_pool[j]; if (!pool_within(p, q)) continue;
            if (q->lo > a) { if (q->lo < next) next = q->lo; }
            else if (q->hi > a && (!o || q->end - q->base < o->end - o->base)) o = q;
        }
        if (o) { if (o->hi < e) e = o->hi; fd = pool_fd(o, &own); off = (off_t)(a - o->lo + o->boff); } else e = next;
        pthread_rwlock_unlock(&g_pool_mu);
        uint64_t n = e - a; int ok = 0;
        if (fd >= 0) {
            uint8_t *tmp = mmap(NULL, n, PROT_READ | PROT_WRITE, MAP_SHARED, fd, off);
            if (tmp != MAP_FAILED) { copy_guest(tmp, mem, n); munmap(tmp, n); ok = mmap(mem, n, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED, fd, off) == mem; }
            if (own) close(fd);
            if (!ok) { static int said; if (!said++) VKLOG("[RED] memory pool %p +%#llx inside another pool: its pages could not go back to that pool's buffer (errno %d): anonymous memory, which the outer pool's next remap replaces", (void *)mem, (unsigned long long)n, errno); }
        }
        if (!ok) copy_back(mem, n);
        a = e;
    }
}
// Pools over ZC_CHUNK are made of chunks of at most that size, each a pool entry with an AHardwareBuffer of its own: the Adreno 830's gralloc allocator service
// (vendor.qti.hardware.display.allocator-service, snapalloc) aborts on a BLOB of 812 MB ("ubsan: mul-overflow" in SnapConstraintManager::AlignmentToAlignedConstraints),
// and the whole Android UI restarts with it; 400 MB ones work (13 Sentinels: Aegis Rim's 0x32c00000-byte pool). A range across chunks is bound through a sparse buffer
// over them (see "Ranges across chunks")
#define ZC_CHUNK 0x10000000ull
// A gralloc may refuse a BLOB of exactly ZC_CHUNK bytes: an OPPO Pad on Android 15 answers AHardwareBuffer_allocate with 3 (bad value) for 256 MB, so every 256 MB pool
// fell back to the copied path (768 MB of GPU copies before each submission, 2 fps). The chunk is therefore probed once, before the first pool: ZC_CHUNK if this gralloc
// takes it, else half of it, and so on down to 32 MB. A device that takes ZC_CHUNK is unchanged; one that refuses it gets its pools cut evenly instead of copied.
// DM_VK_ZC_CHUNK_MB=<n> sets the chunk in MB and skips the probe
static uint64_t zc_probe(uint64_t size) {   // asks the gralloc for a BLOB of that size, and gives it back
    AHardwareBuffer_Desc d = {(uint32_t)size, 1, 1, AHARDWAREBUFFER_FORMAT_BLOB,
        AHARDWAREBUFFER_USAGE_CPU_READ_OFTEN | AHARDWAREBUFFER_USAGE_CPU_WRITE_OFTEN | AHARDWAREBUFFER_USAGE_GPU_DATA_BUFFER, 0, 0, 0};
    AHardwareBuffer *b = NULL;
    if (size > 0xffffffffull || AHardwareBuffer_allocate(&d, &b)) return 0;
    AHardwareBuffer_release(b);
    return size;
}
static uint64_t zc_chunk_work_out(void) {   // the probe itself: a hardware buffer per size tried, on the thread that first needs it
    const char *e = getenv("DM_VK_ZC_CHUNK_MB"); long mb = e ? atol(e) : 0;
    if (mb > 0) return (uint64_t)mb << 20;   // (asked for by hand: no probe, no line)
    uint64_t v = ZC_CHUNK;
    for (; v > (1ull << 25) && !zc_probe(v); v /= 2) { }
    if (v != ZC_CHUNK) LOG("[vk] this gralloc refuses %llu MB: memory pools are cut into %llu MB chunks", (unsigned long long)(ZC_CHUNK >> 20), (unsigned long long)(v >> 20));
    return v;
}
static uint64_t zc_chunk(void) {
    static uint64_t v;   // (0: not worked out yet; stored once it is, so another thread adding a pool sees ZC_CHUNK or the answer, never a half-way value)
    uint64_t got = __atomic_load_n(&v, __ATOMIC_ACQUIRE);
    if (!got) __atomic_store_n(&v, got = zc_chunk_work_out(), __ATOMIC_RELEASE);
    return got;
}
static void pool_add_one(const void *mem, uint64_t size, uint64_t base, uint64_t end, int lazy);
static uint64_t g_zc_bytes, g_cp_bytes, g_lazy_total, g_lazy_bytes, g_used_bytes;   // made zero-copy, copied, made lazy, lazy ones given their buffer, found by vk_pool_of so far (DM_VK_MEMLOG; removed pools are not taken off)
// Lazy pools: a pool's buffer is made only when the GPU first uses it (vk_pool_of, pool_back), through the slabs and kept buffers as at creation; until then its pages stay
// the game's anonymous memory, taken only where it writes and swappable. A hardware buffer's pages are all taken when it is allocated and never swapped: Pokemon Pokopia
// makes 4.96 GB of pools in its first seconds, of which the GPU had used 512 MB by its third frame, and with all of it backed Android's low-memory killer ended the game
// within seconds on an AYN Thor (11.5 GB). The cost moves to the first use: the copy of the pool's contents (up to ZC_CHUNK) on the replay's thread (vk_pool_of: a buffer
// binding, copy, fill or upload; mtl_addr only finds the pool), while the game's writes into each 16 MB slice wait for that slice. Only pools the dirty-page tracker holds
// and whole host pages (nvn_dirty_swap replaces their pages with no write lost: nvnMemoryPoolInitialize registers the range first; a sparse pool's runs are not registered
// and are backed when made).
// DM_VK_ZEROCOPY_LAZY: 0, none; 1, also the chunks of pools over ZC_CHUNK (Pokopia on the Thor; the big pools of Xenoblade Chronicles 3, Tears of the Kingdom and
// 13 Sentinels are not measured with it); 2, every page-aligned pool on any device. Unset: none, or the pools of one chunk where the CPU reads hardware buffers uncached
static int zc_lazy_mode(void) { static int v = -2; if (v == -2) { const char *e = getenv("DM_VK_ZEROCOPY_LAZY"); v = e && *e ? atoi(e) : -1; } return v; }
// Where the CPU reads hardware buffers uncached, the pools of one chunk are lazy (DM_VK_ZEROCOPY_LAZY unset or 1): a pool the GPU never uses (command memory, shader code,
// texture and sampler descriptors, which the replay reads and the GPU does not) keeps the CPU's cached pages, and one it uses is backed the first time. On a Retroid
// Pocket 5 (Adreno 650, Android 13, kernel 4.19) every BLOB hardware buffer, whatever its CPU usage, and every Vulkan memory type, HOST_CACHED included, read at
// 1.7-1.9 GB/s against 16-21 GB/s for malloc (163 ns a scattered line against 43), and wrote at full speed (write-combined); an AYN Thor's read at 35-47 GB/s, as its
// malloc memory. Pokemon Legends: Z-A's replay walked its 36 MB command pool through such pages, 24 ms of a 37 ms frame; with the pool left cached it took 12 ms and
// the game held its 30 fps in handheld mode. The check, at the first pool, reads 1 MB of a new hardware buffer and of malloc memory, best of 3 each
static volatile uint64_t g_read_sink;
static uint64_t read_ns(const uint8_t *p, size_t n) {
    uint64_t best = UINT64_MAX;
    for (int k = 0; k < 3; k++) {
        struct timespec t0, t1; uint64_t s = 0; clock_gettime(CLOCK_MONOTONIC, &t0);
        for (size_t i = 0; i < n / 8; i++) s += ((const uint64_t *)p)[i];
        clock_gettime(CLOCK_MONOTONIC, &t1); g_read_sink += s;
        uint64_t ns = (uint64_t)((t1.tv_sec - t0.tv_sec) * 1000000000ll + (t1.tv_nsec - t0.tv_nsec)); if (ns < best) best = ns;
    }
    return best ? best : 1;
}
static int zc_uncached(void) {
    static int v = -1; if (v >= 0) return v;
    enum { N = 1 << 20 }; v = 0;
    AHardwareBuffer_Desc d = {N, 1, 1, AHARDWAREBUFFER_FORMAT_BLOB, zc_cpu_usage() | AHARDWAREBUFFER_USAGE_GPU_DATA_BUFFER, 0, 0, 0};
    AHardwareBuffer *ahb = NULL; if (AHardwareBuffer_allocate(&d, &ahb)) return v;
    int fd = ahb_fd(ahb, NULL);
    uint8_t *a = fd >= 0 ? mmap(NULL, N, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0) : MAP_FAILED, *m = malloc(N);
    if (fd >= 0) close(fd);
    if (a != MAP_FAILED && m) {
        memset(a, 1, N); memset(m, 1, N);
        uint64_t ta = read_ns(a, N), tm = read_ns(m, N); v = ta > 4 * tm;
        VKLOG("hardware buffers: the CPU reads one at %.0f MB/s, malloc memory at %.0f MB/s%s", N / (ta / 1e9) / 1e6, N / (tm / 1e9) / 1e6,
              v ? ": uncached, so pools of one chunk stay in cached memory until the GPU first uses them" : "");
    }
    if (a != MAP_FAILED) munmap(a, N);
    free(m); AHardwareBuffer_release(ahb);
    return v;
}
// DM_VK_ZEROCOPY_MAX_MB=<n>: pools bigger than n MB are copied, not zero-copy, and kept whole (a copied pool takes no hardware buffer, so no chunks). The Legion Y700
// 2023's gralloc aborts the process (no error returned) allocating a hardware buffer for Unicorn Overlord's 860 MB pool, while its pools up to 250 MB are fine
static int zc_over(uint64_t size) { static uint64_t m = 1; if (m == 1) { const char *e = getenv("DM_VK_ZEROCOPY_MAX_MB"); m = e && atoi(e) > 0 ? (uint64_t)atoi(e) << 20 : 0; } return m && size > m; }
static int zc_off(void) { static int v = -1; if (v < 0) v = getenv("DM_VK_NO_ZEROCOPY") != NULL; return v; }   // DM_VK_NO_ZEROCOPY (set at all): every pool copied
void mtl_pool_add(const void *mem, uint64_t size) {
    vk_init();
    if (!size) return;
    uint64_t a = (uint64_t)(uintptr_t)mem; int whole = ((a | size) & 0xfff) || zc_over(size);   // copied in one piece
    uint64_t c = whole ? size : !zc_off() && size >= ZC_CHUNK ? zc_chunk() : ZC_CHUNK; int m = zc_lazy_mode();   // (the probe only where a pool is actually cut: not with zero copy off, nor for pools that never reach ZC_CHUNK)
    static uint64_t pg; if (!pg) pg = (uint64_t)getpagesize();   // (a 16 KB-page kernel: a pool only 4 KB-aligned is not swapped in place, it is copied as before)
    // (zero copy off: no lazy pools, and no uncached-read check either)
    int lazy = !whole && !zc_off() && !((a | size) & (pg - 1)) && m && (m >= 2 || (size > c ? m == 1 : zc_uncached())) && nvn_dirty_tracked(mem, size);
    for (uint64_t o = 0; o < size; o += c) pool_add_one((const uint8_t *)mem + o, size - o < c ? size - o : c, a, a + size, lazy);
    if (size > c) VKLOG("memory pool %p +%#llx: %llu chunks of at most %#llx", mem, (unsigned long long)size, (unsigned long long)((size + c - 1) / c), c);
}
// The pool line: pools made and dropped with their time on the calling threads and the reuse counts, at most once a second and only for a second in which
// pools took 20 ms or more (loads): "memory pools in the last 1.0 s: 212 made (148.0 MB, 640.0 ms; 150 from kept buffers), 180 dropped (...)"; with lazy pools
// given their buffer that second, also how many, their size and time ("4 given their buffer at first use (96.0 MB, 41.0 ms)")
static uint64_t pool_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec; }
static pthread_mutex_t g_pn_mu = PTHREAD_MUTEX_INITIALIZER; static uint64_t g_pn_t0, g_pn_n[3], g_pn_b[3], g_pn_ns[3], g_pn_hit0, g_pn_slab0;
static void pool_note(int kind, uint64_t bytes, uint64_t ns) {   // kind 0: made, 1: dropped, 2: a lazy pool given its buffer (lock order: g_pn_mu, then g_zcf_mu or g_slab_mu)
    uint64_t now = pool_ns(); char b[480] = "";
    pthread_mutex_lock(&g_pn_mu);
    if (!g_pn_t0) g_pn_t0 = now;
    g_pn_n[kind]++; g_pn_b[kind] += bytes; g_pn_ns[kind] += ns;
    if (now - g_pn_t0 >= 1000000000ull) {
        pthread_mutex_lock(&g_zcf_mu); uint64_t hit = g_zcf_hit, kn = (uint64_t)g_nzcf, kb = g_zcf_bytes; pthread_mutex_unlock(&g_zcf_mu);
        pthread_mutex_lock(&g_slab_mu); uint64_t su = g_slab_used, sbytes = g_slab_bytes; pthread_mutex_unlock(&g_slab_mu);
        if (g_pn_ns[0] + g_pn_ns[1] + g_pn_ns[2] >= 20000000ull) {
            int k = snprintf(b, sizeof b, "memory pools in the last %.1f s: %llu made (%.1f MB, %.1f ms; %llu in slab slots, %llu from kept buffers), %llu dropped (%.1f MB, %.1f ms); slabs %.1f MB, %llu buffers kept (%.1f MB)",
                     (now - g_pn_t0) / 1e9, (unsigned long long)g_pn_n[0], g_pn_b[0] / 1048576.0, g_pn_ns[0] / 1e6, (unsigned long long)(su - g_pn_slab0), (unsigned long long)(hit - g_pn_hit0),
                     (unsigned long long)g_pn_n[1], g_pn_b[1] / 1048576.0, g_pn_ns[1] / 1e6, sbytes / 1048576.0, (unsigned long long)kn, kb / 1048576.0);
            if (g_pn_n[2] && k > 0 && (size_t)k < sizeof b)
                snprintf(b + k, sizeof b - (size_t)k, "; %llu given their buffer at first use (%.1f MB, %.1f ms)", (unsigned long long)g_pn_n[2], g_pn_b[2] / 1048576.0, g_pn_ns[2] / 1e6);
        }
        g_pn_t0 = now; g_pn_hit0 = hit; g_pn_slab0 = su; memset(g_pn_n, 0, sizeof g_pn_n); memset(g_pn_b, 0, sizeof g_pn_b); memset(g_pn_ns, 0, sizeof g_pn_ns);
    }
    pthread_mutex_unlock(&g_pn_mu);
    if (*b) VKLOG("%s", b);
}
// The pool's buffer is made before the write lock is taken, and the entry only put in under it: the hardware buffer (a binder call to the allocator service), the copy
// into it and the driver's import take milliseconds each, and every lookup waits on the lock (vk_pool_of: each buffer binding of each draw on the replay thread, and the
// game threads' mtl_addr, once a pool was added or removed). Pokémon Scarlet makes and drops pools on three threads at once while a thrown ball flies (its capture assets,
// ~180 MB read in 1.5 s): the replay thread stood almost still for a second with the GPU idle (simpleperf), in frames of 100-580 ms
static pthread_mutex_t g_lazy_mu = PTHREAD_MUTEX_INITIALIZER;   // one pool backed at a time (pool_back); mtl_pool_del takes it first, so no entry moves while one is backed
// Pools' bytes now, by what holds them (the [mem] line, unlike the totals above): [0] a hardware buffer of their own, [1] a slab's slot, [2] a GPU copy, [3] lazy and
// still without a buffer (pool_back moves a pool's bytes from [3] when it gives it one, under the write lock, as mtl_pool_del reads the entry it takes off)
enum { PL_OWN, PL_SLAB, PL_COPIED, PL_LAZY };
static uint64_t g_pool_live[4];
static int pool_live_kind(const vkpool_t *p) { return p->zero_copy ? (p->slab ? PL_SLAB : PL_OWN) : __atomic_load_n(&p->lazy, __ATOMIC_ACQUIRE) ? PL_LAZY : PL_COPIED; }
static void pool_add_one(const void *mem, uint64_t size, uint64_t base, uint64_t end, int lazy) {
    uint64_t t0 = pool_ns();
    vkpool_t q, *p = &q; memset(p, 0, sizeof *p);
    p->lo = (uint64_t)(uintptr_t)mem; p->hi = p->lo + size; p->base = base; p->end = end;
    // A pool over memory that another pool covers is never lazy: it is made now, as "Pools inside pools" says (lazy, its buffer would come when the GPU first used it, and
    // a pool made inside it in between, or the one around it, would then lose or take pages). One that overlaps a lazy pool still without its buffer is made under
    // g_lazy_mu, so not while pool_back maps that pool around the pools inside it (lock order: g_lazy_mu, g_nest_mu, g_pool_mu)
    int near = 0;   // 1: it overlaps another pool; 3: one of them is lazy, with no buffer yet
    pthread_rwlock_rdlock(&g_pool_mu);
    for (int j = 0; j < g_npool; j++) if (g_pool[j].base != base && g_pool[j].lo < p->hi && g_pool[j].hi > p->lo) {
        near |= __atomic_load_n(&g_pool[j].lazy, __ATOMIC_ACQUIRE) == 1 ? 3 : 1;
        if (g_pool[j].end - g_pool[j].base > end - base) __atomic_store_n(&g_pool[j].has_inner, 1, __ATOMIC_RELEASE);   // the new pool lies inside it (pool_find's caches)
    }
    for (int j = 0; j < g_nzcb; j++)   // and a bridge over that pool's chunks, as they are (zcb_new reads its chunks' flags under the write lock: one of the two sees it)
        if (g_zcb_live[j] && g_zcb[j].base != base && g_zcb[j].lo < p->hi && g_zcb[j].hi > p->lo && g_zcb[j].end - g_zcb[j].base > end - base) __atomic_store_n(&g_zcb[j].has_inner, 1, __ATOMIC_RELEASE);
    pthread_rwlock_unlock(&g_pool_mu);
    if (near && lazy) { lazy = 0; static int said; if (said++ < 8) VKLOG("memory pool %p +%#llx overlaps another pool: zero-copy now, not lazy", mem, (unsigned long long)size); }
    if (near & 2) pthread_mutex_lock(&g_lazy_mu);
    int inner = 0;   // inside another pool: made as one step against that pool's remap (see "Pools inside pools")
    pthread_mutex_lock(&g_nest_mu);
    pthread_rwlock_rdlock(&g_pool_mu);
    for (int j = 0; j < g_npool && !inner; j++) inner = g_pool[j].zero_copy && g_pool[j].base != base && g_pool[j].lo < p->hi && g_pool[j].hi > p->lo;
    pthread_rwlock_unlock(&g_pool_mu);
    if (!inner) pthread_mutex_unlock(&g_nest_mu);
    int zc = ((uintptr_t)mem & 0xfff) || (size & 0xfff) ? -3 : zc_off() ? -4 : zc_over(end - base) ? -5 : lazy ? (p->lazy = 1, 0) : pool_zero_copy(p, (uint8_t *)mem, size, 0, NULL);
    if (zc) {
        static int said; if (!said++) VKLOG("[RED] memory pool %p +%#llx could not be zero-copy (%d): a GPU copy is refreshed before each submission (slow)", mem, (unsigned long long)size, zc);
        const char *e = getenv("DM_VK_POOL_CACHED"); int cached = e && atoi(e);
        VkResult r = VK_ERROR_FEATURE_NOT_PRESENT;
        if (cached && vkFlushMappedMemoryRanges && vkInvalidateMappedMemoryRanges) r = pool_copied_alloc(p, size, 1);
        if (r == VK_ERROR_DEVICE_LOST) VKCHK(r);
        if (r) {
            if (cached && mem_diag_on()) VKLOG("[memdiag] cached pool unavailable (%d), using coherent memory", r);
            VKCHK(pool_copied_alloc(p, size, 0));
        }
    }
    pthread_rwlock_wrlock(&g_pool_mu);
    __atomic_fetch_add(&g_pool_live[pool_live_kind(p)], size, __ATOMIC_RELAXED);   // (before it is in the table, so pool_back never takes off bytes not yet added)
    if (g_npool == MAXPOOL) { pthread_rwlock_unlock(&g_pool_mu); die("[vk] too many memory pools"); }
    p->serial = ++g_pool_serial;
    g_pool[g_npool] = q; pool_ord_insert(g_npool++); __atomic_fetch_add(&g_pool_gen, 1, __ATOMIC_RELEASE);
    int np = g_npool;
    pthread_rwlock_unlock(&g_pool_mu);
    if (inner) pthread_mutex_unlock(&g_nest_mu);
    if (near & 2) pthread_mutex_unlock(&g_lazy_mu);
    if (np >= 1024 && !(np & (np - 1))) VKLOG("%d memory pools live", np);
    __atomic_fetch_add(zc ? &g_cp_bytes : lazy ? &g_lazy_total : &g_zc_bytes, size, __ATOMIC_RELAXED);
    static int nlog; if (nlog++ < 24 || pool_log_on()) VKLOG("memory pool %p +%#llx: %s%s (zero-copy %.1f MB, lazy %.1f MB, copied %.1f MB)", mem, (unsigned long long)size, zc ? "copied" : lazy ? "zero-copy when the GPU first uses it" : "zero-copy", q.slab ? " (a slab slot)" : "",
                                        g_zc_bytes / 1048576.0, g_lazy_total / 1048576.0, g_cp_bytes / 1048576.0);
    pool_note(0, size, pool_ns() - t0);
    vk_ev(VKEV_POOL_ADD, q.lo, size | (uint64_t)(zc ? 0 : q.slab ? 2 : 1) << 56, (uint64_t)q.buf);
}
// A lazy pool given its buffer, the first time vk_pool_of finds it. serial: the pool's, read with the entry under the read lock. The buffer is made with g_lazy_mu held and the
// entry's own lock free (lookups go on), and put in under the write lock, as pool_add_one does. A failed try is made again a second later, up to LAZY_TRIES in all (an
// allocation refused under memory pressure may pass later); meanwhile, and after the last, the pool has no buffer, and the draws that use it are drawn with a zero buffer
// or skipped ([RED] lines). A pool a system call is writing into now (nvn_dirty_swap's 2: a file read into it, hle_fs.c ReadFile) is waited for here: asked again every
// millisecond (nvn_dirty_quiet, so no buffer is taken while it waits) for up to LAZY_WAIT_MS, then tried once more, as a read is over in milliseconds; one still being
// written then is tried again LAZY_AGAIN_MS later, not counted as a failed try. ROMANCE OF THE THREE KINGDOMS 8 REMAKE reads files into its 1.5 GB pool as its strategy
// screen opens, and with a try put off a second at a time (when any host write into the pool in the last second counted) its chunks went without their buffers twice in
// a row: about 2 s of draws without their vertex and index buffers. The wait holds g_lazy_mu, not g_pool_mu (lookups go on), and cannot deadlock: a ReadFile thread
// never takes g_lazy_mu, and between its begin and end it waits only on BUSY pages (its prep_write), which no one holds while waiting on g_lazy_mu (the swaps that take
// them run under it, here; nvn_dirty_defrag's remap takes g_nest_mu and g_pool_mu, which come after g_lazy_mu in the lock order). A pool made over a lazy one or one
// removed (pool_add_one, mtl_pool_del) waits for it, LAZY_WAIT_MS at most. → 0: backed; 1: the entry holds another pool now (look again); -1: no buffer
enum { LAZY_TRIES = 8, LAZY_WAIT_MS = 250, LAZY_AGAIN_MS = 50 };
// A pool waits once: one whose read outlasted LAZY_WAIT_MS is tried again every LAZY_AGAIN_MS without waiting, or a long read into it would hold the replay thread
// LAZY_WAIT_MS of every LAZY_AGAIN_MS + LAZY_WAIT_MS until it ends. The serials of the last pools that waited, under g_lazy_mu (a pool is backed once, so a few do)
static uint64_t g_lazy_waited[16]; static unsigned g_nlazy_waited;
static int lazy_waited(uint64_t serial) { for (int i = 0; i < 16; i++) if (g_lazy_waited[i] == serial) return 1; return 0; }
static int pair_cmp(const void *a, const void *b) { uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b; return x < y ? -1 : x > y; }
static int pool_back(vkpool_t *p, uint64_t serial) {
    uint64_t t0 = pool_ns(), lo = 0, size = 0, waited = 0; int rc, said = 0, gave_up = 0;
    pthread_mutex_lock(&g_lazy_mu);
    // still that pool: a removed last entry keeps its old contents (serial included) and pool_add_one may fill it, so the index is checked too, under the read lock;
    // with g_lazy_mu held no entry is removed or moved, and new ones go after it
    pthread_rwlock_rdlock(&g_pool_mu);
    int st = p - g_pool < g_npool && p->serial == serial ? __atomic_load_n(&p->lazy, __ATOMIC_ACQUIRE) : -1;
    if (st == 1 && t0 < p->lazy_at) st = 2;   // waiting to try again
    lo = p->lo; size = p->hi - p->lo;
    // the pools inside it keep their own pages, as in vk_pool_remap_ro (see "Pools inside pools"): none of them is lazy (pool_add_one), and with g_lazy_mu held none is made
    // or dropped over this pool meanwhile. Kirby and the Forgotten Land makes small pools over files loaded into its 1.4 GB heap pool (#192, #239)
    uint64_t *inr = NULL; int inn = 0, incap = 0;
    if (st == 1) for (int j = 0; j < g_npool; j++) if (pool_within(&g_pool[j], p)) {
        if (inn == incap) { uint64_t *r = realloc(inr, (size_t)(incap = incap ? 2 * incap : 8) * 2 * sizeof *r); if (!r) { st = 2; break; } inr = r; }
        inr[2 * inn] = g_pool[j].lo > lo ? g_pool[j].lo : lo; inr[2 * inn + 1] = g_pool[j].hi < p->hi ? g_pool[j].hi : p->hi; inn++;
    }
    pthread_rwlock_unlock(&g_pool_mu);
    if (inn > 1) {   // by address, and the ones that touch or overlap joined
        qsort(inr, (size_t)inn, 2 * sizeof *inr, pair_cmp); int k = 0;
        for (int i = 1; i < inn; i++) if (inr[2 * i] <= inr[2 * k + 1]) { if (inr[2 * i + 1] > inr[2 * k + 1]) inr[2 * k + 1] = inr[2 * i + 1]; } else { k++; inr[2 * k] = inr[2 * i]; inr[2 * k + 1] = inr[2 * i + 1]; }
        inn = k + 1;
    }
    if (st == 1) {
        vkpool_t q; memset(&q, 0, sizeof q); zcin_t in = {inr, inn};
        rc = pool_zero_copy(&q, (uint8_t *)(uintptr_t)lo, size, 1, &in);
        if (rc == 2 && !lazy_waited(serial)) {   // a system call is writing into it now: waited for, then once more (left: the longer of the two tries')
            g_lazy_waited[g_nlazy_waited++ % 16] = serial;
            uint64_t w0 = pool_ns(), left = q.left;
            while (pool_ns() - w0 < LAZY_WAIT_MS * 1000000ull && nvn_dirty_quiet((void *)(uintptr_t)lo, size) == 2) { struct timespec ms = {0, 1000000}; nanosleep(&ms, NULL); }
            waited = pool_ns() - w0; memset(&q, 0, sizeof q);
            rc = pool_zero_copy(&q, (uint8_t *)(uintptr_t)lo, size, 1, &in);
            if (q.left < left) q.left = left;
        }
        if (inn && !rc) { static int n; if (n++ < 8) VKLOG("memory pool %#llx +%#llx: given its buffer around the %d pools inside it", (unsigned long long)lo, (unsigned long long)size, inn); }
        pthread_rwlock_wrlock(&g_pool_mu);
        if (!rc) {   // (the whole pool on the new buffer: pages an earlier try left on a dropped one included)
            p->buf = q.buf; p->mem = q.mem; p->ahb = q.ahb; p->boff = q.boff; p->slab = q.slab; p->slot = q.slot; p->zero_copy = 1; p->left = 0; __atomic_store_n(&p->lazy, 0, __ATOMIC_RELEASE);
            __atomic_fetch_sub(&g_pool_live[PL_LAZY], size, __ATOMIC_RELAXED); __atomic_fetch_add(&g_pool_live[pool_live_kind(p)], size, __ATOMIC_RELAXED);
            __atomic_fetch_add(&g_pool_gen, 1, __ATOMIC_RELEASE);   // a descriptor set memo built with vk_zero_buffer() for it is not reused (set_memo_get keys on vk_pool_gen)
        } else {
            if (q.left > p->left) p->left = q.left;   // from mem, so the longest covers the others
            if (rc == 2) p->lazy_at = pool_ns() + LAZY_AGAIN_MS * 1000000ull;   // still being written after the wait: soon, and not a failed try
            else { gave_up = rc == 1 || ++p->lazy_n >= LAZY_TRIES; p->lazy_at = pool_ns() + 1000000000ull; if (gave_up) __atomic_store_n(&p->lazy, 2, __ATOMIC_RELEASE); }   // (1: the tracker will not hold it later either)
        }
        uint32_t tries = p->lazy_n;
        pthread_rwlock_unlock(&g_pool_mu);
        if (rc == 2) { static uint64_t n; uint64_t k = ++n; if (k <= 8 || !(k & (k - 1))) VKLOG("memory pool %#llx +%#llx: a system call (a file read) is writing into it now, still after %.0f ms, so its buffer is made %d ms later (drawn with a zero buffer or skipped meanwhile; %llu so far)",
                                                                                      (unsigned long long)lo, (unsigned long long)size, waited / 1e6, LAZY_AGAIN_MS, (unsigned long long)k); rc = -1; }
        else if (rc) { static int n; if (n++ < 8 || gave_up) said = rc; rc = -1; if (said) VKLOG("[RED] memory pool %#llx +%#llx: no buffer when the GPU first used it (%d%s), try %u; %s", (unsigned long long)lo,
                  (unsigned long long)size, said, said == 1 ? ": the dirty-page tracker does not hold its pages" : "", tries ? tries : 1, gave_up ? "no more tries: draws that use it are drawn with a zero buffer or skipped" :
                  "tried again in a second, its draws drawn with a zero buffer or skipped meanwhile"); }
        else __atomic_fetch_add(&g_lazy_bytes, size, __ATOMIC_RELAXED);
    } else rc = st < 0 ? 1 : st ? -1 : 0;   // removed, waiting or failed, or backed by another thread meanwhile
    pthread_mutex_unlock(&g_lazy_mu);
    free(inr);
    if (st == 1 && !rc) {
        uint64_t ns = pool_ns() - t0; pool_note(2, size, ns);
        static int nlog; if (ns >= 16000000ull && nlog++ < 32) { char w[64] = ""; if (waited) snprintf(w, sizeof w, " (%.1f ms of it waiting for a file read into it)", waited / 1e6);
            VKLOG("memory pool %#llx +%#llx: its buffer took %.1f ms when the GPU first used it%s", (unsigned long long)lo, (unsigned long long)size, ns / 1e6, w); }
    }
    return rc;
}
// Ranges across chunks. A pool over the chunk size comes in chunks (ZC_CHUNK), each an AHardwareBuffer of its own whose dma-buf is mapped over that part of the game's
// memory and imported as a VkDeviceMemory of its own (pool_zero_copy): two chunks are two memory objects, other pages at other GPU addresses. A buffer bound with
// vkBindBufferMemory lies in one memory object, so a range from one chunk into the next had no buffer: looked up by its first byte it was bound to the first chunk's
// buffer and the GPU read past that buffer's end (robustBufferAccess off: zeros, writes lost), looked up whole it had none. Romance of the Three Kingdoms XIV on a
// Retroid Pocket 6 (Adreno 740, Turnip) with 32 MB chunks: a 4 MB range its campaign map reads every frame (0x7979017900 +0x400000, in a 330 MB pool at 0x797531f000)
// had no buffer 65,536+ times and the markers drawn from it were plain white; with 128 MB chunks a storage range (0x7984fd8660 +0x3e0800) still ran past the chunk end
// at 0x798531f000. A chunk's buffer made longer than its chunk would not reach the next chunk's memory: past its end it would lie on its own hardware buffer's spare
// pages, while the game's pages there are the next buffer's (reads stale, writes lost); VK_EXT_external_memory_host, which imports overlapping host ranges, is offered
// by neither Turnip nor Qualcomm's driver. Sparse binding is Vulkan's one way to put several memory objects behind one buffer: a bridge is a sparse buffer over the
// chunks such a range spans, each chunk's own memory bound at its place (vkQueueBindSparse, its fence waited for before the bridge is handed out). Its pages are the
// chunks', so what the GPU writes through it is in the chunks' buffers and the game's memory as for a range inside one chunk; it holds no memory of its own (GPU
// address space only, sparseAddressSpaceSize).
// - made at the first lookup that needs it (pool_find with back), the chunks it spans given their buffer first where they are lazy (pool_back, as a lookup inside
//   each would): no chunk the range does not reach is backed
// - pool_find answers from it only a range that fits no chunk; it is cached as a pool is (it always has its buffer) and has has_inner when one of its chunks has it
//   (pool_add_one marks it as it marks them), so a bridge over a pool with pools inside is never answered from the caches either (Fire Emblem: Three Houses)
// - two live bridges never share a chunk: memory bound at two places of sparse resources is consistent only with sparseResidencyAliased. A span that meets a live
//   bridge of its pool takes it over: one bridge over both; the old one is retired (no longer answered, its buffer kept until its pool goes, as commands recorded
//   with it may not have run, and freeing it here could take the texel buffer views' lock its caller holds: vk_tbuf_view_f)
// - made with g_lazy_mu held, so no chunk is removed or backed meanwhile; dropped with its pool (mtl_pool_del, under the locks of each chunk's removal, before that
//   chunk's memory goes)
// Without sparse binding (on the queue, or for hardware buffer memory: vkGetPhysicalDeviceExternalBufferProperties) the ranges are handled as before: a constant buffer
// from a copy, the others bound to their first chunk and counted ([RED]). DM_VK_ZC_BRIDGE=0 (start-up): no bridges, as before
static PFN_vkQueueBindSparse g_zcb_qbs;   // (zcb_ready)
static int g_zcb_state;   // 0: not checked yet; 1: bridges are made; -1: none (from then on)
static uint64_t g_zcb_va, g_zcb_n, g_zcb_over, g_zcb_backed;   // (under g_lazy_mu) the address space of the bridges in the table; bridges made, bridges taken over, chunks given their buffer for one
static void zcb_off(const char *why, int red) {   // (under g_lazy_mu)
    __atomic_store_n(&g_zcb_state, -1, __ATOMIC_RELEASE);
    LOG("%s[vk] ranges across memory pool chunks get no bridge buffer (%s): a constant buffer is bound from a copy, the others stop at their first chunk's end", red ? "[RED] " : "", why);
}
static int zcb_ready(void) {   // under g_lazy_mu: checked once, at the first range across chunks. 1: bridges can be made
    if (g_zcb_state) return g_zcb_state > 0;
    const char *e = getenv("DM_VK_ZC_BRIDGE");
    if (e && *e && !atoi(e)) { zcb_off("DM_VK_ZC_BRIDGE=0", 0); return 0; }
    if (!g_zcb_dev) { zcb_off("the device has no sparse binding, or its queue does not bind sparse memory", 1); return 0; }
    if (!(g_zcb_qbs = (PFN_vkQueueBindSparse)vkGetDeviceProcAddr(V.dev, "vkQueueBindSparse"))) { zcb_off("vkQueueBindSparse did not load", 1); return 0; }
    PFN_vkGetPhysicalDeviceExternalBufferProperties q = (PFN_vkGetPhysicalDeviceExternalBufferProperties)p_vkGetInstanceProcAddr(V.inst, "vkGetPhysicalDeviceExternalBufferProperties");
    if (!q) q = (PFN_vkGetPhysicalDeviceExternalBufferProperties)p_vkGetInstanceProcAddr(V.inst, "vkGetPhysicalDeviceExternalBufferPropertiesKHR");
    if (!q) { zcb_off("vkGetPhysicalDeviceExternalBufferProperties did not load", 1); return 0; }
    // the chunks' memory was imported from hardware buffers, so the bridge is made for that handle type (VUID-VkSparseMemoryBind-memory-02731), with the sparse flag
    VkPhysicalDeviceExternalBufferInfo bi = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_BUFFER_INFO, NULL, VK_BUFFER_CREATE_SPARSE_BINDING_BIT, POOL_USAGE, VK_EXTERNAL_MEMORY_HANDLE_TYPE_ANDROID_HARDWARE_BUFFER_BIT_ANDROID};
    VkExternalBufferProperties ep = {.sType = VK_STRUCTURE_TYPE_EXTERNAL_BUFFER_PROPERTIES}; q(V.pd, &bi, &ep);
    if (!(ep.externalMemoryProperties.externalMemoryFeatures & VK_EXTERNAL_MEMORY_FEATURE_IMPORTABLE_BIT) ||
        !(ep.externalMemoryProperties.compatibleHandleTypes & VK_EXTERNAL_MEMORY_HANDLE_TYPE_ANDROID_HARDWARE_BUFFER_BIT_ANDROID)) { zcb_off("the driver binds no hardware buffer memory to a sparse buffer", 1); return 0; }
    __atomic_store_n(&g_zcb_state, 1, __ATOMIC_RELEASE);
    VKLOG("ranges across memory pool chunks are bound through sparse buffers over the chunks (DM_VK_ZC_BRIDGE; sparse address space %.1f GB)", V.props.limits.sparseAddressSpaceSize / 1073741824.0);
    return 1;
}
static vkpool_t *zcb_find(uint64_t addr, uint64_t e) {   // the live bridge that holds [addr, e), NULL if none (under the read lock)
    for (int j = 0; j < g_nzcb; j++) if (g_zcb_live[j] == 1 && g_zcb[j].lo <= addr && e <= g_zcb[j].hi) return &g_zcb[j];
    return NULL;
}
typedef struct { vkpool_t *p; VkDeviceMemory mem; uint64_t moff, lo, size; AHardwareBuffer *ahb; } zcbch_t;   // a chunk a bridge binds: its memory and offset (a slab's, at the slot), its hardware buffer (the memory's type and size)
// The chunks of one game pool that [addr, e) spans, with the live bridges of that pool it meets and the chunks they span, in order (under the read lock, g_lazy_mu held).
// → 0: all have their buffer (ch[0..*n); old[0..*nold): the bridges taken over); 1: *lp (serial *ls) is lazy, still without its buffer; -1: no bridge (a chunk
// missing, copied, or whose buffer could not be made or is not tried again yet; more than ZCB_SPAN chunks)
static int zcb_span(uint64_t addr, uint64_t e, zcbch_t *ch, int *n, int *old, int *nold, vkpool_t **lp, uint64_t *ls) {
    vkpool_t *f = NULL; *n = *nold = 0;
    for (int i = 0; i < g_npool && !f; i++) { vkpool_t *q = &g_pool[i]; if (q->lo <= addr && addr < q->hi && q->hi < e && e <= q->end) f = q; }
    if (!f) return -1;
    uint64_t base = f->base, end = f->end, lo = f->lo, hi = e;
    for (int again = 1; again; ) {   // the bridges it meets widen it, and the ones those meet
        again = 0; *nold = 0;
        for (int j = 0; j < g_nzcb; j++) { const vkpool_t *b = &g_zcb[j];
            if (g_zcb_live[j] != 1 || b->base != base || b->end != end || b->hi <= lo || b->lo >= hi) continue;
            if (b->lo < lo) { lo = b->lo; again = 1; }
            if (b->hi > hi) { hi = b->hi; again = 1; }
            old[(*nold)++] = j; }
    }
    for (uint64_t a = lo; a < hi; ) {
        vkpool_t *c = NULL;
        for (int i = 0; i < g_npool && !c; i++) if (g_pool[i].base == base && g_pool[i].end == end && g_pool[i].lo == a) c = &g_pool[i];
        if (!c || *n == ZCB_SPAN) return -1;
        int lz = __atomic_load_n(&c->lazy, __ATOMIC_ACQUIRE);
        if (lz == 2 || (lz == 1 && c->lazy_at && pool_ns() < c->lazy_at) || (!lz && (!c->zero_copy || !c->buf))) return -1;
        if (lz) { *lp = c; *ls = c->serial; return 1; }
        slab_t *s = c->slab; ch[(*n)++] = (zcbch_t){c, s ? s->mem : c->mem, c->boff, c->lo, c->hi - c->lo, s ? s->ahb : (AHardwareBuffer *)c->ahb};
        a = c->hi;
    }
    return 0;
}
// The bridge over ch[0..n) made, bound and put in the table, the bridges old[0..nold) retired (g_lazy_mu held; nb: chunks given their buffer for it). NULL: not made
static vkpool_t *zcb_new(const zcbch_t *ch, int n, const int *old, int nold, int nb, uint64_t addr, uint64_t len) {
    uint64_t lo = ch[0].lo, hi = ch[n - 1].lo + ch[n - 1].size, size = hi - lo; const char *why = NULL; VkResult r = VK_SUCCESS;
    VkBuffer b = VK_NULL_HANDLE; VkFence f = VK_NULL_HANDLE; VkSparseMemoryBind mb[ZCB_SPAN];
    if (V.props.limits.sparseAddressSpaceSize < g_zcb_va + size) why = "the sparse address space is used up";
    else {
        VkExternalMemoryBufferCreateInfo eb = {VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO, NULL, VK_EXTERNAL_MEMORY_HANDLE_TYPE_ANDROID_HARDWARE_BUFFER_BIT_ANDROID};
        VkBufferCreateInfo bi = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .pNext = &eb, .flags = VK_BUFFER_CREATE_SPARSE_BINDING_BIT, .size = size, .usage = POOL_USAGE, .sharingMode = VK_SHARING_MODE_EXCLUSIVE};
        if ((r = vkCreateBuffer(V.dev, &bi, NULL, &b))) { b = VK_NULL_HANDLE; why = "vkCreateBuffer"; }
    }
    if (!why) {   // each chunk's memory at its offset: a multiple of the sparse block size (the buffer's alignment), as are the sizes but the last, which runs to the buffer's end
        VkMemoryRequirements req; vkGetBufferMemoryRequirements(V.dev, b, &req); uint64_t al = req.alignment ? req.alignment : 1;
        for (int i = 0; i < n && !why; i++) {
            VkAndroidHardwareBufferPropertiesANDROID ap = {.sType = VK_STRUCTURE_TYPE_ANDROID_HARDWARE_BUFFER_PROPERTIES_ANDROID}; uint32_t type;
            uint64_t ro = ch[i].lo - lo, sz = i == n - 1 ? req.size - ro : ch[i].size;
            if (!ch[i].ahb || (r = vkGetAndroidHardwareBufferPropertiesANDROID(V.dev, ch[i].ahb, &ap))) why = "a chunk's hardware buffer";
            else if ((type = vk_mem_type(ap.memoryTypeBits, 0, 0)) == UINT32_MAX || !(req.memoryTypeBits >> type & 1)) why = "a memory type the sparse buffer does not take";   // (the type its memory was imported with: pool_zero_copy, slab_new)
            else if (ro % al || ch[i].moff % al || (i < n - 1 && sz % al) || req.size < ro + ch[i].size || ch[i].moff + sz > ap.allocationSize) why = "a chunk off the sparse block size";
            else mb[i] = (VkSparseMemoryBind){ro, sz, ch[i].mem, ch[i].moff, 0};
        }
    }
    if (!why) { VkFenceCreateInfo fi = {.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO}; if ((r = vkCreateFence(V.dev, &fi, NULL, &f))) { f = VK_NULL_HANDLE; why = "vkCreateFence"; } }
    if (!why) {   // a queue operation, not ordered with the submissions: the bridge is handed out only once it is done (new address space: nothing in flight uses it)
        VkSparseBufferMemoryBindInfo bb = {b, (uint32_t)n, mb};
        VkBindSparseInfo si = {VK_STRUCTURE_TYPE_BIND_SPARSE_INFO, NULL, 0, NULL, 1, &bb, 0, NULL, 0, NULL, 0, NULL};
        pthread_mutex_lock(&g_vk_queue_mu); r = g_zcb_qbs(V.q, 1, &si, f); pthread_mutex_unlock(&g_vk_queue_mu);
        if (r == VK_ERROR_DEVICE_LOST) vk_device_lost("vkQueueBindSparse", r);
        if (r) why = "vkQueueBindSparse";
        else if ((r = vkWaitForFences(V.dev, 1, &f, VK_TRUE, 5000000000ull))) {
            if (r == VK_ERROR_DEVICE_LOST) vk_device_lost("vkWaitForFences (a sparse bind)", r);
            zcb_off("a sparse bind not done in 5 s", 1); return NULL;   // (the buffer and the fence stay: the bind may still run)
        }
    }
    if (f) vkDestroyFence(V.dev, f, NULL);
    vkpool_t *z = NULL;
    if (!why) {
        pthread_rwlock_wrlock(&g_pool_mu);
        int s = -1; for (int k = 0; k < ZCB_MAX && s < 0; k++) { int j = (g_zcb_next + k) % ZCB_MAX; if (!g_zcb_live[j]) s = j; }   // the next free slot after the last taken
        if (s >= 0) {
            z = &g_zcb[s]; memset(z, 0, sizeof *z); g_zcb_live[s] = 1; g_zcb_next = s + 1; if (s >= g_nzcb) g_nzcb = s + 1;
            z->lo = lo; z->hi = hi; z->buf = b; z->zero_copy = 1; z->base = ch[0].p->base; z->end = ch[0].p->end; z->flags = ch[0].p->flags; z->used = 1; z->serial = ++g_pool_serial;
            for (int i = 0; i < n; i++) if (__atomic_load_n(&ch[i].p->has_inner, __ATOMIC_ACQUIRE)) z->has_inner = 1;   // (pool_add_one marks the bridges from now on)
            for (int k = 0; k < nold; k++) g_zcb_live[old[k]] = 2;   // taken over: kept with their pool (zcb_take), no longer answered
            g_zcb_va += size; g_zcb_n++; g_zcb_over += (uint64_t)nold; g_zcb_backed += (uint64_t)nb;
            __atomic_fetch_add(&g_pool_gen, 1, __ATOMIC_RELEASE);   // (a descriptor set memo built with a zero buffer for such a range is made again: set_memo_get keys on vk_pool_gen)
        } else why = "the bridge table is full";
        pthread_rwlock_unlock(&g_pool_mu);
    }
    if (why) {
        if (b) vkDestroyBuffer(V.dev, b, NULL);   // (never used: bound and waited for, or not bound)
        static uint64_t k; if (++k <= 8 || !(k & (k - 1))) LOG("[RED] [vk] memory pool chunks %#llx +%#llx: no bridge buffer for a range %#llx +%#llx (%s, %d; %llu so far)", (unsigned long long)lo,
                                                            (unsigned long long)size, (unsigned long long)addr, (unsigned long long)len, why, r, (unsigned long long)k);
        return NULL;
    }
    uint64_t k = g_zcb_n; int live = 0; for (int j = 0; j < g_nzcb; j++) live += g_zcb_live[j] == 1;
    if (k <= 16 || !(k & (k - 1))) VKLOG("memory pool %#llx +%#llx: chunks %#llx +%#llx (%d) bound as one sparse buffer for a range %#llx +%#llx (%d of them given their buffer for it, %d bridges taken over); "
                                         "%llu bridges made, %llu taken over, %llu chunks given their buffer for one; %d live, %.1f MB of address space", (unsigned long long)z->base, (unsigned long long)(z->end - z->base),
                                         (unsigned long long)lo, (unsigned long long)size, n, (unsigned long long)addr, (unsigned long long)len, nb, nold, (unsigned long long)k, (unsigned long long)g_zcb_over,
                                         (unsigned long long)g_zcb_backed, live, g_zcb_va / 1048576.0);
    return z;
}
// A range across chunks of one pool that no live bridge holds yet (pool_find with back): its chunks given their buffer one by one where lazy, then the bridge
static vkpool_t *zcb_make(uint64_t addr, uint64_t len) {
    if (__atomic_load_n(&g_zcb_state, __ATOMIC_ACQUIRE) < 0) return NULL;
    int nb = 0;
    for (int round = 0; round <= ZCB_SPAN + 1; round++) {
        zcbch_t ch[ZCB_SPAN]; int old[ZCB_MAX], n = 0, nold = 0, st = -1; vkpool_t *lp = NULL, *z = NULL; uint64_t ls = 0;
        pthread_mutex_lock(&g_lazy_mu);
        if (zcb_ready()) {
            pthread_rwlock_rdlock(&g_pool_mu);
            if (!(z = zcb_find(addr, addr + len))) st = zcb_span(addr, addr + len, ch, &n, old, &nold, &lp, &ls);   // (another thread may have made it meanwhile)
            pthread_rwlock_unlock(&g_pool_mu);
            if (!st) z = zcb_new(ch, n, old, nold, nb, addr, len);
        }
        pthread_mutex_unlock(&g_lazy_mu);
        if (st != 1) return z;
        int bk = pool_back(lp, ls);   // (0: backed; 1: that entry holds another pool now; -1: no buffer for it, for now)
        if (bk < 0) return NULL;
        nb += !bk;
    }
    return NULL;
}
// The bridges of the pool at base leave the table (mtl_pool_del, with g_lazy_mu and the write lock held): their buffers and serials into b, s. → how many
static int zcb_take(uint64_t base, VkBuffer *b, uint64_t *s) {
    int n = 0;
    for (int j = 0; j < g_nzcb; j++) if (g_zcb_live[j] && g_zcb[j].base == base) { g_zcb_live[j] = 0; g_zcb_va -= g_zcb[j].hi - g_zcb[j].lo; b[n] = g_zcb[j].buf; s[n++] = g_zcb[j].serial; }
    while (g_nzcb && !g_zcb_live[g_nzcb - 1]) g_nzcb--;
    if (n) __atomic_fetch_add(&g_pool_gen, 1, __ATOMIC_RELEASE);
    return n;
}
static void zcb_free(const VkBuffer *b, const uint64_t *s, int n) {   // (no lock held) their texel buffer views, then their buffers, once the GPU is past the open submission
    void vk_tbuf_drop_pool(uint64_t);
    for (int i = 0; i < n; i++) { vk_tbuf_drop_pool(s[i]); vk_defer_free_buffer(b[i], VK_NULL_HANDLE); }
}
void mtl_pool_del(const void *mem) {
    if (pool_log_on()) VKLOG("memory pool %p finalized (present %llu)", mem, (unsigned long long)mtl_last_fence());
    for (;;) {   // every chunk of the pool
        pthread_mutex_lock(&g_lazy_mu); pthread_mutex_lock(&g_nest_mu); pthread_rwlock_wrlock(&g_pool_mu);   // (lock order: g_lazy_mu, g_nest_mu, g_pool_mu)
        int i = 0; while (i < g_npool && g_pool[i].base != (uint64_t)(uintptr_t)mem) i++;
        // its bridges first, at each step: one made between two steps over the chunks still there leaves at the next (zcb_make holds g_lazy_mu, so not during one)
        VkBuffer zb[ZCB_MAX]; uint64_t zs[ZCB_MAX]; int nz = zcb_take((uint64_t)(uintptr_t)mem, zb, zs);
        if (i == g_npool) { pthread_rwlock_unlock(&g_pool_mu); pthread_mutex_unlock(&g_nest_mu); pthread_mutex_unlock(&g_lazy_mu); zcb_free(zb, zs, nz); return; }
        vkpool_t p = g_pool[i]; g_pool[i] = g_pool[--g_npool]; pool_ord_remove(i); __atomic_fetch_add(&g_pool_gen, 1, __ATOMIC_RELEASE);
        if (!g_npool_gone || g_pool_gone[(g_npool_gone - 1) % POOL_GONE].base != p.base) g_pool_gone[g_npool_gone++ % POOL_GONE] = (typeof(g_pool_gone[0])){p.base, p.end, mtl_last_fence() + 1};   // (once a pool, at its first chunk)
        __atomic_fetch_sub(&g_pool_live[pool_live_kind(&p)], p.hi - p.lo, __ATOMIC_RELAXED);
        int inner = 0, inlazy = 0;   // its pages go back to the pool around it, as one step against that pool's remap, and against pool_back when that pool is lazy, still without its buffer
        for (int j = 0; j < g_npool && p.zero_copy; j++) { inner |= pool_within(&p, &g_pool[j]); inlazy |= pool_within(&p, &g_pool[j]) && __atomic_load_n(&g_pool[j].lazy, __ATOMIC_ACQUIRE) == 1; }
        pthread_rwlock_unlock(&g_pool_mu); if (!inlazy) pthread_mutex_unlock(&g_lazy_mu);
        if (!inner) pthread_mutex_unlock(&g_nest_mu);
        uint64_t t0 = pool_ns();
        if (p.zero_copy) pool_copy_back(&p);
        else if (p.left) copy_back((uint8_t *)(uintptr_t)p.lo, p.left);   // a lazy pool's pages that a failed try left on a dropped buffer (zc_unplace)
        if (inner) pthread_mutex_unlock(&g_nest_mu);
        if (inlazy) pthread_mutex_unlock(&g_lazy_mu);
        free(p.baseline);
        zcb_free(zb, zs, nz);   // (the bridges' views and buffers before the memory they are bound to goes or is kept)
        { void vk_tbuf_drop_pool(uint64_t); vk_tbuf_drop_pool(p.serial); }   // the texel buffer views over its buffer (gfx_vk_tex.c), before the buffer itself goes or is kept
        int how = 0;   // (vk_ev) 0 freed (or a lazy pool that never got a buffer), 1 kept, 2 a slab's slot
        if (p.slab) { slab_give(p.slab, p.slot, mtl_last_fence() + 1); how = 2; }   // the slot goes back to its slab (the GPU may still read it until that submission is done)
        else if (p.buf && !(p.zero_copy && p.ahb && zcf_put(p.ahb, p.buf, p.mem, p.hi - p.lo))) {   // (kept for the next pool of its size; a lazy pool may have no buffer)
            vk_defer_free_buffer(p.buf, p.mem);   // the AHardwareBuffer goes with the imported memory's last reference
            if (p.ahb) AHardwareBuffer_release(p.ahb);
        } else if (p.buf) how = 1;
        pool_note(1, p.hi - p.lo, pool_ns() - t0);
        vk_ev(VKEV_POOL_DEL, p.lo, (p.hi - p.lo) | (uint64_t)how << 56, (uint64_t)p.buf);
    }
}
extern int g_pool_slots;   // gfx_vk_exec.c: DM_VK_POOL_SLOTS (live)
// back: a lazy pool is given its buffer (vk_pool_of); 0: it is only found (mtl_addr: the CPU's address of shader code at SetShaders, which the GPU may never read)
// 2: as 1, for a range its caller found across chunks and counts itself when it has no buffer (vk_pool_bridge, gfx_vk_exec.c vk_cross): no [RED] count here
static vkpool_t *pool_find(uint64_t addr, uint64_t len, int back) {
    // the pools this thread found, while none was added or removed: the replay looks up every buffer binding of every draw, and the read lock alone was ~6% of it.
    // One slot per hash of the address's 4 KB page (a hit is checked against the pool's range, so a slot shared by two pages only costs a miss). The last four
    // pools found, tried in turn, were too few for Breath of the Wild: it keeps over 4,096 pools live and a frame's draws bind buffers in hundreds of them, so
    // most lookups took the lock and the search: 13% of a Galaxy S25 Ultra's replay thread (DM_VK_PROF: 9% in the lock calls, 4% in the function) and 4% with
    // these slots; the replay of 4,850 draws in its woods went from 11.3 to 8.1 ms a frame, and that spot from 30 fps to 60. Pages of different pools that hash to
    // one slot evict each other, so a slot miss tries the last four pools found, as before the slots, before it takes the lock: a game with a few hot pools and
    // more than 512 pages bound a frame loses nothing to them. DM_VK_POOL_SLOTS=0 (live): the last four alone, for A/B runs against `replay per frame`.
    // A pool in the slots or the last four has its buffer: a lazy one found without back is not kept, and giving a lazy pool its buffer bumps g_pool_gen.
    // A hit is checked against the pool's range only, so a pool with another pool inside it (has_inner, "Pools inside pools") is never answered from them: an address in the
    // inner pool lies in the outer pool's range too, and the outer pool's buffer no longer holds those pages. Fire Emblem: Three Houses, once its title's class demo had
    // played, bound a dialogue sprite's vertices and indices through the outer pool found earlier (a stale copy), and the GPU stopped with "RBBM: GPC error" (a device
    // lost 0.2 s into the first dialogue line after character creation, 20 runs of 20; 0 of 3 with DM_VK_POOL_SLOTS=0, which left only the last four)
    enum { PC = 512 }; static __thread struct { uint32_t gen; vkpool_t *p[PC], *last[4]; } c;   // gen: g_pool_gen + 1 (0: empty)
    uint32_t g = __atomic_load_n(&g_pool_gen, __ATOMIC_ACQUIRE) + 1; unsigned ck = (unsigned)(((addr >> 12) * 0x9E3779B97F4A7C15ull) >> 55);   // (9 bits)
    if (c.gen == g) {
        if (g_pool_slots) { vkpool_t *p = c.p[ck]; if (p && addr >= p->lo && addr + len <= p->hi && !__atomic_load_n(&p->has_inner, __ATOMIC_ACQUIRE)) return p; }
        for (int i = 0; i < 4; i++) { vkpool_t *p = c.last[i]; if (p && addr >= p->lo && addr + len <= p->hi && !__atomic_load_n(&p->has_inner, __ATOMIC_ACQUIRE)) { c.p[ck] = p; return p; } }
    }
    vkpool_t *r; int across, lazy; uint64_t serial;
again:   // (pool_back found another pool in the entry: the one looked up was removed meanwhile)
    r = NULL; across = 0; lazy = 0; serial = 0;
    pthread_rwlock_rdlock(&g_pool_mu);
    int lo = 0, hi = g_npool;   // the last pool by lo that starts at or below addr
    while (lo < hi) { int m = (lo + hi) / 2; if (g_pool[g_pool_ord[m]].lo <= addr) lo = m + 1; else hi = m; }
    if (lo > 0) { vkpool_t *p = &g_pool[g_pool_ord[lo - 1]]; if (addr + len <= p->hi) r = p; }
    if (!r)   // not in that one: the scan as before (pools over the same memory, and the range across two chunks it reports)
        for (int i = 0; i < g_npool; i++) if (addr >= g_pool[i].lo && addr + len <= g_pool[i].hi) { r = &g_pool[i]; break; }
                                           else if (addr >= g_pool[i].lo && addr < g_pool[i].hi && addr + len <= g_pool[i].end) across = 1;
    // across chunks of one pool: the bridge over them (see "Ranges across chunks"). Not for back 0: mtl_addr's game threads keep what they find, and a bridge taken over
    // keeps its fields but is no longer the range's (the chunk tells them the CPU address as well, mtl_addr)
    if (!r && across && back) r = zcb_find(addr, addr + len);
    if (r) { serial = r->serial; lazy = __atomic_load_n(&r->lazy, __ATOMIC_ACQUIRE); if (lazy == 1 && r->lazy_at && pool_ns() < r->lazy_at) lazy = 2; }
    pthread_rwlock_unlock(&g_pool_mu);
    if (lazy && !back) return r;   // (not kept in the cache, which holds pools with their buffer)
    if (lazy == 2) r = NULL;   // its buffer could not be made (pool_back said why), for now or for good
    else if (lazy) { int b = pool_back(r, serial); if (b > 0) goto again; if (b) r = NULL; }
    if (!r && across && back) r = zcb_make(addr, len);   // no bridge yet: made now (its chunks given their buffer first where lazy)
    if (r && back && !__atomic_load_n(&r->used, __ATOMIC_RELAXED) && !__atomic_exchange_n(&r->used, 1, __ATOMIC_RELAXED)) __atomic_fetch_add(&g_used_bytes, r->hi - r->lo, __ATOMIC_RELAXED);
    if (r) { if (c.gen != g) { memset(&c, 0, sizeof c); c.gen = g; } c.p[ck] = r; memmove(&c.last[1], &c.last[0], 3 * sizeof *c.last); c.last[0] = r; }
    if (!r && across && back == 1) { static uint64_t n; uint64_t k = ++n; if (!(k & (k - 1))) LOG("[RED] [vk] %llu ranges across chunks of a memory pool with no bridge buffer over them (DM_VK_ZC_CHUNK_MB, DM_VK_ZC_BRIDGE; this one %#llx +%#llx): no buffer for them", (unsigned long long)k, (unsigned long long)addr, (unsigned long long)len); }
    return r;
}
vkpool_t *vk_pool_of(uint64_t addr, uint64_t len) { return pool_find(addr, len, 1); }
vkpool_t *vk_pool_bridge(uint64_t addr, uint64_t len) { return pool_find(addr, len, 2); }   // vk_pool_of for a range across chunks its caller counts (vk_cross): the bridge over them, NULL if none
uint32_t vk_pool_gen(void) { return __atomic_load_n(&g_pool_gen, __ATOMIC_ACQUIRE); }   // pools added or removed (gfx_vk_exec.c's descriptor set memo: vk_pool_of's results hold while it is unchanged)
int vk_buf_at(uint64_t addr, uint64_t len, VkBuffer *buf, VkDeviceSize *off) {
    if (!len) len = 1;
    if (len > UINT64_MAX - addr) return 0;
    vkpool_t *p = vk_pool_of(addr, len);
    if (!p) { uint64_t physical; if (nvn_sparse_address_translate(addr, len, &physical)) { p = vk_pool_of(physical, len); if (p) addr = physical; } }
    if (!p) return 0;
    *buf = p->buf; *off = addr - p->lo + p->boff; return 1;
}
int mtl_addr(uint64_t addr, uint64_t len, void **buf, uint64_t *off) {
    vkpool_t *p = pool_find(addr, len ? len : 1, 0);
    // across chunks of one pool: the chunk its first byte is in, as the chunks are one piece of the game's memory (only the GPU needs a bridge over them)
    if (!p && len > 1 && (p = pool_find(addr, 1, 0)) && (addr + len < addr || addr + len > p->end)) p = NULL;
    if (!p) return 0;
    if (buf) *buf = (void *)(uintptr_t)p->lo; if (off) *off = addr - p->lo; return 1;
}
void mtl_alias_drop_pool(const void *pool) { void vk_tex_drop_pool(const void *); vk_tex_drop_pool(pool); }
// The NVN flags of the pool at mem (hle_nvn.c, after mtl_pool_add): a copied pool the CPU maps uncached (CPU_UNCACHED, 0x2) is one the game writes and the GPU reads;
// the game reads GPU results from cached memory, so such a pool is not copied back after each submission
void vk_pool_set_flags(const void *mem, int flags) {
    pthread_rwlock_rdlock(&g_pool_mu);
    for (int i = 0; i < g_npool; i++) if (g_pool[i].base == (uint64_t)(uintptr_t)mem) g_pool[i].flags = flags;   // (every chunk of it)
    for (int j = 0; j < g_nzcb; j++) if (g_zcb_live[j] && g_zcb[j].base == (uint64_t)(uintptr_t)mem) g_zcb[j].flags = flags;   // (and every bridge over them)
    pthread_rwlock_unlock(&g_pool_mu);
}
static uint64_t g_sync_bytes, g_sync_full;   // copied pools: bytes copied by the incremental sync, full copies
// Copied pools: the guest's bytes into the GPU copy. The first sync copies the whole pool; later ones copy only the 64 KB blocks with pages the CPU wrote since the last
// sync (nvn_dirty's write-protect tracking: a block is protected again before it is copied, so a write during the copy is caught by the next sync). An 860 MB
// pool copied whole at every submission (Unicorn Overlord on a Legion Y700 2023) ran at a few frames a second
static void vk_pools_sync_(VkCommandBuffer cb);
void vk_pools_sync(VkCommandBuffer cb) { extern int g_prof_on; extern uint64_t g_prof_ns[8]; struct timespec a, b; if (g_prof_on) clock_gettime(CLOCK_MONOTONIC, &a);
    int diag = mem_diag_on(); uint64_t t = diag ? mem_diag_ns() : 0, bytes = diag ? g_sync_bytes : 0;
    vk_pools_sync_(cb); if (diag) mem_diag_note(1, t, g_sync_bytes - bytes);
    if (g_prof_on) { clock_gettime(CLOCK_MONOTONIC, &b); g_prof_ns[2] += (uint64_t)((b.tv_sec - a.tv_sec) * 1000000000ll + (b.tv_nsec - a.tv_nsec)); } }
static void dc_cvac_range(const void *addr, size_t len) {
#if defined(__aarch64__)
    uintptr_t a = (uintptr_t)addr & ~(uintptr_t)63, e = ((uintptr_t)addr + len + 63) & ~(uintptr_t)63;
    for (; a < e; a += 64) __asm__ volatile("dc cvac, %0" :: "r"(a) : "memory");
    __asm__ volatile("dsb ish" ::: "memory");
#else
    (void)addr; (void)len;
#endif
}
static void vk_pools_sync_(VkCommandBuffer cb) {
    (void)cb;
    int diag = mem_diag_on(); uint64_t ns[4] = {0}, amount[4] = {0};
    uint64_t reason_count[4] = {0}, reason_bytes[4] = {0};
    int zc_flush = vk_quirk(VQ_ZC_FLUSH);   // Mali: CPU-cached AHB is not IO-coherent with the GPU
#define SYNC_MEASURE(k, n, op) do { if (diag) { uint64_t t_ = mem_diag_ns(); op; ns[k] += mem_diag_ns() - t_; amount[k] += (n); } else { op; } } while (0)
    enum { BLK = 64 << 10 };
    pthread_rwlock_rdlock(&g_pool_mu);
    for (int i = 0; i < g_npool; i++) {
        vkpool_t *p = &g_pool[i];
        int zc = !p->shadow && zc_flush && p->zero_copy;
        if (!p->shadow && !zc) continue;
        if (zc) { static int said; if (!said++) VKLOG("zero-copy CPU cache sync active (vendor %#x)", V.props.vendorID); }
        uint8_t *lo = (uint8_t *)(uintptr_t)p->lo; uint64_t size = p->hi - p->lo, st = nvn_dirty_now();
        if (!zc && !p->baseline) { p->baseline = malloc(size); if (!p->baseline) die("[RED] [vk] copied-pool baseline allocation failed (%llu bytes)", (unsigned long long)size);
            p->synced = 0; if (mem_diag_on()) VKLOG("[memdiag] copy-back baseline allocated: %.2f MiB", size / 1048576.0); }
        if (!p->span && (p->span = nvn_dirty_span(lo, size))) p->synced = 0;   // tracked only now: copied/flushed whole once more, protected
        if (zc && !p->span) { static int said_untracked; if (!said_untracked++) VKLOG("zero-copy pool has no dirty span: all %llu bytes are cleaned on every submission", (unsigned long long)size); }
        if (!p->synced || !p->span) {   // untracked: every sync copies/flushes all of it
            if (diag) { int reason = !p->synced ? 0 : 1; reason_count[reason]++; reason_bytes[reason] += size; }
            if (p->span) SYNC_MEASURE(1, size, nvn_dirty_protect(lo, size));
            if (zc) {
                SYNC_MEASURE(2, size, dc_cvac_range(lo, size));
            } else {
                SYNC_MEASURE(2, size, memcpy(p->shadow, lo, size)); SYNC_MEASURE(3, size, memcpy(p->baseline, p->shadow, size)); pool_cache_sync(p, 0, 0, size);
            }
            g_sync_bytes += size; g_sync_full++; p->synced = 1; p->baseline_complete = 0; p->stamp0 = p->stamp = st; continue;
        }
        // judged against the sync before the last: a write whose fault took its generation before the last sync's stamp but stored it after that sync looked
        // at its block would otherwise never count (its page is writable from then on, and clean by every later stamp). A dirty block is copied twice
        uint64_t first = size, last = 0;
        uint64_t scan_start = diag ? mem_diag_ns() : 0, work_start = ns[1] + ns[2] + ns[3];
        for (uint64_t off = 0; off < size; off += BLK) {
            uint64_t n = size - off < BLK ? size - off : BLK;
            if (!nvn_dirty_since_span(p->span, lo + off, n, p->stamp0)) continue;
            SYNC_MEASURE(1, n, nvn_dirty_protect(lo + off, n));
            if (zc) {
                SYNC_MEASURE(2, n, dc_cvac_range(lo + off, n));
            } else {
                SYNC_MEASURE(2, n, memcpy(p->shadow + off, lo + off, n));
                if (p->baseline_complete) SYNC_MEASURE(3, n, memcpy(p->baseline + off, p->shadow + off, n));
            }
            g_sync_bytes += n;
            if (off < first) first = off; last = off + n;
        }
        // A full merge already refreshed the baseline; only uploaded blocks changed. A pool synced again with no merge since (no completion) takes a full snapshot.
        if (diag) { ns[0] += mem_diag_ns() - scan_start - (ns[1] + ns[2] + ns[3] - work_start); amount[0] += size; }
        if (!zc && !p->baseline_complete) {
            if (diag) { int reason = p->flags & 0x2 ? 2 : 3; reason_count[reason]++; reason_bytes[reason] += size; }
            SYNC_MEASURE(3, size, memcpy(p->baseline, p->shadow, size));
        }
        if (!zc && last) pool_cache_sync(p, 0, first, last);
        p->baseline_complete = 0;
        p->stamp0 = p->stamp; p->stamp = st;
    }
    pthread_rwlock_unlock(&g_pool_mu);
    if (diag) for (unsigned k = 0; k < 4; k++) mem_diag_note(6 + k, mem_diag_ns() - ns[k], amount[k]);
    if (diag) mem_diag_baselines(reason_count, reason_bytes);
#undef SYNC_MEASURE
    static uint64_t n, last; if (++n % 600 == 0) { VKLOG("copied pools: %.1f MB synced in the last 600 submissions (%.2f MB each), %llu full copies so far", (g_sync_bytes - last) / 1048576.0, (g_sync_bytes - last) / 600.0 / 1048576.0, (unsigned long long)g_sync_full); last = g_sync_bytes; }
}
// Copied pools after a submission: merge GPU changes against their baseline, preserving independent CPU writes made after the sync. Never-synced pools are left alone.
// A CPU-uncached pool (vk_pool_set_flags) takes back only the ranges the submission's GPU writes covered (sub_gpu_wrote):
// copying 860 MB back after every submission held Unicorn Overlord to a few frames a second
struct vksub; static void pools_copy_back(const struct vksub *s);

// ---------------- submission slots ----------------
#define NSLOT 32   // the most slots there are; the ring takes g_nslot of them
// This fork's: DM_VK_SLOTS=<6 to 32> (start-up; a game's android.tsv env row), the slots the ring takes, 6 unless set. A slot is taken again only once the GPU has
// finished the submission it held, so the replay runs at most that many submissions ahead of the GPU. FINAL FANTASY RESONANCE (Unreal Engine 5.6) submits 8 times
// a frame: with 6 slots the first submission of a frame took the slot of the one right after the frame before's last large one, so its replay began only when the
// GPU had finished that frame, and the frame took the GPU's time plus the replay's (18.1 + 2.3 ms in its heaviest field on the Retroid Pocket Nova, the GPU idle
// meanwhile). With two frames' worth of slots the replay of a frame overlaps the GPU's work on the one before.
static int g_nslot = 6;
#define MAIN_CBS 32   // (allocated as used: DM_VK_PASS_SPLIT cuts inside passes as well)
// GPU time: a timestamp at the start and end of each submission's main command buffer (one queue: their sum is the time the GPU was busy)
static VkQueryPool g_tsq; uint64_t g_gpu_ns;
// Timestamp counters (ReportCounter TIMESTAMP): each writes a GPU timestamp where it is in the command stream (CQ per slot), and at completion it gets the guest
// clock now less how long before the submission's end the GPU passed it. They used to all get the completion time of their submission: a game timing its GPU
// work between two counters read 0 when both were in one submission and the gap between completions (our CPU replay included) when not. Xenoblade Chronicles 3
// sizes its frame by that time (dynamic resolution): its main pass went between 960x544 and 776x440 every few frames while the camera turned; with GPU times
// the size holds steady
enum { CQ = 64 };
static VkQueryPool g_cq;
// Occlusion queries (NVN SAMPLES_PASSED, vk_occ.h; gfx_vk_exec.c occ_* decides where they go): OQ per slot, each one stretch of draws inside one pass. A slot's range is reset
// on the host once its submission has completed and its results are read (hostQueryReset, core in 1.2), so nothing is recorded for it; without that, at the start
// of each submission while gfx_vk_exec.c wants queries (g_oq_want). Past OQ in a submission no query is begun (the draws count as lost: their reports unknown)
enum { OQ = 1024 };
static VkQueryPool g_oq; int g_oq_want;
static occ_ctr g_occ_c;   // NVN's counter as the completion thread has it (completion thread only)
extern occ_ent g_occ_ent[];   // report addresses' last results (gfx_vk_exec.c)
uint64_t g_occ_done[6];   // completed samples-passed reports: all, 0, not 0, unknown; query results missing; reports known only up to lost draws (completion thread; gfx_vk_exec.c logs them)
#define SCRATCH_BLOCK (8u << 20)
// idle: the slot's submissions in a row that did not use the block (slot_recycle)
typedef struct { VkBuffer b; VkDeviceMemory m; uint8_t *p; VkDeviceSize size, used; int idle; } scratch_blk;
uint64_t g_scratch_bytes;   // the slots' scratch blocks (the [mem] line)
_Atomic int g_mem_pressure;   // 0: memory to spare; 1: MemAvailable under DM_MEM_FLOOR_MB; 2: under DM_MEM_TRIM_MB, or Android's onLowMemory (vk_mem_tick, in the memory section at the end)
typedef struct { int kind; void *a; void *b; } dfree_t;   // 0 buffer+memory, 1 image+memory, 2 view
typedef struct { int kind; volatile uint32_t *val; uint32_t mode, v; uint64_t addr; uint32_t type; int q; uint64_t aux; } post_op;   // q: a timestamp counter's query in g_cq, or -1
// kinds: 1 event, 2 counter report, 3 samples-passed report (q: its entry or -1, v: its sequence, aux: its present), 4 OCC_SEG (q: the query), 5 OCC_RESET, 6 OCC_LOST, 7 OCC_BROKEN
struct vksub {
    VkCommandPool pool; VkCommandBuffer up, main; int up_used;
    VkCommandBuffer mains[MAIN_CBS]; int nmain_alloc, nmain_used, cb_err;
    VkCommandBuffer ups[MAIN_CBS]; int nup_alloc, nup_used; int nmain_sent;   // upload command buffers in order (one per part sent early), main buffers already submitted   // the submission's main command buffers in order (vk_cmd_split); main = the one being recorded
    uint64_t fence;   // the fence this slot last committed with (0 = never)
    int ncq;          // timestamp counter queries used in this submission (g_cq)
    int noq, oq_ok;   // occlusion queries used in this submission (g_oq), and whether its range may be used (reset)
    scratch_blk *blk; int nblk, capblk;
    VkDescriptorPool *dp; int ndp, capdp, dp_cur;
    uint32_t dp_used[9], dp_sets; int dp_counted; int no_ts;   // what pool dp_cur has given out (vk_alloc_set)
    dfree_t *df; int ndf, capdf;
    post_op *post; int npost, cappost;
    struct { uint64_t lo, hi; } gw[64]; int ngw, readback_ranges;   // GPU writes into pool memory in this submission (sub_gpu_wrote), for pools_copy_back: nearby ones merged, and once full each joins the nearest
};
enum { GW_SUB = 64 };
static vksub_t g_slot[NSLOT]; static int g_cur = -1; uint64_t g_cmd_gen;   // g_cmd_gen: main command buffers begun (gfx_vk_exec.c bind cache)
static pthread_mutex_t g_df_mu = PTHREAD_MUTEX_INITIALIZER;   // the slots' deferred-free lists (df, ndf, capdf): df_add says why
static uint64_t pool_merge_back(vkpool_t *p, uint64_t lo, uint64_t hi) {
    int diag = mem_diag_on(); uint64_t t = diag ? mem_diag_ns() : 0;
    uint64_t bytes = 0;
    uint8_t after[4096];
    // A whole-pool copy overwrote new CPU data even outside GPU writes (reproduced with independent bytes in one cache line).
    for (uint64_t off = lo - p->lo, end = hi - p->lo; off < end; ) {
        size_t n = end - off < sizeof after ? (size_t)(end - off) : sizeof after;
        // Direct scans of mapped memory reached 1 s on Mali; stage once so byte comparisons use CPU memory.
        memcpy(after, p->shadow + off, n);
        const uint8_t *src = after; uint8_t *base = p->baseline + off, *dst = (uint8_t *)(uintptr_t)(p->lo + off);
        if (memcmp(base, src, n)) {
            dm_guest_write_prepare(dst, n);
            for (size_t i = 0; i < n; ) {
                if (base[i] == src[i]) { i++; continue; }
                size_t a = i++; while (i < n && base[i] != src[i]) i++;
                memcpy(dst + a, src + a, i - a); memcpy(base + a, src + a, i - a); bytes += i - a;
            }
        }
        off += n;
    }
    if (diag) mem_diag_note(5, t, hi - lo);
    return bytes;
}
static void pools_copy_back(const struct vksub *s) {
    int diag = mem_diag_on(); uint64_t t = diag ? mem_diag_ns() : 0, bytes = 0;
    uint64_t invalidate_ns = 0, invalidate_calls = 0, invalidate_bytes = 0;
    pthread_rwlock_rdlock(&g_pool_mu);
    for (int i = 0; i < g_npool; i++) { vkpool_t *p = &g_pool[i]; if (!p->shadow || !p->synced) continue;
        uint64_t first = 0, last = p->hi - p->lo;
        // Mali: full invalidation took 13 ms per submission; eligible ranges cover every GPU write.
        // Other shadow bytes stay unchanged; the next sync overwrites whole dirty blocks before snapshotting them.
        if (s->readback_ranges) {
            first = last; last = 0;
            for (int k = 0; k < s->ngw; k++) { uint64_t lo = s->gw[k].lo > p->lo ? s->gw[k].lo : p->lo, hi = s->gw[k].hi < p->hi ? s->gw[k].hi : p->hi;
                if (lo < hi) { if (lo - p->lo < first) first = lo - p->lo; if (hi - p->lo > last) last = hi - p->lo; } }
        }
        if (first < last) {
            uint64_t start = diag && p->noncoherent ? mem_diag_ns() : 0;
            pool_cache_sync(p, 1, first, last);
            if (diag && p->noncoherent) { invalidate_ns += mem_diag_ns() - start; invalidate_calls++; invalidate_bytes += last - first; }
        }
        if (!(p->flags & 0x2) && !s->readback_ranges) { bytes += pool_merge_back(p, p->lo, p->hi); p->baseline_complete = 1; continue; }
        // The baseline stays complete after a merge of the tracked ranges, for NVN CPU_UNCACHED pools too after a submission with an unknown writer: those pools
        // trust the tracked ranges, as before the baseline (an untracked GPU write stays in the GPU copy only and is merged with a later tracked range over it).
        // Taking a full snapshot at the next sync instead copied the whole pool before every submission: Unicorn Overlord's 860 MB CPU_UNCACHED pool, as before
        p->baseline_complete = 1;
        for (int k = 0; k < s->ngw; k++) { uint64_t lo = s->gw[k].lo > p->lo ? s->gw[k].lo : p->lo, hi = s->gw[k].hi < p->hi ? s->gw[k].hi : p->hi;
            if (lo < hi) bytes += pool_merge_back(p, lo, hi); } }
    pthread_rwlock_unlock(&g_pool_mu);
    if (diag) {
        uint64_t total = mem_diag_ns() - t;
        mem_diag_note(2, t, bytes);
        mem_diag_copyback(total, invalidate_ns, invalidate_calls, invalidate_bytes);
        static uint64_t seen, narrowed; if (s->readback_ranges) narrowed++;
        if (++seen <= 3 || seen % 600 == 0) VKLOG("[memdiag] readback coverage: %llu range submissions / %llu total (others retain full cached-pool merges)", (unsigned long long)narrowed, (unsigned long long)seen);
    }
}
int vk_readback_ranges(void) { return g_cur >= 0 && g_slot[g_cur].readback_ranges; }
void vk_readback_unknown(void) { if (g_cur >= 0) g_slot[g_cur].readback_ranges = 0; }
static VkCommandBuffer g_slot_main_cb(void) { return g_slot[g_cur].main; }
// DM_VK_PASS_TIMES=1: a timestamp before and after every render pass (the replay's per-frame line then lists the passes that cost the most GPU time)
enum { PASSQ = 512 };   // passes (and dispatches) timed per submission
static VkQueryPool g_pq; static int g_pq_on = -1;
typedef struct { uint32_t w, h, fmt, draws, fidx; } pass_meta;   // fidx: the pass's place in its frame (submissions are cut every DM_VK_CB_DRAWS draws)
enum { FPASSQ = 512 }; static int g_fpass;   // passes of the frame so far
void vk_pass_frame(void) { g_fpass = 0; }   // a present: the next pass is the frame's first
static pass_meta g_pmeta[NSLOT][PASSQ]; static int g_npass[NSLOT];
static double g_pacc[FPASSQ]; static uint32_t g_pcnt[FPASSQ]; static pass_meta g_plast[FPASSQ]; static int g_pmax;   // by the pass's place in its frame (the completion thread adds)
static int pass_times_on(void) { if (g_pq_on < 0) { const char *e = getenv("DM_VK_PASS_TIMES"); g_pq_on = e ? atoi(e) : 0; } return g_pq_on && g_pq; }   // (2: the report also lists every pass in frame order)
void vk_pass_ts(int end, uint32_t w, uint32_t h, uint32_t fmt, uint32_t draws) {
    if (!pass_times_on() || g_cur < 0) return; int *n = &g_npass[g_cur]; if (*n >= PASSQ) return;
    vkCmdWriteTimestamp(g_slot_main_cb(), end ? VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT : VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, g_pq, (uint32_t)(g_cur * PASSQ * 2 + *n * 2 + end));
    if (end) { g_pmeta[g_cur][*n] = (pass_meta){w, h, fmt, draws, (uint32_t)(g_fpass < FPASSQ - 1 ? g_fpass : FPASSQ - 1)}; (*n)++; g_fpass++; }
}
void vk_pass_report(void) {   // the most expensive passes since the last report, then the counters start again
    if (!pass_times_on()) return;
    static int idx[FPASSQ]; int m = g_pmax; for (int i = 0; i < m; i++) idx[i] = i;
    for (int i = 0; i < m; i++) for (int j = i + 1; j < m; j++) if (g_pcnt[idx[j]] && (!g_pcnt[idx[i]] || g_pacc[idx[j]] / g_pcnt[idx[j]] > g_pacc[idx[i]] / g_pcnt[idx[i]])) { int t = idx[i]; idx[i] = idx[j]; idx[j] = t; }
    double tot = 0; for (int i = 0; i < m; i++) if (g_pcnt[i]) tot += g_pacc[i] / g_pcnt[i];
    char b[3000]; int o = snprintf(b, sizeof b, "passes by GPU time (%d passes, %.2f ms in passes per frame):", m, tot);
    for (int i = 0; i < m && i < 20 && o < (int)sizeof b - 80; i++) { int k = idx[i]; if (!g_pcnt[k]) continue;
        if (g_plast[k].fmt == PT_DISPATCH) o += snprintf(b + o, sizeof b - (size_t)o, " #%d %.2f ms (dispatch %ux%ux%u);", k, g_pacc[k] / g_pcnt[k], g_plast[k].w, g_plast[k].h, g_plast[k].draws);
        else o += snprintf(b + o, sizeof b - (size_t)o, " #%d %.2f ms (%ux%u fmt %u, %u draws over %u px wide);", k, g_pacc[k] / g_pcnt[k], g_plast[k].w, g_plast[k].h, g_plast[k].fmt, g_plast[k].draws & 0xffff, g_plast[k].draws >> 16); }
    { extern uint64_t g_nvn_discards[2]; static uint64_t pd0, pd1; o += snprintf(b + o, sizeof b - (size_t)o, " discards since: colour %llu, depth %llu", (unsigned long long)(g_nvn_discards[0] - pd0), (unsigned long long)(g_nvn_discards[1] - pd1)); pd0 = g_nvn_discards[0]; pd1 = g_nvn_discards[1]; }
    VKLOG("%s", b);
    if (g_pq_on >= 2) {   // every pass and dispatch in frame order (this fork's): where in the frame the GPU time goes
        o = 0;
        for (int i = 0; i < m; i++) { if (!g_pcnt[i]) continue;
            if (!o) o = snprintf(b, sizeof b, "passes in frame order:");
            if (g_plast[i].fmt == PT_DISPATCH) o += snprintf(b + o, sizeof b - (size_t)o, " #%d %.3f d%ux%ux%u;", i, g_pacc[i] / g_pcnt[i], g_plast[i].w, g_plast[i].h, g_plast[i].draws);
            else o += snprintf(b + o, sizeof b - (size_t)o, " #%d %.3f %ux%u f%u n%u;", i, g_pacc[i] / g_pcnt[i], g_plast[i].w, g_plast[i].h, g_plast[i].fmt, g_plast[i].draws & 0xffff);
            if (o > (int)sizeof b - 80) { VKLOG("%s", b); o = 0; } }
        if (o) VKLOG("%s", b);
    }
    memset(g_pacc, 0, sizeof g_pacc); memset(g_pcnt, 0, sizeof g_pcnt); g_pmax = 0;
}
// one submission at a time: the game's (hle_nvn.c holds its own lock around them) and the backend's own (texel readback, present)
static pthread_mutex_t g_sub_lock = PTHREAD_MUTEX_INITIALIZER;
static uint64_t g_fence;   // fence of the last commit
static VkSemaphore g_timeline;   // submission f signals the value f (V.has_timeline), else g_fring[f % NFRING]
#define NFRING 64   // more than the submissions in flight (at most NSLOT: mtl_sub_begin's slot_recycle waits for the slot's last one)
static VkFence g_fring[NFRING];
static pthread_mutex_t g_done_mu = PTHREAD_MUTEX_INITIALIZER; static pthread_cond_t g_done_cv = PTHREAD_COND_INITIALIZER;
static uint64_t g_done, g_done_ns;   // g_done_ns: when the completion thread last passed a submission (vk_device_lost)
static uint64_t g_cur_frame;   // (defined with the GPU time per frame, below)
// ---- what led to a device lost (vk_device_lost) ----
// The recent events that can make one: pipelines linked at draws and whole ones taking over (gfx_vk_exec.c graphics_pipeline), memory pools made and dropped, objects
// freed from another thread than the one recording, images of a dropped pool (gfx_vk_tex.c vk_tex_drop_pool). A ring written lock-free from any thread: a report
// may show an entry torn by a write racing it, which costs a line, not the report. And the last submissions with what they held (sub_note, the replay thread)
typedef struct { uint64_t ns, open, a, b, c; uint32_t tid; int kind; } vkev_t;
enum { EV_N = 2048, SUBR_N = 64 };
static vkev_t g_ev[EV_N]; static _Atomic uint64_t g_nev;
uint32_t g_sub_draws, g_sub_fast_draws, g_sub_links, g_sub_takeovers;
typedef struct { uint64_t fence, ns, frame; uint32_t tid, ncb, draws, fast, links, takeovers; } subrec_t;
static subrec_t g_subr[SUBR_N]; static uint64_t g_nsubr;
void vk_ev(int kind, uint64_t a, uint64_t b, uint64_t c) {
    uint64_t i = atomic_fetch_add_explicit(&g_nev, 1, memory_order_relaxed); vkev_t *e = &g_ev[i % EV_N];
    __atomic_store_n(&e->kind, -1, __ATOMIC_RELAXED);
    struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); e->ns = (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec;
    e->open = g_fence + 1; e->a = a; e->b = b; e->c = c; e->tid = (uint32_t)gettid();
    __atomic_store_n(&e->kind, kind, __ATOMIC_RELEASE);
}
static const char *ev_free_kind(uint64_t k) { return k == 0 ? "buffer" : k == 1 ? "image" : k == 2 ? "image view" : k == 3 ? "buffer view" : k == 4 ? "image (block slot)" : k == 6 ? "buffer (block slot)" : "?"; }   // df_add's kinds
static void sub_note(uint64_t f, uint32_t ncb) {   // mtl_sub_commit, after the submit (under g_sub_lock)
    subrec_t *r = &g_subr[g_nsubr % SUBR_N]; struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t);
    *r = (subrec_t){f, (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec, __atomic_load_n(&g_cur_frame, __ATOMIC_RELAXED), (uint32_t)gettid(), ncb, g_sub_draws, g_sub_fast_draws, g_sub_links, g_sub_takeovers};
    __atomic_store_n(&g_nsubr, g_nsubr + 1, __ATOMIC_RELEASE);
    g_sub_draws = g_sub_fast_draws = g_sub_links = g_sub_takeovers = 0;
}
static void slots_init(void) {
    VkSemaphoreTypeCreateInfo ti = {VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO, NULL, VK_SEMAPHORE_TYPE_TIMELINE, 0};
    VkSemaphoreCreateInfo si = {VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, &ti};
    if (V.has_timeline) VKCHK(vkCreateSemaphore(V.dev, &si, NULL, &g_timeline));
    else for (int i = 0; i < NFRING; i++) { VkFenceCreateInfo fi = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO}; VKCHK(vkCreateFence(V.dev, &fi, NULL, &g_fring[i])); }
    VkQueryPoolCreateInfo qi = {VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, NULL, 0, VK_QUERY_TYPE_TIMESTAMP, 2 * NSLOT};
    if (V.props.limits.timestampComputeAndGraphics && vkCreateQueryPool(V.dev, &qi, NULL, &g_tsq)) g_tsq = VK_NULL_HANDLE;
    VkQueryPoolCreateInfo cqi = {VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, NULL, 0, VK_QUERY_TYPE_TIMESTAMP, NSLOT * CQ};
    if (!g_tsq || vkCreateQueryPool(V.dev, &cqi, NULL, &g_cq)) g_cq = VK_NULL_HANDLE;
    VkQueryPoolCreateInfo oqi = {VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, NULL, 0, VK_QUERY_TYPE_OCCLUSION, NSLOT * OQ, 0};
    if (vkCreateQueryPool(V.dev, &oqi, NULL, &g_oq)) { g_oq = VK_NULL_HANDLE; VKLOG("[RED] occlusion query pool not made: samples-passed reports stay unknown"); }
    else if (V.has_hqr) vkResetQueryPool(V.dev, g_oq, 0, NSLOT * OQ);
    VKLOG("occlusion queries: %s, %s, reset %s", g_oq ? "pool made" : "none", V.has_oq_precise ? "precise" : "not precise (only zero / not zero)", V.has_hqr ? "on the host" : "in each submission while wanted");
    { const char *e = getenv("DM_VK_PASS_TIMES"); if (e && atoi(e)) { VkQueryPoolCreateInfo pq = {VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, NULL, 0, VK_QUERY_TYPE_TIMESTAMP, NSLOT * PASSQ * 2}; if (vkCreateQueryPool(V.dev, &pq, NULL, &g_pq)) g_pq = VK_NULL_HANDLE; } }
    { const char *e = getenv("DM_VK_SLOTS"); int n = e ? atoi(e) : 0; if (n >= 6 && n <= NSLOT) { g_nslot = n; VKLOG("submission slots: %d (DM_VK_SLOTS)", n); } else if (e && *e) VKLOG("[RED] DM_VK_SLOTS=%s: 6 to %d; left at %d", e, NSLOT, g_nslot); }
    for (int i = 0; i < g_nslot; i++) {
        // not TRANSIENT, and reset by command buffer (see slot_recycle)
        VkCommandPoolCreateInfo ci = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, NULL, VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, V.qf};
        VKCHK(vkCreateCommandPool(V.dev, &ci, NULL, &g_slot[i].pool));
        VkCommandBuffer cb[2]; VkCommandBufferAllocateInfo ai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, NULL, g_slot[i].pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 2};
        VKCHK(vkAllocateCommandBuffers(V.dev, &ai, cb)); g_slot[i].up = g_slot[i].ups[0] = cb[0]; g_slot[i].main = g_slot[i].mains[0] = cb[1]; g_slot[i].nmain_alloc = 1; g_slot[i].nup_alloc = 1;
    }
}
uint64_t vk_fence_done(void) { return __atomic_load_n(&g_done, __ATOMIC_ACQUIRE); }   // written under g_done_mu (for the waiters) with a release store
int mtl_wait(uint64_t fence, uint64_t timeout_ns);
// Without timeline semaphores only the completion thread waits on the ring's fences, in submission order (a fence tells nothing of the submissions before
// it); everyone else waits for the completion thread to pass the fence (g_done), so a fence is never waited on while the commit resets it for reuse
static void wait_fence(uint64_t f) {
    if (!f) return;
    if (!V.has_timeline) { mtl_wait(f, ~0ull); return; }
    VkSemaphoreWaitInfo wi = {VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO, NULL, 0, 1, &g_timeline, &f};
    VkResult r = vkWaitSemaphores(V.dev, &wi, UINT64_MAX); if (r != VK_SUCCESS) vk_device_lost("GPU timeline wait", r);
}
// The slot's command buffers are reset on the completion thread once its submission is done (completion_main), not when the replay begins them again: an
// implicit reset at vkBeginCommandBuffer took 7% of Xenoblade Chronicles 3's replay thread at a submission's start and more at every part (its battles
// replay ~3,000 draws a frame on a thread that is the frame's limit). The slot is then taken only after the completion thread has passed it (mtl_wait, g_done)
// rather than as soon as the GPU has. DM_VK_X_NOPRERESET=1 (start-up): reset as they are begun
static int g_prereset = -1;
static void slot_recycle(vksub_t *s) {   // the GPU has passed this slot's last submission: free what it held, rewind its allocators
    if (g_prereset < 0) { const char *e = getenv("DM_VK_X_NOPRERESET"); g_prereset = !(e && atoi(e)); }
    if (g_prereset) mtl_wait(s->fence, ~0ull); else wait_fence(s->fence);
    pthread_mutex_lock(&g_df_mu); dfree_t *df = s->df; int ndf = s->ndf; s->df = NULL; s->ndf = s->capdf = 0; pthread_mutex_unlock(&g_df_mu);   // the list taken whole: a game thread may add to it meanwhile
    for (int i = 0; i < ndf; i++) {
        dfree_t *d = &df[i];
        if (d->kind == 0) { vkDestroyBuffer(V.dev, (VkBuffer)d->a, NULL); if (d->b) vkFreeMemory(V.dev, (VkDeviceMemory)d->b, NULL); }
        else if (d->kind == 1) { vkDestroyImage(V.dev, (VkImage)d->a, NULL); if (d->b) vkFreeMemory(V.dev, (VkDeviceMemory)d->b, NULL); }
        else if (d->kind == 4) { void img_sub_free_(void *); vkDestroyImage(V.dev, (VkImage)d->a, NULL); img_sub_free_(d->b); }
        else if (d->kind == 6) { void img_sub_free_(void *); vkDestroyBuffer(V.dev, (VkBuffer)d->a, NULL); img_sub_free_(d->b); }
        else if (d->kind == 2) vkDestroyImageView(V.dev, (VkImageView)d->a, NULL);
        else if (d->kind == 3) vkDestroyBufferView(V.dev, (VkBufferView)d->a, NULL);
        else if (d->kind == 5) vkDestroyPipeline(V.dev, (VkPipeline)d->a, NULL);
    }
    free(df);
    // Under memory pressure (vk_mem_tick), scratch blocks the slot's last SCRATCH_IDLE submissions did not touch go (the first stays): a long submission grows its slot's
    // scratch, which is kept for good otherwise, so one loading frame's worth stays with the slot (Super Mario Odyssey's first kingdom loads in one 3.3 s submission sent in
    // parts). Not after one unused submission: small submissions (texel readbacks) take slots of their own, so a slot can alternate between a small and a large one and
    // would make its 8 MB blocks again each time. With memory to spare, or DM_VK_SCRATCH_KEEP=1 (start-up), they are all kept, as before
    { enum { SCRATCH_IDLE = 4 }; static int keep = -1; if (keep < 0) { const char *e = getenv("DM_VK_SCRATCH_KEEP"); keep = e && atoi(e); }
      int o = 0, drop = !keep && atomic_load(&g_mem_pressure);
      for (int i = 0; i < s->nblk; i++) { scratch_blk *b = &s->blk[i];
          b->idle = b->used ? 0 : b->idle + 1;
          if (drop && o && b->idle >= SCRATCH_IDLE) { __atomic_fetch_sub(&g_scratch_bytes, b->size, __ATOMIC_RELAXED); vkDestroyBuffer(V.dev, b->b, NULL); vkFreeMemory(V.dev, b->m, NULL); continue; }
          b->used = 0; s->blk[o++] = *b; }
      s->nblk = o; }
    for (int i = 0; i < s->ndp; i++) vkResetDescriptorPool(V.dev, s->dp[i], 0);
    s->dp_cur = 0; s->dp_counted = -1;
    // The pool is not reset: each command buffer is reset as it is begun again (the pool allows it). A reset of the transient pool made Adreno's driver free the
    // command memory and map it again as the next submission grew (ioctl, mmap and munmap): in Xenoblade Chronicles 3's battles the submission's start took 21%
    // of the replay thread, now 9%, and frames went from about 42 to 38 ms
}
static vksub_t *cur(void) { if (g_cur < 0) die("[vk] no open submission"); return &g_slot[g_cur]; }
int vk_sub_open(void) { return g_cur >= 0; }
// A long submission is recorded into several command buffers, submitted together in order: Adreno's driver refuses a command buffer past some size at
// vkEndCommandBuffer (VK_ERROR_OUT_OF_HOST_MEMORY), which NEO's handheld frames reached at about the 712th draw. The caller has ended the render pass.
static void vk_cmd_split_(void);
static void pools_readback_barrier(VkCommandBuffer cb);
void vk_cmd_split(void) { extern int g_prof_on; extern uint64_t g_prof_ns[8]; struct timespec a, b; if (g_prof_on) clock_gettime(CLOCK_MONOTONIC, &a);
    vk_cmd_split_(); if (g_prof_on) { clock_gettime(CLOCK_MONOTONIC, &b); g_prof_ns[6] += (uint64_t)((b.tv_sec - a.tv_sec) * 1000000000ll + (b.tv_nsec - a.tv_nsec)); } }
static void vk_cmd_split_(void) {
    vksub_t *s = cur(); if (s->nmain_used == MAIN_CBS || s->nup_used == MAIN_CBS) return;
    pools_readback_barrier(s->main);
    if (vkEndCommandBuffer(s->main) < 0) { s->cb_err = 1; static int n; if (n++ < 3) VKLOG("[RED] a part of a long submission was refused at its end (part %d)", s->nmain_used); }
    // what is recorded so far goes to the GPU now, as a submission of its own (with its uploads first): Adreno refuses a single submission past about
    // 700 draws (NEO's handheld frames: VK_ERROR_OUT_OF_HOST_MEMORY at vkEndCommandBuffer whatever the draws were, and in one command buffer or several)
    const char *se = getenv("DM_VK_SUBMIT_SPLIT"); int send = !(se && !atoi(se));   // on unless DM_VK_SUBMIT_SPLIT=0
    if (send && !s->cb_err) {
        VkCommandBuffer cbs[2]; uint32_t n = 0;
        if (s->up_used) { vk_img_barrier_all(s->up); if (vkEndCommandBuffer(s->up) < 0) s->cb_err = 1; cbs[n++] = s->up; }
        cbs[n++] = s->main;
        if (!s->cb_err) {
            VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO, NULL, 0, NULL, NULL, n, cbs, 0, NULL};
            pthread_mutex_lock(&g_vk_queue_mu); VkResult r = vkQueueSubmit(V.q, 1, &si, VK_NULL_HANDLE); pthread_mutex_unlock(&g_vk_queue_mu);
            if (r) vk_device_lost("vkQueueSubmit (part)", r);
            { static int n; if (n++ < 3) VKLOG("a long submission: part %d sent early", s->nmain_used); }
            s->nmain_sent = s->nmain_used;
            if (s->up_used) {   // the next part records its uploads into a fresh upload buffer
                if (s->nup_used == s->nup_alloc) { VkCommandBufferAllocateInfo ai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, NULL, s->pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
                    VKCHK(vkAllocateCommandBuffers(V.dev, &ai, &s->ups[s->nup_alloc])); s->nup_alloc++; }
                s->up = s->ups[s->nup_used++]; s->up_used = 0;
            }
        }
    }
    if (s->nmain_used == s->nmain_alloc) { VkCommandBufferAllocateInfo ai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, NULL, s->pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
        VKCHK(vkAllocateCommandBuffers(V.dev, &ai, &s->mains[s->nmain_alloc])); s->nmain_alloc++; }
    s->main = s->mains[s->nmain_used++];
    VkCommandBufferBeginInfo bi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT}; VKCHK(vkBeginCommandBuffer(s->main, &bi)); g_cmd_gen++;
}   // outside a submission nothing may be recorded (present, a pool finalized between frames)
VkCommandBuffer vk_cmd(void) { return cur()->main; }
int vk_cmd_parts_left(void) { vksub_t *s = cur(); return MAIN_CBS - (s->nmain_used > s->nup_used ? s->nmain_used : s->nup_used); }   // parts vk_cmd_split can still begin (gfx_vk_exec.c pass splits)
uint64_t g_up_gen;   // upload command buffers begun (gfx_vk_tex.c lin_copy: once per upload buffer)
VkCommandBuffer vk_upload_cmd(void) {
    vksub_t *s = cur();
    if (!s->up_used) { VkCommandBufferBeginInfo bi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT}; VKCHK(vkBeginCommandBuffer(s->up, &bi)); s->up_used = 1; g_up_gen++; }
    return s->up;
}
void *vk_scratch(VkDeviceSize n, VkDeviceSize align, VkBuffer *buf, VkDeviceSize *off) {
    vksub_t *s = cur(); if (!align) align = 16;
    for (int i = 0; i < s->nblk; i++) {
        scratch_blk *b = &s->blk[i]; VkDeviceSize o = (b->used + align - 1) & ~(align - 1);
        if (o + n <= b->size) { b->used = o + n; *buf = b->b; *off = o; return b->p + o; }
    }
    if (s->nblk == s->capblk) { s->capblk = s->capblk ? 2 * s->capblk : 8; s->blk = realloc(s->blk, s->capblk * sizeof *s->blk); }
    scratch_blk *b = &s->blk[s->nblk++]; memset(b, 0, sizeof *b);
    static VkDeviceSize blk = 0; if (!blk) { const char *e = getenv("DM_VK_SCRATCH_MB"); blk = e && atoi(e) > 0 ? (VkDeviceSize)atoi(e) << 20 : SCRATCH_BLOCK; }
    b->size = n > blk ? (n + 0xffff) & ~0xffffull : blk;
    VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, NULL, 0, b->size, POOL_USAGE, VK_SHARING_MODE_EXCLUSIVE};
    VKCHK(vkCreateBuffer(V.dev, &bi, NULL, &b->b));
    VkMemoryRequirements req; vkGetBufferMemoryRequirements(V.dev, b->b, &req);
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, req.size, vk_mem_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, 0)};
    VKCHK(vkAllocateMemory(V.dev, &ai, NULL, &b->m)); VKCHK(vkBindBufferMemory(V.dev, b->b, b->m, 0)); __atomic_fetch_add(&g_scratch_bytes, b->size, __ATOMIC_RELAXED);
    void *m; VKCHK(vkMapMemory(V.dev, b->m, 0, VK_WHOLE_SIZE, 0, &m)); b->p = m;
    b->used = n; *buf = b->b; *off = 0; return b->p;
}
// The deferred frees have a lock of their own: the replay thread adds to its slot's list while it records (holding g_sub_lock for the whole submission), and a game
// thread that finalizes a pool (nvnMemoryPoolFinalize → mtl_pool_del) adds to the same list without g_sub_lock. Unlocked, two first adds to a recycled slot crashed
// Animal Crossing: New Horizons' release build (SIGSEGV in df_add: one thread had set capdf, the other wrote through the df still NULL). g_df_mu is above slot_recycle
static pthread_t g_sub_thread; static int g_recycling = -1;   // (under g_df_mu) the thread recording the open submission; the slot mtl_sub_begin is recycling
static void df_add(int kind, void *a, void *b) {
    // DM_VK_X_LEAK=<mask> (live, debugging): the kinds whose bit is set (1 buffers, 2 images, 4 image views, 8 buffer views, 16 images in a block's slot, 64 buffers in one) are never destroyed,
    // so no handle value is used twice (a cache keyed by a handle cannot meet a new object at an old address). Memory grows: for A/B runs only
    { const char *e = getenv("DM_VK_X_LEAK"); if (e && (atoi(e) >> kind & 1)) { static int n; if (!n++) VKLOG("[RED] DM_VK_X_LEAK=%s: freed Vulkan objects of those kinds are leaked", e); return; } }
    pthread_mutex_lock(&g_df_mu);
    if (g_cur >= 0) {
        vksub_t *s = &g_slot[g_cur]; if (s->ndf == s->capdf) { s->capdf = s->capdf ? 2 * s->capdf : 64; s->df = realloc(s->df, s->capdf * sizeof *s->df); }
        s->df[s->ndf++] = (dfree_t){kind, a, b};
        int other = !pthread_equal(pthread_self(), g_sub_thread);
        pthread_mutex_unlock(&g_df_mu);
        if (other) {   // (vk_device_lost: frees from a game thread while the replay records; one event per burst, with the count so far)
            static _Atomic uint64_t last, nx; uint64_t n = atomic_fetch_add(&nx, 1) + 1, t = pool_ns();
            if (n == 1 || !(n & (n - 1))) VKLOG("frees from another thread than the replay's while it records: %llu so far (this one a %s, thread %d)", (unsigned long long)n, ev_free_kind((uint64_t)kind), (int)gettid());
            if (t - atomic_load(&last) > 2000000ull) { atomic_store(&last, t); vk_ev(VKEV_XFREE, (uint64_t)kind, (uint64_t)(uintptr_t)a, n); } }
        return;
    }
    int rec = g_recycling >= 0;
    pthread_mutex_unlock(&g_df_mu);
    if (rec) { vk_ev(VKEV_RECYCLE_FREE, (uint64_t)kind, (uint64_t)(uintptr_t)a, 0);   // the case mtl_sub_begin used to free too early
        static _Atomic uint64_t nr; uint64_t n = atomic_fetch_add(&nr, 1) + 1;
        if (n == 1 || !(n & (n - 1))) VKLOG("a free from thread %d while a submission slot was recycled (%llu so far): before the fix it was freed once the slot's last submission was done, not every submission so far", (int)gettid(), (unsigned long long)n); }
    {   // outside a submission (a pool finalized between frames): after everything submitted so far
        wait_fence(g_fence);
        if (kind == 0) { vkDestroyBuffer(V.dev, (VkBuffer)a, NULL); if (b) vkFreeMemory(V.dev, (VkDeviceMemory)b, NULL); }
        else if (kind == 1) { vkDestroyImage(V.dev, (VkImage)a, NULL); if (b) vkFreeMemory(V.dev, (VkDeviceMemory)b, NULL); }
        else if (kind == 4) { void img_sub_free_(void *); vkDestroyImage(V.dev, (VkImage)a, NULL); img_sub_free_(b); }
        else if (kind == 6) { void img_sub_free_(void *); vkDestroyBuffer(V.dev, (VkBuffer)a, NULL); img_sub_free_(b); }
        else if (kind == 2) vkDestroyImageView(V.dev, (VkImageView)a, NULL);
        else if (kind == 5) vkDestroyPipeline(V.dev, (VkPipeline)a, NULL);
        else vkDestroyBufferView(V.dev, (VkBufferView)a, NULL);
    }
}
// Image memory. Small images share blocks: each allocation the driver makes is a mapping of the process (Adreno maps them all), and a game with thousands of textures
// ran towards the kernel's per-process mapping limit (Xenoblade Chronicles 3: about 9,400 driver mappings in its first area, 2,216 of them 172 KB). Images up to
// IMG_SLOT_MAX take a slot of a block (64 slots, 2 MB to IMG_BLOCK bytes), in size classes 2^(k/2) x 4 KB apart (a slot is at most 41% larger than the image); larger ones, or
// ones that need more than 4 KB alignment, get memory of their own. The texel buffer rows of gfx_vk_tex.c ("texel buffer reads of textures": up to 256 buffers of 8 to 64 KB)
// take slots too, freed through vk_defer_free_buffer_sub. A buffer is a linear resource beside the images' optimal ones, which bufferImageGranularity keeps apart: a block
// holds one class, and theirs (8 KB and up) are multiples of 4 KB, so the caller shares blocks only where the device's granularity is at most 4 KB (gfx_vk_tex.c tb2d_new)
enum { IMG_CLASSES = 18, IMG_BLOCK = 32 << 20 };
#define IMG_SLOT_MAX ((VkDeviceSize)2 << 20)
typedef struct imgblk { VkDeviceMemory m; uint32_t type, cls, nslot, nfree; uint64_t bits[128]; struct imgblk *next; } imgblk;   // bits: 1 = slot free
typedef struct { imgblk *b; uint32_t slot; } imgsub;
static imgblk *g_imgblk[IMG_CLASSES]; static pthread_mutex_t g_imgblk_mu = PTHREAD_MUTEX_INITIALIZER;
static VkDeviceSize img_class_size(int c) { return (c & 1 ? 6144ull : 4096ull) << (c >> 1); }   // 4K, 6K, 8K, 12K, 16K, 24K, ... 2M
VkDeviceMemory vk_image_memory(const VkMemoryRequirements *req, uint32_t type, VkDeviceSize *off, void **sub) {
    *off = 0; *sub = NULL;
    int c = 0; while (c < IMG_CLASSES && img_class_size(c) < req->size) c++;
    static int blocks = -1; if (blocks < 0) { const char *e = getenv("DM_VK_IMG_BLOCKS"); blocks = !(e && !atoi(e)); }   // DM_VK_IMG_BLOCKS=0 (start-up, A/B): every image gets memory of its own
    if (!blocks || c == IMG_CLASSES || req->size > IMG_SLOT_MAX || req->alignment > 4096) {   // memory of its own
        VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, req->size, type}; VkDeviceMemory m;
        return vkAllocateMemory(V.dev, &ai, NULL, &m) ? VK_NULL_HANDLE : m;
    }
    pthread_mutex_lock(&g_imgblk_mu);
    imgblk *b = g_imgblk[c]; while (b && (b->type != type || !b->nfree)) b = b->next;
    if (!b) {
        b = calloc(1, sizeof *b); b->type = type; b->cls = (uint32_t)c; VkDeviceSize bs = img_class_size(c) * 64; if (bs < (2 << 20)) bs = 2 << 20; if (bs > IMG_BLOCK) bs = IMG_BLOCK; b->nslot = (uint32_t)(bs / img_class_size(c));   // 64 slots, 2 MB to 32 MB
        VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, (VkDeviceSize)b->nslot * img_class_size(c), type};
        if (vkAllocateMemory(V.dev, &ai, NULL, &b->m)) { pthread_mutex_unlock(&g_imgblk_mu); free(b); return VK_NULL_HANDLE; }
        for (uint32_t i = 0; i < b->nslot; i++) b->bits[i >> 6] |= 1ull << (i & 63);
        b->nfree = b->nslot; b->next = g_imgblk[c]; g_imgblk[c] = b;
    }
    uint32_t i = 0; while (!b->bits[i >> 6]) i += 64; i += (uint32_t)__builtin_ctzll(b->bits[i >> 6]);
    b->bits[i >> 6] &= ~(1ull << (i & 63)); b->nfree--;
    pthread_mutex_unlock(&g_imgblk_mu);
    imgsub *s = malloc(sizeof *s); s->b = b; s->slot = i; *sub = s; *off = (VkDeviceSize)i * img_class_size(c);
    return b->m;
}
static void img_sub_free(imgsub *s) {   // the slot is free again; blocks are kept (the next images of the class take them)
    pthread_mutex_lock(&g_imgblk_mu); s->b->bits[s->slot >> 6] |= 1ull << (s->slot & 63); s->b->nfree++; pthread_mutex_unlock(&g_imgblk_mu); free(s);
}
void vk_defer_free_buffer(VkBuffer b, VkDeviceMemory m) { df_add(0, (void *)b, (void *)m); }
void vk_defer_free_image_sub(VkImage i, void *sub) { df_add(4, (void *)i, sub); }
void vk_defer_free_buffer_sub(VkBuffer b, void *sub) { df_add(6, (void *)b, sub); }
void img_sub_free_(void *s) { img_sub_free((imgsub *)s); }
void vk_defer_free_image(VkImage i, VkDeviceMemory m) { df_add(1, (void *)i, (void *)m); }
void vk_defer_free_view(VkImageView v) { df_add(2, (void *)v, NULL); }
void vk_defer_free_bview(VkBufferView v) { df_add(3, (void *)v, NULL); }
void vk_defer_free_pipeline(VkPipeline p) { df_add(5, (void *)p, NULL); }
// Descriptor pools: the allocator counts what each set takes and moves to a new pool before any count runs out. Adreno's driver does not refuse an
// allocation past a pool's sizes: it succeeds and the submission then fails as a whole at vkEndCommandBuffer (VK_ERROR_OUT_OF_HOST_MEMORY; NEO's
// handheld frames with 32-slot texture arrays crossed the old 8192 combined-sampler limit at about the 712th draw)
enum { DP_SETS = 4096 };
static const uint32_t DP_CAP[9] = {[VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC] = 16384, [VK_DESCRIPTOR_TYPE_SAMPLER] = 1024, [VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER] = 65536, [VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE] = 1024,
    [VK_DESCRIPTOR_TYPE_STORAGE_IMAGE] = 2048, [VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER] = 4096, [VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER] = 2048,
    [VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER] = 32768, [VK_DESCRIPTOR_TYPE_STORAGE_BUFFER] = 4096};
static nvn_hmap g_dsl_need = {.klen = sizeof(VkDescriptorSetLayout)}; static pthread_mutex_t g_dsl_mu = PTHREAD_MUTEX_INITIALIZER;
void vk_dsl_register(VkDescriptorSetLayout l, const VkDescriptorSetLayoutBinding *b, uint32_t n) {   // what one set of this layout takes, by type
    uint32_t *need = calloc(9, sizeof *need);
    for (uint32_t i = 0; i < n; i++) if ((uint32_t)b[i].descriptorType < 9) need[b[i].descriptorType] += b[i].descriptorCount;
    pthread_mutex_lock(&g_dsl_mu); uint32_t *old = nvn_hm_put(&g_dsl_need, &l, need); pthread_mutex_unlock(&g_dsl_mu);
    free(old);   // (a non-dispatchable handle may be the same value for two identical layouts: the counts are the same, the older array goes)
}
VkDescriptorSet vk_alloc_set(VkDescriptorSetLayout l) {
    vksub_t *s = cur();
    pthread_mutex_lock(&g_dsl_mu); const uint32_t *need = nvn_hm_get(&g_dsl_need, &l); pthread_mutex_unlock(&g_dsl_mu);
    for (;;) {
        if (s->dp_cur == s->ndp) {
            VkDescriptorPoolSize sz[9]; uint32_t nz = 0;
            for (int t = 0; t < 9; t++) if (DP_CAP[t]) sz[nz++] = (VkDescriptorPoolSize){(VkDescriptorType)t, DP_CAP[t]};
            VkDescriptorPoolCreateInfo pi = {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, NULL, 0, DP_SETS, nz, sz};
            if (s->ndp == s->capdp) { s->capdp = s->capdp ? 2 * s->capdp : 4; s->dp = realloc(s->dp, s->capdp * sizeof *s->dp); }
            VKCHK(vkCreateDescriptorPool(V.dev, &pi, NULL, &s->dp[s->ndp++]));
        }
        if (s->dp_cur != s->dp_counted) { memset(s->dp_used, 0, sizeof s->dp_used); s->dp_sets = 0; s->dp_counted = s->dp_cur; }
        int fits = s->dp_sets < DP_SETS;
        if (need) for (int t = 0; t < 9 && fits; t++) if (need[t] && s->dp_used[t] + need[t] > DP_CAP[t]) fits = 0;
        if (!fits) { s->dp_cur++; continue; }
        VkDescriptorSetAllocateInfo ai = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, NULL, s->dp[s->dp_cur], 1, &l};
        VkDescriptorSet set; VkResult r = vkAllocateDescriptorSets(V.dev, &ai, &set);
        if (r == VK_SUCCESS) { s->dp_sets++; if (need) for (int t = 0; t < 9; t++) s->dp_used[t] += need[t]; return set; }
        if (r != VK_ERROR_OUT_OF_POOL_MEMORY && r != VK_ERROR_FRAGMENTED_POOL) die("[vk] vkAllocateDescriptorSets: %d", r);
        s->dp_cur++;
    }
}

// ---------------- submissions: begin, CPU-visible effects, commit ----------------
static void post(post_op o) { vksub_t *s = cur(); if (s->npost == s->cappost) { s->cappost = s->cappost ? 2 * s->cappost : 64; s->post = realloc(s->post, s->cappost * sizeof *s->post); } s->post[s->npost++] = o; }
void mtl_init(void) { vk_init(); }
static int g_shadow_pools;
static void pools_readback_barrier(VkCommandBuffer cb) {
    if (!g_shadow_pools) return;
    // The last part can be dropped after earlier ones were sent; each part must publish its writes for the CPU merge.
    VkMemoryBarrier b = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, NULL, VK_ACCESS_MEMORY_WRITE_BIT, VK_ACCESS_HOST_READ_BIT};
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &b, 0, NULL, 0, NULL);
}
static void begin_segment(int continuing) {
    vk_init();
    pthread_mutex_lock(&g_sub_lock);
    // the next slot of the ring (g_cur is -1 between submissions, so it cannot say where the ring is: every submission took slot 0 and waited in slot_recycle
    // for the one before to finish on the GPU, which kept the replay of a frame from overlapping the GPU work of the last)
    // The slot becomes the open one (g_cur, which df_add reads) only once it is recycled. Published before, a free from a game thread in between (nvnMemoryPoolFinalize
    // of a pool: its buffer, its images and their views; under synchronous replay nothing holds that thread back) joined the list the recycle frees as soon as the
    // slot's last submission is done, NSLOT submissions ago, while the newer ones the GPU had not finished could still read that memory. Meanwhile df_add waits
    // for every submission so far, as between two submissions
    static int next; int idx = next; next = (next + 1) % g_nslot; vksub_t *s = &g_slot[idx];
    pthread_mutex_lock(&g_df_mu); g_recycling = idx; pthread_mutex_unlock(&g_df_mu);
    slot_recycle(s);
    pthread_mutex_lock(&g_df_mu); g_recycling = -1; g_cur = idx; g_sub_thread = pthread_self(); pthread_mutex_unlock(&g_df_mu);
    s->npost = 0; s->up_used = 0; s->ngw = 0;
    { const char *e = getenv("DM_VK_POOL_READBACK_RANGES"); s->readback_ranges = e && atoi(e); }
    VkCommandBufferBeginInfo bi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    s->main = s->mains[0]; s->nmain_used = 1; s->cb_err = 0; s->up = s->ups[0]; s->nup_used = 1; s->nmain_sent = 0;
    VKCHK(vkBeginCommandBuffer(s->main, &bi)); g_cmd_gen++;
    // copied pools: what the game wrote before submitting goes into the GPU copy before any part of the submission can reach the GPU (DM_VK_CB_DRAWS sends
    // parts early; synced at the commit, those parts read the copy as the last submission left it), and only once no earlier submission still reads it
    pthread_rwlock_rdlock(&g_pool_mu); int shadow = 0; for (int i = 0; i < g_npool; i++) shadow |= g_pool[i].shadow != NULL; pthread_rwlock_unlock(&g_pool_mu);
    g_shadow_pools = shadow;
    if (shadow) {
        int diag = mem_diag_on(); uint64_t t = diag ? mem_diag_ns() : 0;
        mtl_wait(g_fence, ~0ull); if (diag) mem_diag_note(0, t, 0);
        vk_pools_sync(NULL);
    } else if (vk_quirk(VQ_ZC_FLUSH)) {
        vk_pools_sync(NULL);
    }   // (after the completion thread's copy-back of the last submission, not only its GPU work)
    if (g_tsq) { vkCmdResetQueryPool(s->main, g_tsq, 2 * (uint32_t)g_cur, 2); vkCmdWriteTimestamp(s->main, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, g_tsq, 2 * (uint32_t)g_cur); }
    if (g_cq) vkCmdResetQueryPool(s->main, g_cq, (uint32_t)g_cur * CQ, CQ);
    s->ncq = 0;
    s->noq = 0; s->oq_ok = g_oq && V.has_hqr;
    if (g_oq && !V.has_hqr && __atomic_load_n(&g_oq_want, __ATOMIC_RELAXED)) { vkCmdResetQueryPool(s->main, g_oq, (uint32_t)g_cur * OQ, OQ); s->oq_ok = 1; }
    g_npass[g_cur] = 0; if (pass_times_on()) vkCmdResetQueryPool(s->main, g_pq, (uint32_t)(g_cur * PASSQ * 2), PASSQ * 2);
    if (continuing) vk_exec_resume(); else vk_exec_reset();
}
void mtl_sub_begin(void) { begin_segment(0); }
void vk_sub_resume(void) { begin_segment(1); }
void mtl_sub_event(volatile uint32_t *val, uint32_t mode, uint32_t v) { post((post_op){1, val, mode, v, 0, 0, -1, 0}); }
void mtl_sub_counter(uint64_t addr, uint32_t type) {
    vksub_t *s = cur(); int q = -1;
    if (g_cq && (type == 0 || type == 0x10) && s->ncq < CQ) { q = g_cur * CQ + s->ncq++; vkCmdWriteTimestamp(vk_cmd(), VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, g_cq, (uint32_t)q); }
    post((post_op){2, NULL, 0, 0, addr, type, q, 0});
}
// occlusion queries (gfx_vk_exec.c occ_*): a query begun in the open pass (-1 none: no pool, range not reset, OQ used), ended there, and the operations the completion
// thread applies in command order
int vk_oq_begin(void) {
    vksub_t *s = cur(); if (!s->oq_ok || s->noq >= OQ) return -1;
    int q = g_cur * OQ + s->noq++; vkCmdBeginQuery(vk_cmd(), g_oq, (uint32_t)q, V.has_oq_precise ? VK_QUERY_CONTROL_PRECISE_BIT : 0); return q;
}
void vk_oq_end(int q) { vkCmdEndQuery(vk_cmd(), g_oq, (uint32_t)q); }
void vk_oq_post(int kind, int q) { post((post_op){kind == OCC_SEG ? 4 : kind == OCC_RESET ? 5 : kind == OCC_LOST ? 6 : 7, NULL, 0, 0, 0, 0, q, 0}); }
void vk_oq_report(uint64_t addr, int ent, uint32_t seq, uint64_t frame) { post((post_op){3, NULL, 0, seq, addr, NVN_COUNTER_TYPE_SAMPLES_PASSED, ent, frame}); }
static VkMemoryBarrier2 full_barrier(void) {
    return (VkMemoryBarrier2){VK_STRUCTURE_TYPE_MEMORY_BARRIER_2, NULL, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT,
                              VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT};
}
void vk_img_barrier_all(VkCommandBuffer cb) {
    VkMemoryBarrier b = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, NULL, VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT, VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT};
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &b, 0, NULL, 0, NULL);
}
void vk_gpu_wrote(uint64_t a, uint64_t n);
void vk_ubd_read(uint64_t a, uint64_t n, uint8_t *dst);
int dm_guest_readable(uint64_t a, size_t n); int dm_guest_as_contains(uintptr_t a);   // host/hle_svc.c
const char *dm_module_at(uint64_t a, size_t n);   // host/loader.c
// Why [a, a + n) has no GPU buffer (vk_buf_at found none), into out, and in *cpu whether the CPU can read all of it now (1) for a copy from its bytes (mtl_sub_copy):
// BW_POOL a chunk of a pool with no buffer (a lazy one that could not be given one: pool_back said why), BW_ACROSS across chunks of a pool with no bridge over them
// (pool_find said why), BW_PAST running past a pool's end, BW_SPARSE in a sparse virtual pool whose pages there are not one physical run (unmapped ones read as zeros),
// BW_GONE in a pool removed since (POOL_GONE), BW_HEAP / BW_ALIAS the guest's heap or its mapped alias pages in no pool, BW_MODULE a module's image, BW_GUEST elsewhere in
// the guest's address space (pages that may not be mapped), BW_OUTSIDE none of them (the host's own memory). A pool's chunks are the game's own memory as the CPU maps it
// (a zero-copy chunk's pages are its buffer's), so their bytes are readable where the GPU has no buffer for them
enum { BW_POOL = 1, BW_ACROSS, BW_PAST, BW_SPARSE, BW_GONE, BW_HEAP, BW_ALIAS, BW_MODULE, BW_GUEST, BW_OUTSIDE };
static int vk_buf_why(uint64_t a, uint64_t n, char *out, size_t on, int *cpu) {
    int k = 0, lazy = 0, rd = 0; uint64_t base = 0, end = 0, lo = 0, hi = 0, gone = 0, below = 0, below_end = 0; const char *mod = NULL;
    if (!n) n = 1;
    if (nvn_sparse_address_pool(a, n)) k = BW_SPARSE;   // (its pages' runs are pools of their own: a range over two is not one pool's)
    pthread_rwlock_rdlock(&g_pool_mu);
    for (int i = 0; i < g_npool && !k; i++) { const vkpool_t *p = &g_pool[i];
        if (p->lo <= a && p->lo >= below) { below = p->lo; below_end = p->hi; }
        if (a < p->lo || a >= p->hi) continue;
        base = p->base; end = p->end; lo = p->lo; hi = p->hi; lazy = __atomic_load_n(&p->lazy, __ATOMIC_ACQUIRE);
        k = a + n <= p->hi ? BW_POOL : a + n <= p->end ? BW_ACROSS : BW_PAST; }
    for (unsigned j = 0; j < POOL_GONE && j < g_npool_gone && !k; j++) { unsigned e = (g_npool_gone - 1 - j) % POOL_GONE;   // the newest first
        if (a >= g_pool_gone[e].base && a + n <= g_pool_gone[e].end) { k = BW_GONE; base = g_pool_gone[e].base; end = g_pool_gone[e].end; gone = g_pool_gone[e].fence; } }
    pthread_rwlock_unlock(&g_pool_mu);
    if (k != BW_SPARSE && k != BW_POOL && k != BW_ACROSS) { rd = dm_guest_readable(a, n); if (!rd) mod = dm_module_at(a, n); }
    if (!k) k = rd == 1 ? BW_HEAP : rd == 2 ? BW_ALIAS : mod ? BW_MODULE : dm_guest_as_contains((uintptr_t)a) ? BW_GUEST : BW_OUTSIDE;
    if (cpu) *cpu = k == BW_POOL || k == BW_ACROSS || k == BW_SPARSE || rd || mod;
    const char *where = rd == 1 ? "in the guest heap" : rd == 2 ? "in mapped alias pages" : mod ? "in a module's image" : "where the CPU cannot read it";
    unsigned long long A = base, B = end - base, L = lo, H = hi - lo; char nb[96] = "no pool below it";
    if (below_end) snprintf(nb, sizeof nb, "the nearest below: %#llx +%#llx, ends %#llx before it", (unsigned long long)below, (unsigned long long)(below_end - below), (unsigned long long)(a - below_end));
    switch (k) {
    case BW_POOL: snprintf(out, on, "in the memory pool %#llx +%#llx, its chunk %#llx +%#llx without a buffer (%s)", A, B, L, H, lazy == 2 ? "lazy, it could not be given one" : lazy ? "lazy, not given one yet" : "none made"); break;
    case BW_ACROSS: snprintf(out, on, "across chunks of the memory pool %#llx +%#llx with no bridge buffer over them (from its chunk %#llx +%#llx)", A, B, L, H); break;
    case BW_PAST: snprintf(out, on, "from the memory pool %#llx +%#llx %#llx bytes past its end, %s", A, B, (unsigned long long)(a + n - end), where); break;
    case BW_SPARSE: snprintf(out, on, "in a sparse virtual pool, its pages there not one physical run (unmapped ones read as zeros)"); break;
    case BW_GONE: snprintf(out, on, "in the memory pool %#llx +%#llx, finalized in submission %llu (this is %llu), %s", A, B, (unsigned long long)gone, (unsigned long long)(mtl_last_fence() + 1), where); break;
    case BW_HEAP: case BW_ALIAS: case BW_MODULE: snprintf(out, on, "%s%s%s, in no memory pool (%s)", where, mod ? " " : "", mod ? mod : "", nb); break;
    case BW_GUEST: snprintf(out, on, "in the guest's address space outside its open heap, mapped alias pages and every memory pool (%s)", nb); break;
    default: snprintf(out, on, "outside the guest's address space, every module's image and every memory pool"); break;
    }
    return k;
}
// A copy whose source has no GPU buffer (vk_buf_why), from memory the CPU can read: its bytes as a GPU read sees them at this point of the command stream, taken now
// into scratch memory (vk_cpu_ready first waits for the GPU writes to it that may not be done; vk_ubd_read applies the uniform updates in flight, and reads a sparse
// pool through its page table), then copied in command order as any copy. Romance of the Three Kingdoms 8 Remake copied 1,024 bytes from 0x7a1e424000 into a pool at
// 0x798aa67400 at 5.6 s (Retroid Pocket 6), and the copy was dropped ("[RED] buffer copy outside the memory pools", once a run). On the Switch the GPU reads only pool
// memory, so the host lost the range's pool or its buffer (the line says which); the game's bytes there are still what the copy would read. Up to CPU_COPY_MAX a copy:
// a larger one, or memory the CPU cannot read, is dropped with a [RED] line that says where it is. So is a copy into memory with no GPU buffer (its bytes would have to
// come back from the GPU after the submission)
enum { CPU_COPY_MAX = 16 << 20 };
static uint64_t g_cpucopy_n, g_cpucopy_bytes, g_copy_red;   // copies from the CPU's bytes, their bytes; copies dropped
static void copy_red(const char *side, uint64_t src, uint64_t dst, uint64_t n, const char *why) {
    uint64_t k = ++g_copy_red;
    if (k <= 8 || !(k & (k - 1))) LOG("[RED] [vk] buffer copy outside the memory pools (%#llx → %#llx, %llu bytes): its %s is %s; dropped (%llu so far)", (unsigned long long)src, (unsigned long long)dst,
                                      (unsigned long long)n, side, why, (unsigned long long)k);
}
// A copy or fill INTO a chunk of a pool that has no GPU buffer yet (a lazy chunk a file read was still writing into, which pool_back puts off; or one that
// could not be given one): no GPU work has used those bytes yet (draws over it were drawn with a zero buffer or skipped), so the copy's bytes go straight into the
// game's memory by the CPU, in command order (after the GPU writes to the source are done), through dm_guest_write_prepare as the host's file reads do; the chunk's
// buffer, made later over that memory, takes them over. Romance of the Three Kingdoms 8 Remake (1.0.1-9, Retroid Pocket 6) copied 1 KB, 1 KB and 4 KB from its heap
// into such a chunk 13.7 s in, the copies were dropped ("its destination is in the memory pool …, its chunk … without a buffer (lazy, not given one yet)"), and the
// strategy screen's 3D view stayed black
static uint64_t g_cpudst_n, g_cpudst_bytes;
static int copy_into_guest(uint64_t src, uint64_t dst, uint64_t n, int fill, uint32_t value, char *why, size_t wn) {
    int dk = vk_buf_why(dst, n, why, wn, NULL);
    if ((dk != BW_POOL && dk != BW_ACROSS) || n > CPU_COPY_MAX) return 0;
    uint8_t *tmp = NULL;
    if (!fill) {
        VkBuffer xb; VkDeviceSize xo; int scpu = 1; char sw[384];
        if (!vk_buf_at(src, n, &xb, &xo)) vk_buf_why(src, n, sw, sizeof sw, &scpu);
        if (!scpu || !(tmp = malloc((size_t)n))) return 0;
        vk_cpu_ready(src, n); vk_ubd_read(src, n, tmp);   // (the source as a GPU read sees it here: its GPU writes done, the uniform updates in flight applied)
    }
    dm_guest_write_prepare((void *)(uintptr_t)dst, (size_t)n);
    if (fill) { uint32_t *d = (uint32_t *)(uintptr_t)dst; for (uint64_t i = 0; i < n / 4; i++) d[i] = value; }
    else { memcpy((void *)(uintptr_t)dst, tmp, (size_t)n); free(tmp); }
    uint64_t c = ++g_cpudst_n; g_cpudst_bytes += n;
    if (c <= 8 || !(c & (c - 1))) LOG("[vk] buffer %s %#llx → %#llx, %llu bytes: its destination is %s; written into the game's memory by the CPU, which the chunk's buffer takes over when it is made (%llu so far, %.1f KB)",
                                      fill ? "fill" : "copy", (unsigned long long)src, (unsigned long long)dst, (unsigned long long)n, why, (unsigned long long)c, g_cpudst_bytes / 1024.0);
    return 1;
}
void mtl_sub_copy(uint64_t src, uint64_t dst, uint64_t n) {
    VkBuffer sb, db; VkDeviceSize so, dof; char why[384]; int cpu = 0;
    if (!n) return;
    if (!vk_buf_at(dst, n, &db, &dof)) { if (copy_into_guest(src, dst, n, 0, 0, why, sizeof why)) return; vk_buf_why(dst, n, why, sizeof why, NULL); copy_red("destination", src, dst, n, why); return; }
    if (!vk_buf_at(src, n, &sb, &so)) {
        int k = vk_buf_why(src, n, why, sizeof why, &cpu);
        if (!cpu || n > CPU_COPY_MAX) { if (cpu) snprintf(why + strlen(why), sizeof why - strlen(why), ", over the %d MB a copy is taken from the CPU's bytes", CPU_COPY_MAX >> 20); copy_red("source", src, dst, n, why); return; }
        uint64_t c = ++g_cpucopy_n; g_cpucopy_bytes += n;
        if (c <= 8 || !(c & (c - 1))) LOG("%s[vk] buffer copy %#llx → %#llx, %llu bytes: its source is %s; copied from the CPU's bytes (%llu copies so far, %.1f KB)", k == BW_GONE ? "[RED] " : "",
                                          (unsigned long long)src, (unsigned long long)dst, (unsigned long long)n, why, (unsigned long long)c, g_cpucopy_bytes / 1024.0);   // (from a pool already gone: a stale command)
        vk_cpu_ready(src, n);   // (before the scratch: it may end this part of the submission)
    }
    vk_end_pass_land();
    VkCommandBuffer cb = vk_cmd();
    if (cpu) { uint8_t *p = vk_scratch(n, 16, &sb, &so); vk_ubd_read(src, n, p); }
    vk_img_barrier_all(cb);
    VkBufferCopy r = {so, dof, n}; vkCmdCopyBuffer(cb, sb, db, 1, &r);
    vk_img_barrier_all(cb); vk_gpu_wrote(dst, n);
}
void mtl_sub_fill(uint64_t dst, uint64_t n, uint32_t value) {
    VkBuffer db; VkDeviceSize dof;
    if (!n) return;
    if (!vk_buf_at(dst, n, &db, &dof)) { char why[384]; if (copy_into_guest(0, dst, n & ~3ull, 1, value, why, sizeof why)) return; VKRED_ONCE(2, "buffer fill outside the memory pools"); return; }
    vk_end_pass_land();
    VkCommandBuffer cb = vk_cmd(); vk_img_barrier_all(cb);
    vkCmdFillBuffer(cb, db, dof, n & ~3ull, value);
    vk_img_barrier_all(cb); vk_gpu_wrote(dst, n);
}
// an inline uniform update (UpdateUniformBuffer): the bytes are taken at record time, copied in GPU order from scratch memory
// Inline uniform updates (UpdateUniformBuffer) are deferred instead of ending the render pass (as nvn_mtl.m's ubd_*): a copy cannot run inside a pass, and
// ending it stores every attachment and loads it again in the next pass, which on a tiler is a round trip of the whole tile memory per update (Unity updates
// before nearly every draw: NEO had about 145 passes for 148 draws a frame). NVN applies the update in command order, so a draw after it whose uniform
// binding overlaps it reads a shadow: memory with the deferred updates applied in order (vk_ubd_shadow). The real copies are made in order when a pass
// ends anyway, and at the end of the submission (vk_ubd_land), so later passes, copies, dispatches and the CPU see them as before.
typedef struct { uint64_t lo, hi; VkBuffer sb; VkDeviceSize so; const uint8_t *p; uint8_t *own; } ubd_t;   // p: the bytes for CPU readers (own, or the scratch copy); own: their heap copy, freed with the entry
enum { UBD_MAX = 512 };
static ubd_t g_ubd[UBD_MAX]; static int g_nubd; extern int g_ubd_heap; uint64_t g_ubd_gen = 1, g_ubd_landed, g_ubd_shadows, g_ubd_bytes, g_ns_submit, g_ubd_superseded;
void vk_end_pass_land(void);
void vk_sub_update(uint64_t dst, const void *data, uint64_t n) {
    VkBuffer db, sb; VkDeviceSize dof, so;
    if (!n) return;
    if (!vk_buf_at(dst, n, &db, &dof)) { VKRED_ONCE(3, "uniform update outside the memory pools"); return; }
    { static uint64_t wa; static char wl[32]; extern const char *g_env_ubd_watch; const char *w = g_env_ubd_watch; extern uint64_t g_tex_frame;   // DM_VK_UBD_WATCH=<address> (live): every update there, any size
      if (w && strcmp(w, wl)) { snprintf(wl, sizeof wl, "%s", w); wa = strtoull(w, NULL, 16); }
      if (w && wa && dst == wa) { static int k; if (k++ < 20000) VKLOG("watch: update %#llx +%llu present %llu", (unsigned long long)dst, (unsigned long long)n, (unsigned long long)g_tex_frame); } }
    { extern uint64_t g_trap_size, g_trap_lo, g_trap_hi, g_tex_frame; extern int g_trap_left;   // DM_VK_UBD_TRAP (gfx_vk_exec.c cbuf_desc)
      // DM_VK_UBD_TRAP_X0=<lo>:<hi> (live): only an update whose first float is in that range (one hit's light table among the battle's: Engage's knight, x ≈ 37.5)
      int x0ok = 1; { extern const char *g_env_ubd_trap_x0; const char *x0 = g_env_ubd_trap_x0; float lo, hi, f0; if (x0 && sscanf(x0, "%f:%f", &lo, &hi) == 2 && n >= 4) { memcpy(&f0, data, 4); x0ok = f0 >= lo && f0 <= hi; } }
      if (g_trap_size && n == g_trap_size && x0ok) { static int k; g_trap_lo = dst; g_trap_hi = dst + n; g_trap_left = getenv("DM_VK_UBD_TRAP_N") ? atoi(getenv("DM_VK_UBD_TRAP_N")) : 64;   // DM_VK_UBD_TRAP_N=<bindings logged per trap> (live)
        if (k++ < 400) { float f[8]; memcpy(f, data, sizeof f); VKLOG("trap: uniform update of %llu bytes at %#llx, present %llu: %g %g %g %g %g %g %g %g", (unsigned long long)n,
              (unsigned long long)dst, (unsigned long long)g_tex_frame, f[0], f[1], f[2], f[3], f[4], f[5], f[6], f[7]); } } }
    // an update of exactly the range of a deferred one supersedes it: the older one goes (Unity rewrites the same few constant buffers before every draw,
    // so the list keeps about one entry per buffer region, which keeps the landing to a few copies and the shadows cheap to build)
    for (int i = g_nubd - 1; i >= 0; i--) if (g_ubd[i].lo == dst && g_ubd[i].hi == dst + n) { free(g_ubd[i].own); memmove(&g_ubd[i], &g_ubd[i + 1], sizeof *g_ubd * (size_t)(g_nubd - i - 1)); g_nubd--; g_ubd_superseded++; break; }
    if (g_nubd == UBD_MAX) vk_end_pass_land();   // too many distinct ranges: they land now
    uint8_t *p = vk_scratch(n, 4, &sb, &so); memcpy(p, data, n);
    // The shadows read the update's bytes again (vk_ubd_read), and the scratch copy is the wrong place to read them from: it is mapped GPU memory, host-visible and
    // coherent but on Adreno not cached (write-combined), where a read costs many times a write. Breath of the Wild rewrites the same 64 bytes of a block about 460
    // times a frame and builds about 280 shadows from them: the memcpy calls that read those bytes back were 17 to 33% of a Galaxy S25 Ultra's replay thread
    // (DM_VK_PROF: 12-27% for the in-flight list, 5-6% for this one), against 3-4% for the 18 MB a frame of bindings copied out of pool memory. An update of up
    // to 4 KB keeps a copy in ordinary memory for them, freed with its entry; a larger one is read from scratch as before (its second copy would cost more than its
    // few reads). Switched within one run, standing in that game's woods (4,850 draws, Turnip 26.2.3): descriptor sets 7.0 -> 4.7 ms a frame, the replay 12.8 ->
    // 11.3 ms, vk_ubd_read 25-39% -> 6% of the samples. DM_VK_UBD_HEAP=0 (live): none, as before
    uint8_t *own = g_ubd_heap && n <= 4096 ? malloc(n) : NULL; if (own) memcpy(own, data, n);
    g_ubd[g_nubd++] = (ubd_t){dst, dst + n, sb, so, own ? own : p, own}; g_ubd_gen++;
}
// the draw bisection (gfx_vk_exec.c draw_allowed): the outcome of this submission
extern int g_bis_on, g_bis_lo, g_bis_hi, g_bis_trace, g_bis_var; void vk_bisect_reset_count(void);
static void vk_bisect_result(int ok) {
    static int done, draws_seen; extern uint32_t g_sub_ops[64]; int nd = (int)(g_sub_ops[25] + g_sub_ops[26]);
    if (done) {   // the found draw: one change per submission, then the draw is no longer traced
        if (g_bis_trace >= 0) {
            static const char *what[] = {"as recorded", "depth bias values 0", "no depth bias", "dummy textures", "vertex offset 0", "zero vertex buffer", "in a new pass", "skipped alone (the rest drawn)", "without their fragment shader", "with zero uniform buffers", "with their quad draws skipped", "with all but their quad draws skipped"};
            VKLOG("bisection: draws from %d on %s: %s", g_bis_trace, what[g_bis_var], ok ? "ACCEPTED" : "refused");
            if (++g_bis_var > 11) { g_bis_trace = -1; g_bis_var = 0; }
        }
        vk_bisect_reset_count(); return; }
    if (!g_bis_on) { if (!ok) { g_bis_on = 1; g_bis_lo = 0; g_bis_hi = nd + 1; draws_seen = nd; VKLOG("bisecting the refused submission's %d draws", nd); } vk_bisect_reset_count(); return; }
    int mid = (g_bis_lo + g_bis_hi) / 2;
    if (ok) g_bis_lo = mid; else g_bis_hi = mid;
    if (g_bis_hi - g_bis_lo <= 1) { done = 1; g_bis_on = 0; g_bis_trace = g_bis_lo; VKLOG("bisection: draw %d of %d is the first the driver refuses (traced in the next submission)", g_bis_lo, draws_seen); }
    vk_bisect_reset_count();
}
void vk_ubd_land_drop(void) { for (int i = 0; i < g_nubd; i++) free(g_ubd[i].own); g_nubd = 0; g_ubd_gen++; }
// Landed updates still in flight: their copies are queued but the GPU may not have run them, so memory may not hold them yet; a shadow built on the
// CPU (vk_ubd_read) applies them over memory until their submission completes. Without this a shadow mixed the newest update with the frame before's
// memory (shadows detached from moving characters, far pedestrians flickering).
typedef struct { uint64_t lo, hi, fence; const uint8_t *data; uint8_t *own; } ubd_infl_t;   // data: the update's bytes: its heap copy (own, freed when the entry goes), or its submission's scratch memory, which is not reused before that submission completes
static ubd_infl_t *g_infl; static int g_ninfl, g_capinfl;
static void infl_prune(void) {
    uint64_t done = vk_fence_done(); int o = 0;
    for (int i = 0; i < g_ninfl; i++) if (g_infl[i].fence > done) g_infl[o++] = g_infl[i]; else free(g_infl[i].own);
    g_ninfl = o;
}
static void sub_gpu_wrote(uint64_t a, uint64_t n);
extern int g_x_inflkeep;
void vk_ubd_land(VkCommandBuffer cb) {   // outside a render pass
    if (!g_nubd) return;
    infl_prune();
    for (int i = 0; i < g_nubd; i++) {
        if (g_ninfl == g_capinfl) { g_capinfl = g_capinfl ? 2 * g_capinfl : 256; g_infl = realloc(g_infl, sizeof *g_infl * (size_t)g_capinfl); }
        // (the bytes used to be copied into the heap here: a malloc, memcpy and free of up to 64 KB per update, for bytes the scratch memory keeps anyway)
        // An in-flight update of exactly this range goes: this one is applied after it and covers all of it, and completes no earlier, so no reader sees the older
        // one again (at most one such entry, as every landing does this). Breath of the Wild lands the same ranges of one 64 KB block at each pass's end, about 55
        // updates a frame, and they stayed listed until their submissions completed: vk_ubd_read copied every one of them over each shadow it built, 27% of a
        // Galaxy S25 Ultra's replay thread in that loop's memcpy calls and 12% with this (DM_VK_PROF; before vk_sub_update's heap copies, which took most of the
        // rest: switched within one run the replay was 12.9 ms with this and 13.1 without). DM_VK_UBD_KEEP=1 (live): all kept, as before
        for (int k = g_x_inflkeep ? -1 : g_ninfl - 1; k >= 0; k--) if (g_infl[k].lo == g_ubd[i].lo && g_infl[k].hi == g_ubd[i].hi) { free(g_infl[k].own); memmove(&g_infl[k], &g_infl[k + 1], sizeof *g_infl * (size_t)(g_ninfl - k - 1)); g_ninfl--; break; }
        g_infl[g_ninfl++] = (ubd_infl_t){g_ubd[i].lo, g_ubd[i].hi, g_fence + 1, g_ubd[i].p, g_ubd[i].own};   // the fence of the submission being recorded; the heap copy goes with it
    }
    vk_img_barrier_all(cb);
    for (int i = 0; i < g_nubd; i++) {
        uint64_t dst = g_ubd[i].lo, n = g_ubd[i].hi - dst; VkBuffer db; VkDeviceSize dof;
        if (nvn_sparse_address_pool(dst, n) && !nvn_sparse_address_translate(dst, n, &dst)) { vk_readback_unknown(); continue; }
        if (vk_buf_at(dst, n, &db, &dof)) {
            VkBufferCopy r = {g_ubd[i].so, dof, n}; vkCmdCopyBuffer(cb, g_ubd[i].sb, db, 1, &r); sub_gpu_wrote(dst, n);
        }
    }
    vk_img_barrier_all(cb);
    g_ubd_landed += (uint64_t)g_nubd; g_nubd = 0; g_ubd_gen++;
}
int vk_ubd_overlaps(uint64_t a, uint64_t n) { for (int i = 0; i < g_nubd; i++) if (g_ubd[i].lo < a + n && a < g_ubd[i].hi) return 1; return 0; }
// GPU writes to pool memory (buffer copies and fills, texture → buffer copies, storage buffers of dispatches) whose submission may not have completed:
// until it has, a CPU read of that memory (vk_ubd_read: a shadow, a handle in a uniform buffer) may see the bytes from before them or after them
typedef struct { uint64_t lo, hi, fence; } gpuw_t;
static gpuw_t *g_gw; static size_t g_ngw, g_cgw; uint64_t g_ubd_racy;
int g_vk_cpu_ready = 1;   // refreshed by replay at each submission (DM_VK_CPU_READY)
static void sub_gpu_wrote(uint64_t a, uint64_t n) {   // into the open submission's list (pools_copy_back)
    if (g_cur < 0 || !n) return;
    vksub_t *s = &g_slot[g_cur]; uint64_t lo = a, hi = a + n, bd = ~0ull; int best = -1;
    for (int k = 0; k < s->ngw; k++) { uint64_t d = lo > s->gw[k].hi ? lo - s->gw[k].hi : s->gw[k].lo > hi ? s->gw[k].lo - hi : 0; if (d < bd) { bd = d; best = k; } }
    if (best >= 0 && (bd <= 65536 || s->ngw == GW_SUB)) { if (lo < s->gw[best].lo) s->gw[best].lo = lo; if (hi > s->gw[best].hi) s->gw[best].hi = hi; }
    else { s->gw[s->ngw].lo = lo; s->gw[s->ngw].hi = hi; s->ngw++; }
}
static int gpu_physical_range(uint64_t *a, uint64_t n) {
    if (!nvn_sparse_address_pool(*a, n)) return 1;
    uint64_t physical;
    if (!nvn_sparse_address_translate(*a, n, &physical)) return 0;
    *a = physical; return 1;
}
void vk_gpu_wrote(uint64_t a, uint64_t n) {
    if (!n || a > UINT64_MAX - n) return;
    if (!gpu_physical_range(&a, n)) { vk_readback_unknown(); return; }   // a fragmented sparse write cannot be narrowed to one physical interval
    uint64_t f = g_fence + 1;
    for (size_t i = g_ngw; i-- > 0 && g_gw[i].fence == f;) if (g_gw[i].lo <= a && a + n <= g_gw[i].hi) return;
    if (g_ngw == g_cgw) {
        uint64_t done = vk_fence_done(); size_t o = 0;
        for (size_t i = 0; i < g_ngw; i++) if (g_gw[i].fence > done) g_gw[o++] = g_gw[i];
        g_ngw = o;
    }
    // nxnative gw_add: never evict live writes. The old bounded diagnostic
    // history was allowed to forget a dependency; a readiness check cannot.
    if (g_ngw == g_cgw) {
        if (g_cgw > SIZE_MAX / 2 / sizeof *g_gw) die("[vk] GPU write tracking size overflow");
        size_t capacity = g_cgw ? g_cgw * 2 : 512;
        gpuw_t *next = realloc(g_gw, capacity * sizeof *next);
        if (!next) die("[vk] cannot track live GPU buffer writes");
        g_gw = next; g_cgw = capacity;
    }
    g_gw[g_ngw++] = (gpuw_t){a, a + n, f};
    sub_gpu_wrote(a, n);
}
int vk_gpu_pending(uint64_t a, uint64_t n) {
    if (!n || a > UINT64_MAX - n || !g_ngw) return 0;
    int mapped = gpu_physical_range(&a, n);
    uint64_t done = vk_fence_done();
    if (!mapped) {   // a fragmented sparse read can overlap any mapped physical run
        for (size_t i = g_ngw; i-- > 0 && g_gw[i].fence > done;) return 1;
        return 0;
    }
    for (size_t i = g_ngw; i-- > 0 && g_gw[i].fence > done;) if (g_gw[i].lo < a + n && a < g_gw[i].hi) return 1;
    return 0;
}
// Port of nxnative 26c898e4e / 1f01e28c cpu_access_ready and gw_wait_prior.
// Called only by replay, before this command allocates descriptors or scratch.
// Target inline updates are already visible through vk_ubd_read. Any updates
// still deferred are later than all tracked GPU writes (GPU producers land
// them first), so they are the donor's later cpu_known ranges. Fills and
// already-landed updates conservatively retain the GPU wait on this backend.
void vk_cpu_ready(uint64_t a, uint64_t n) {
    if (!g_vk_cpu_ready || !n || a > UINT64_MAX - n) return;
    uint64_t guest_a = a;
    int mapped = gpu_physical_range(&a, n);
    uint64_t done = vk_fence_done();
    if (!mapped) {   // a fragmented sparse read cannot be narrowed to one physical interval; wait conservatively
        for (size_t i = g_ngw; i-- > 0 && g_gw[i].fence > done;) {
            const gpuw_t *w = &g_gw[i];
            if (w->fence <= g_fence) mtl_wait(w->fence, UINT64_MAX);
            else { mtl_wait(mtl_sub_commit(), UINT64_MAX); vk_sub_resume(); }
            return;
        }
        return;
    }
    // Appends and compaction preserve fence order. Only the live suffix matters;
    // waiting for its newest uncovered overlap also completes every older one.
    for (size_t i = g_ngw; i-- > 0 && g_gw[i].fence > done;) {
        const gpuw_t *w = &g_gw[i];
        if (w->lo >= a + n || a >= w->hi) continue;
        uint64_t at = a > w->lo ? a : w->lo;
        uint64_t end = a + n < w->hi ? a + n : w->hi;
        uint64_t guest_at = guest_a + (at - a), guest_end = guest_at + (end - at);
        while (guest_at < guest_end) {
            uint64_t covered = guest_at;
            for (int j = 0; j < g_nubd; j++) {
                const ubd_t *k = &g_ubd[j];
                if (guest_at >= k->lo && guest_at < k->hi && k->hi > covered) covered = k->hi;
            }
            if (covered == guest_at) break;
            guest_at = covered < guest_end ? covered : guest_end;
        }
        if (guest_at == guest_end) continue;   // deferred bytes cover prior and open producers alike
        if (w->fence <= g_fence) mtl_wait(w->fence, UINT64_MAX);
        else { mtl_wait(mtl_sub_commit(), UINT64_MAX); vk_sub_resume(); }
        return;
    }
}
// what a GPU read of [a, a + n) sees at this point of the command stream, into dst (memory, then the deferred updates in order)
void vk_ubd_read(uint64_t a, uint64_t n, uint8_t *dst) {
    if (vk_gpu_pending(a, n)) { static int k; g_ubd_racy++; if (k < 20) { k++; int cov = 0; for (int i = 0; i < g_nubd; i++) if (g_ubd[i].lo <= a && a + n <= g_ubd[i].hi) cov = 1;
        VKLOG("[RED] a CPU read of %#llx +%llu (%s) overlaps a GPU write not known to be complete", (unsigned long long)a, (unsigned long long)n, cov ? "covered by a deferred update" : "partly from memory"); } }
    if (nvn_sparse_address_pool(a, n)) nvn_sparse_address_copy(a, dst, n);
    else memcpy(dst, (const void *)(uintptr_t)a, n);
    if (g_ninfl) { uint64_t done = vk_fence_done();
        for (int i = 0; i < g_ninfl; i++) { if (g_infl[i].fence <= done) continue; uint64_t lo = g_infl[i].lo > a ? g_infl[i].lo : a, hi = g_infl[i].hi < a + n ? g_infl[i].hi : a + n;
            if (lo < hi) memcpy(dst + (lo - a), g_infl[i].data + (lo - g_infl[i].lo), hi - lo); } }
    for (int i = 0; i < g_nubd; i++) { uint64_t lo = g_ubd[i].lo > a ? g_ubd[i].lo : a, hi = g_ubd[i].hi < a + n ? g_ubd[i].hi : a + n;
        if (lo < hi) memcpy(dst + (lo - a), g_ubd[i].p + (lo - g_ubd[i].lo), hi - lo); }
}
// a uniform binding [a, a + n) that deferred updates overlap: its shadow (0 when none overlaps). Shadows are kept per (address, size) until the next update.
int vk_ubd_shadow(uint64_t a, uint64_t n, VkBuffer *buf, VkDeviceSize *off) {
    if (!g_nubd || !vk_ubd_overlaps(a, n)) return 0;   // (a binding no deferred update touches reads memory on the GPU, after the in-flight copies: no shadow needed)
    enum { NC = 64 }; static struct { uint64_t a, n, gen; VkBuffer b; VkDeviceSize o; } c[NC];
    unsigned k = (unsigned)((a ^ n * 0x9E3779B97F4A7C15ull) >> 6) % NC;
    extern int g_x_noshc; if (c[k].a == a && c[k].n == n && c[k].gen == g_ubd_gen && !g_x_noshc) { *buf = c[k].b; *off = c[k].o; return 1; }
    uint8_t *d = vk_scratch(n, V.props.limits.minUniformBufferOffsetAlignment, buf, off); vk_ubd_read(a, n, d); g_ubd_bytes += n;
    c[k].a = a; c[k].n = n; c[k].gen = g_ubd_gen; c[k].b = *buf; c[k].o = *off; g_ubd_shadows++;
    return 1;
}
void mtl_sub_index(const uint64_t *h, int n) { (void)h; (void)n; }
void mtl_exec_rest(const uint64_t *h, int n) { (void)h; (void)n; }

// completion: a queue of committed submissions, each with its CPU-visible effects
typedef struct cpend { uint64_t fence, frame; post_op *ops; int n; int slot, rslot; int npass, noq; pass_meta pmeta[PASSQ]; struct cpend *next; } cpend;   // noq: occlusion queries used
static cpend *g_ch, *g_ct; static pthread_mutex_t g_cmu = PTHREAD_MUTEX_INITIALIZER; static pthread_cond_t g_ccv = PTHREAD_COND_INITIALIZER;
uint64_t guest_ns(void);
static uint64_t gpu_ticks(void) { uint64_t g = guest_ns(); if (!g) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); g = (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec; } return g * DM_GAME_GPU_TICK_NUM / 625; }   // profile gpu_tick_rate: 19.2 MHz (12 per 625 ns) or 614.4 MHz (384)
// GPU time per NVN frame (the sum of its submissions' timestamp spans), for the timing line's GPU column: the frame a submission belongs to is the one being replayed
static uint64_t g_cur_frame, g_frame_gpu[64], g_frame_gpu_of[64];
void mtl_set_frame(uint64_t f) { __atomic_store_n(&g_cur_frame, f, __ATOMIC_RELAXED); }
double mtl_gpu_ms(uint64_t f) { return g_frame_gpu_of[f % 64] == f + 1 ? g_frame_gpu[f % 64] / 1e6 : -1; }
double vk_gpu_ms_recent(void) {   // the latest finished frame's GPU time among the last 8 (-1: none known)
    uint64_t f = __atomic_load_n(&g_cur_frame, __ATOMIC_RELAXED);
    for (uint64_t k = 2; k < 8 && k <= f; k++) { double g = mtl_gpu_ms(f - k); if (g >= 0) return g; }
    return -1;
}
// DM_VK_PASS_SPIKE=<ms> (read at start-up, with DM_VK_PASS_TIMES; default 25): a frame whose timed passes and dispatches, or whose submissions, take more than that lists its costliest
// ones, to find what a one-frame GPU spike drew (Tears of the Kingdom: 25-180 ms frames among 10-13 ms ones while fighting). Completion thread only
static uint64_t g_sf_frame = ~0ull; static struct { double ms; pass_meta m; } g_sf[PASSQ * 4]; static int g_nsf; static double g_sf_tot;
static void pass_spike_add(double ms, const pass_meta *m) { g_sf_tot += ms; if (g_nsf < PASSQ * 4) { g_sf[g_nsf].ms = ms; g_sf[g_nsf].m = *m; g_nsf++; } }
static void pass_spike_flush(void) {
    static double lim = -1; if (lim < 0) { const char *e = getenv("DM_VK_PASS_SPIKE"); lim = e && atof(e) > 0 ? atof(e) : 25; }
    double fg = g_sf_frame != ~0ull ? mtl_gpu_ms(g_sf_frame) : -1;   // the frame's submissions end to end: a spike outside the timed passes shows as the difference
    if (g_sf_frame != ~0ull && (g_sf_tot > lim || fg > lim)) {
        for (int i = 0; i < g_nsf && i < 6; i++) for (int j = i + 1; j < g_nsf; j++) if (g_sf[j].ms > g_sf[i].ms) { __typeof__(g_sf[0]) x = g_sf[i]; g_sf[i] = g_sf[j]; g_sf[j] = x; }
        char b[1200]; int o = snprintf(b, sizeof b, "GPU spike: frame %llu, %.2f ms in %d passes and dispatches (frame GPU %.2f ms, %.2f outside them):", (unsigned long long)g_sf_frame, g_sf_tot, g_nsf, fg, fg - g_sf_tot);
        for (int i = 0; i < g_nsf && i < 6 && o < (int)sizeof b - 100; i++) { const pass_meta *m = &g_sf[i].m;
            if (m->fmt == PT_DISPATCH) o += snprintf(b + o, sizeof b - (size_t)o, " #%u %.2f ms (dispatch %ux%ux%u);", m->fidx, g_sf[i].ms, m->w, m->h, m->draws);
            else o += snprintf(b + o, sizeof b - (size_t)o, " #%u %.2f ms (%ux%u fmt %u, %u draws);", m->fidx, g_sf[i].ms, m->w, m->h, m->fmt, m->draws & 0xffff); }
        VKLOG("%s", b);
    }
    g_nsf = 0; g_sf_tot = 0;
}
// The completion thread waits for each submission in order, in steps of 250 ms. One not done after DM_VK_HANG_S seconds (start-up, default 1.5; 0 waits without
// steps, as before) is taken for a GPU hang: the log gets one [RED] line, the pipelines first used since the last finished submission (gfx_vk_exec.c
// vk_hang_report) and, with DM_VK_CRUMBS=1, the last pass the GPU finished, and the log file is flushed to storage at once (fsync). Luigi's Mansion 3 on Turnip
// froze the whole device about four seconds after its GPU stopped (the GPU time in the frame line stayed at its last value, 3.8 ms), with nothing past the last
// frame line in the log; the wait goes on afterwards, and a submission that finishes late after all is logged too
void vk_hang_report(uint64_t late, uint64_t done);
static void completion_wait(uint64_t f) {
    static double hang_s = -1; if (hang_s < 0) { const char *e = getenv("DM_VK_HANG_S"); hang_s = e ? atof(e) : 1.5; if (hang_s < 0) hang_s = 0;
        VKLOG("GPU hang watch: %s", hang_s > 0 ? "a submission not done after DM_VK_HANG_S seconds is reported, and the log flushed" : "off (DM_VK_HANG_S=0)"); if (hang_s > 0) VKLOG("GPU hang watch: %.2f s", hang_s); }
    VkFence fe = V.has_timeline ? VK_NULL_HANDLE : g_fring[f % NFRING];
    if (hang_s <= 0) {
        if (V.has_timeline) wait_fence(f); else { VkResult r = vkWaitForFences(V.dev, 1, &fe, VK_TRUE, UINT64_MAX); if (r != VK_SUCCESS) vk_device_lost("GPU fence wait", r); }
        return; }
    struct timespec ts0; clock_gettime(CLOCK_MONOTONIC, &ts0); int told = 0;
    for (;;) {
        VkResult r;
        if (V.has_timeline) { VkSemaphoreWaitInfo wi = {VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO, NULL, 0, 1, &g_timeline, &f}; r = vkWaitSemaphores(V.dev, &wi, 250000000ull); }
        else r = vkWaitForFences(V.dev, 1, &fe, VK_TRUE, 250000000ull);
        struct timespec ts1; clock_gettime(CLOCK_MONOTONIC, &ts1); double el = (double)(ts1.tv_sec - ts0.tv_sec) + (double)(ts1.tv_nsec - ts0.tv_nsec) / 1e9;
        if (r == VK_SUCCESS) { if (told) { VKLOG("[hang] submission %llu finished after all, %.2f s after its wait began", (unsigned long long)f, el); fflush(stderr); } return; }
        if (r != VK_TIMEOUT) { vk_device_lost(V.has_timeline ? "GPU timeline wait" : "GPU fence wait", r); return; }
        if (!told && el >= hang_s) { told = 1;
            uint64_t done = 0; if (V.has_timeline) vkGetSemaphoreCounterValue(V.dev, g_timeline, &done);
            VKLOG("[RED] [hang] GPU submission %llu not done after %.2f s (the GPU finished %llu): a GPU hang? (DM_VK_HANG_S)", (unsigned long long)f, el, (unsigned long long)done);
            vk_hang_report(f, done);
            fflush(stderr); fsync(fileno(stderr)); }
    }
}
// This fork's: the GPU clock's unit, measured. A driver reports its timestamps' unit (timestampPeriod) from the counter's nominal rate; the bundled Turnip takes
// 19.2 MHz, and on the Retroid Pocket Nova (Adreno 740) its timestamps ran at 0.631 of real time (102.2 s of them over 162.0 s, FINAL FANTASY RESONANCE's field):
// every GPU time in the log read 37% short, and so did the counter timestamps the game reads (an engine's dynamic resolution then sees headroom it does not have).
// The submissions' end timestamps against the CPU's clock, over windows of 3 to 10 s: two windows in a row that agree within 2% set the scale (within 2% of 1 it
// stays 1: the measurement's own error). DM_VK_TS_SCALE=<factor> sets it instead (1 = the driver's unit as it is).
static double g_ts_k = 1.0;
static double ts_period(void) { return (double)V.props.limits.timestampPeriod * g_ts_k; }   // ns per timestamp tick
static void ts_calibrate(uint64_t tend) {
    static int fixed = -1; if (fixed < 0) { const char *e = getenv("DM_VK_TS_SCALE"); double v = e ? strtod(e, NULL) : 0; fixed = v > 0; if (fixed) { g_ts_k = v; VKLOG("GPU clock: timestamps scaled by %.3f (DM_VK_TS_SCALE)", v); } }
    if (fixed) return;
    static uint64_t t0, c0; static double prev;
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); uint64_t c = (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
    if (!t0 || tend <= t0 || c - c0 > 10000000000ull) { t0 = tend; c0 = c; prev = 0; return; }
    if (c - c0 < 3000000000ull) return;
    double k = (double)(c - c0) / ((double)(tend - t0) * (double)V.props.limits.timestampPeriod);
    t0 = tend; c0 = c;
    if (!(k > 0.4 && k < 2.5)) { prev = 0; return; }
    if (prev > 0 && k > prev * 0.98 && k < prev * 1.02) { double nk = (k + prev) / 2; if (nk > 0.98 && nk < 1.02) nk = 1;
        if (nk > g_ts_k * 1.01 || nk < g_ts_k * 0.99) { static int n; if (n++ < 6) VKLOG("GPU clock: the driver's timestamps run at %.3f of real time (measured over two windows): GPU times and the game's counter timestamps are scaled by %.3f", 1 / nk, nk); g_ts_k = nk; } }
    prev = k;
}
static void *completion_main(void *a) {
    (void)a; pthread_setname_np(pthread_self(), "dm-vk-complete");
    for (;;) {
        pthread_mutex_lock(&g_cmu);
        while (!g_ch) pthread_cond_wait(&g_ccv, &g_cmu);
        cpend *c = g_ch; pthread_mutex_unlock(&g_cmu);
        completion_wait(c->fence);
        if (g_shadow_pools && c->rslot >= 0) pools_copy_back(&g_slot[c->rslot]);
        if (g_tsq && c->slot >= 0) { uint64_t t[2]; if (vkGetQueryPoolResults(V.dev, g_tsq, 2 * (uint32_t)c->slot, 2, sizeof t, t, 8, VK_QUERY_RESULT_64_BIT) == VK_SUCCESS && t[1] > t[0])
            { ts_calibrate(t[1]); uint64_t ns = (uint64_t)((double)(t[1] - t[0]) * ts_period()); g_gpu_ns += ns; int k = (int)(c->frame % 64);
              { int nvn_seq_active(void); uint64_t now_ns(void); static uint64_t last_end; if (nvn_seq_active()) VKLOG("[seq] %.3f GPU ran host fence %llu for %.2f ms; its start %.2f ms after the end of the one before (the GPU's own clock)", now_ns() / 1e6, (unsigned long long)c->fence, ns / 1e6, last_end && t[0] > last_end ? (double)(t[0] - last_end) * ts_period() / 1e6 : 0.0); last_end = t[1]; }   // (this fork's: DM_NVN_SEQ)
              if (g_frame_gpu_of[k] != c->frame + 1) { g_frame_gpu[k] = 0; g_frame_gpu_of[k] = c->frame + 1; } g_frame_gpu[k] += ns; } }
        if (g_pq && pass_times_on() && c->slot >= 0) {   // this submission's passes
            int np = c->npass; uint64_t t[PASSQ * 2];
            if (c->frame != g_sf_frame) { pass_spike_flush(); g_sf_frame = c->frame; }
            if (np && vkGetQueryPoolResults(V.dev, g_pq, (uint32_t)(c->slot * PASSQ * 2), (uint32_t)np * 2, sizeof t, t, 8, VK_QUERY_RESULT_64_BIT) == VK_SUCCESS)
                for (int i = 0; i < np; i++) if (t[2 * i + 1] > t[2 * i]) { pass_spike_add((double)(t[2 * i + 1] - t[2 * i]) * ts_period() / 1e6, &c->pmeta[i]); int f = (int)c->pmeta[i].fidx; g_pacc[f] += (double)(t[2 * i + 1] - t[2 * i]) * ts_period() / 1e6; g_pcnt[f]++; g_plast[f] = c->pmeta[i]; if (f + 1 > g_pmax) g_pmax = f + 1; }
        }
        // occlusion queries: each one's result with its availability (a dropped submission, c->slot -1: none of them counts, the counter is unknown until the next reset)
        static uint64_t oqr[OQ][2]; int oq_got = 0;
        if (c->noq && c->slot >= 0 && vkGetQueryPoolResults(V.dev, g_oq, (uint32_t)(c->rslot * OQ), (uint32_t)c->noq, sizeof oqr, oqr, 16, VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WITH_AVAILABILITY_BIT) >= 0) oq_got = 1;
        uint64_t now = gpu_ticks(), tend = 0;
        if (g_tsq && c->slot >= 0) { uint64_t t[2]; if (vkGetQueryPoolResults(V.dev, g_tsq, 2 * (uint32_t)c->slot, 2, sizeof t, t, 8, VK_QUERY_RESULT_64_BIT) == VK_SUCCESS) tend = t[1]; }
        // Counter timestamps: one affine map of the GPU clock onto the guest's unit, anchored at the submission's end and at its completion.
        // The guest clock freezes while the game is held (pause menu, background, the system keyboard: guest_clock_freeze_for) and the GPU
        // counter keeps running, so the map is re-anchored when its end leads now. Now leading the map's end by 100 ms also catches a counter
        // wrap (a driver with fewer valid timestamp bits) and slow drift; a report then never lands past the guest clock.
        static uint64_t g_ts_o; static int g_ts_set; uint64_t ts_end = now;
        if (tend) {
            uint64_t qe = (uint64_t)((double)tend * ts_period() * DM_GAME_GPU_TICK_NUM / 625);   // GPU ticks → NVN ticks, the guest's 625/12 ns unit (625/384 with gpu_tick_rate 614.4)
            if (!g_ts_set || g_ts_o + qe > now || now - (g_ts_o + qe) > 100000000ull * DM_GAME_GPU_TICK_NUM / 625) { g_ts_o = now - qe; g_ts_set = 1; }   // 100 ms in NVN ticks
            ts_end = g_ts_o + qe;
        }
        for (int i = 0; i < c->n; i++) {
            post_op *o = &c->ops[i];
            if (o->kind == 1) { if (o->mode == 1) *o->val += o->v; else *o->val = o->v; continue; }
            if (o->kind >= 4) {   // the running counter (vk_occ.h)
                int kind = o->kind == 4 ? OCC_SEG : o->kind == 5 ? OCC_RESET : o->kind == 6 ? OCC_LOST : OCC_BROKEN, qi = o->q - c->rslot * OQ;
                int ok = kind != OCC_SEG || (oq_got && qi >= 0 && qi < c->noq && oqr[qi][1]); if (!ok) g_occ_done[4]++;
                occ_apply(&g_occ_c, kind, ok, ok && kind == OCC_SEG ? oqr[qi][0] : 0); continue; }
            if (o->kind == 3) {   // a samples-passed report: the counter now (unknown: 1 << 20, as before), and its address's entry for the replay's conditions
                occ_val r = occ_take(&g_occ_c, V.has_oq_precise); uint64_t rec[2] = {occ_guest(r), now}; memcpy((void *)(uintptr_t)o->addr, rec, sizeof rec);
                if (o->q >= 0) occ_ent_put(&g_occ_ent[o->q], o->v, r, o->aux);
                g_occ_done[0]++; g_occ_done[!r.known ? 3 : r.lost ? 5 : r.v ? 2 : 1]++; continue; }
            // The guest measures frame time as the difference of two reports; back-dating each to its own submission's completion compressed
            // that difference (the completion thread drains several submissions in one burst), so Unreal's automatic resolution read 17 ms of a
            // frame that took 33 ms and raised the resolution. A report without a usable query takes the submission's end on the same map.
            uint64_t ts = ts_end, tq = 0;
            if (o->q >= 0 && tend && vkGetQueryPoolResults(V.dev, g_cq, (uint32_t)o->q, 1, 8, &tq, 8, VK_QUERY_RESULT_64_BIT) == VK_SUCCESS && tq && tq <= tend)
                ts = g_ts_o + (uint64_t)((double)tq * ts_period() * DM_GAME_GPU_TICK_NUM / 625);
            // render_cond: a timestamp report's counter field is 0, as on the GPU (gfx_vk_exec.c render_cond evaluates conditions on it)
            uint64_t rec[2] = {o->type == 0 || o->type == 0x10 ? (DM_GAME_RENDER_COND ? 0 : ts) : o->type == NVN_COUNTER_TYPE_SAMPLES_PASSED ? (1u << 20) : 0, ts}; memcpy((void *)(uintptr_t)o->addr, rec, sizeof rec);
        }
        if (c->noq && V.has_hqr) vkResetQueryPool(V.dev, g_oq, (uint32_t)(c->rslot * OQ), (uint32_t)c->noq);   // before the slot can be taken again (g_done below)
        pthread_mutex_lock(&g_cmu); g_ch = c->next; if (!g_ch) g_ct = NULL; pthread_mutex_unlock(&g_cmu);
        if (g_prereset > 0 && c->rslot >= 0) { vksub_t *s = &g_slot[c->rslot];   // its command buffers reset here (slot_recycle); the slot is not taken before g_done passes this fence
            if (s->fence == c->fence) { for (int i = 0; i < s->nmain_alloc; i++) vkResetCommandBuffer(s->mains[i], 0); for (int i = 0; i < s->nup_alloc; i++) vkResetCommandBuffer(s->ups[i], 0); } }
        { int nvn_seq_active(void); uint64_t now_ns(void); if (nvn_seq_active()) VKLOG("[seq] %.3f GPU done host fence %llu", now_ns() / 1e6, (unsigned long long)c->fence); }   // (this fork's: DM_NVN_SEQ)
        pthread_mutex_lock(&g_done_mu); if (c->fence > g_done) __atomic_store_n(&g_done, c->fence, __ATOMIC_RELEASE); pthread_cond_broadcast(&g_done_cv); pthread_mutex_unlock(&g_done_mu);
        __atomic_store_n(&g_done_ns, pool_ns(), __ATOMIC_RELAXED);
        free(c->ops); free(c);
    }
    return NULL;
}
static void completion_start(void) { pthread_t t; if (pthread_create(&t, NULL, completion_main, NULL)) die("[vk] completion thread"); pthread_detach(t); }

// DM_VK_MEMLOG=<s>: every s seconds a line with the process's memory (/proc/self/status: resident anonymous / file / shared, swapped), the system's (/proc/meminfo, memory pressure
// from /proc/pressure/memory) and the pools made zero-copy (hardware buffers: never swapped) or copied; then the pools live by what holds them, the GPU memory as the kernel driver
// counts it, and the backend's own images, pipelines, scratch and shader code (mem_line, in the memory section at the end, which also writes it after a trim). Android's
// low-memory killer ends a game with SIGKILL and nothing in its log;
// sampling from outside (dumpsys meminfo, run-as) stalled for half a minute under that pressure on an AYN Thor (Pokemon Pokopia, 2026-11-02), and these reads do not
static long kb_of(const char *buf, const char *key) { const char *p = strstr(buf, key); return p ? strtol(p + strlen(key), NULL, 10) : -1; }
static int slurp_small(const char *path, char *buf, size_t n) {
    FILE *f = fopen(path, "r"); if (!f) return 0;
    size_t k = fread(buf, 1, n - 1, f); fclose(f); buf[k] = 0; return 1;
}
static void mem_line(const char *why);
static void *memlog_main(void *arg) {
    unsigned s = (unsigned)(uintptr_t)arg;
    for (;;) { sleep(s); mem_line(NULL); }
    return NULL;
}
static void memlog_start(void) {
    const char *e = getenv("DM_VK_MEMLOG"); int s = e ? atoi(e) : 0; if (s <= 0) return;
    pthread_t t; if (!pthread_create(&t, NULL, memlog_main, (void *)(uintptr_t)s)) pthread_detach(t);
}
uint64_t mtl_sub_commit(void) {
    { void vk_prof_end(void); vk_prof_end(); }
    vksub_t *s = cur();
    vk_end_pass_land();
    pools_readback_barrier(s->main);
    if (g_tsq) vkCmdWriteTimestamp(s->main, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, g_tsq, 2 * (uint32_t)g_cur + 1);
    VkResult er = vkEndCommandBuffer(s->main); if (s->cb_err && er >= 0) er = VK_ERROR_OUT_OF_HOST_MEMORY;
    if (er < 0) {   // the driver refused something recorded in it: logged with what the submission held, then it is dropped and the game goes on
        extern uint32_t g_sub_ops[64]; char ops[600]; int o = 0;
        for (int i = 0; i < 64 && o < (int)sizeof ops - 16; i++) if (g_sub_ops[i]) o += snprintf(ops + o, sizeof ops - (size_t)o, " %d:%u", i, g_sub_ops[i]);
        static int n; if (n++ < 3) VKLOG("[RED] vkEndCommandBuffer failed (%d): submission dropped; record ops (op:count)%s", er, ops);
        vk_bisect_result(0);
        if (s->nmain_sent) {   // parts already sent may still run: nothing more is submitted (the submission below only signals its fence)
            s->nmain_sent = s->nmain_used; s->up_used = 0; s->cb_err = 0; s->no_ts = 1; vk_ubd_land_drop();
        } else {
            vkResetCommandPool(V.dev, s->pool, 0); VkCommandBufferBeginInfo bi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
            s->main = s->mains[0]; s->nmain_used = 1; s->cb_err = 0; s->no_ts = 1;   // no timestamps: the slot's queries still hold an older submission's
            if (s->nup_used > 1) { s->up = s->ups[0]; s->nup_used = 1; }
            VKCHK(vkBeginCommandBuffer(s->main, &bi)); g_cmd_gen++; s->up_used = 0; vk_ubd_land_drop();
            pools_readback_barrier(s->main);
            VKCHK(vkEndCommandBuffer(s->main));
        }
    }
    else vk_bisect_result(1);
    { extern uint32_t g_sub_ops[64]; memset(g_sub_ops, 0, sizeof g_sub_ops); }
    if (s->up_used) { vk_img_barrier_all(s->up); VKCHK(vkEndCommandBuffer(s->up)); }
    uint64_t f = ++g_fence;
    VkCommandBuffer cbs[1 + MAIN_CBS]; uint32_t ncb = 0; if (s->up_used) cbs[ncb++] = s->up; for (int i = s->nmain_sent; i < s->nmain_used; i++) cbs[ncb++] = s->mains[i];
    VkTimelineSemaphoreSubmitInfo ts = {VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO, NULL, 0, NULL, 1, &f};
    VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO, &ts, 0, NULL, NULL, ncb, cbs, 1, &g_timeline};
    VkFence fe = VK_NULL_HANDLE;
    if (!V.has_timeline) {   // the ring's fence for f: free once the completion thread has passed f - NFRING (already so: slot_recycle waited for f - NSLOT)
        if (f > NFRING) mtl_wait(f - NFRING, ~0ull);
        fe = g_fring[f % NFRING]; VKCHK(vkResetFences(V.dev, 1, &fe)); si.pNext = NULL; si.signalSemaphoreCount = 0;
    }
    struct timespec t0, t1; clock_gettime(CLOCK_MONOTONIC, &t0); pthread_mutex_lock(&g_vk_queue_mu); VkResult r = vkQueueSubmit(V.q, 1, &si, fe); pthread_mutex_unlock(&g_vk_queue_mu); clock_gettime(CLOCK_MONOTONIC, &t1); g_ns_submit += (uint64_t)((t1.tv_sec - t0.tv_sec) * 1000000000ll + (t1.tv_nsec - t0.tv_nsec));
    if (r) vk_device_lost("vkQueueSubmit", r);
    s->fence = f;
    { int nvn_seq_active(void); uint64_t now_ns(void); if (nvn_seq_active()) VKLOG("[seq] %.3f commit host fence %llu (%u draws)", now_ns() / 1e6, (unsigned long long)f, g_sub_draws); }   // (this fork's: DM_NVN_SEQ)
    sub_note(f, (uint32_t)ncb);
    cpend *c = calloc(1, sizeof *c); c->fence = f; c->frame = __atomic_load_n(&g_cur_frame, __ATOMIC_RELAXED); c->n = s->npost; c->rslot = g_cur; c->slot = s->no_ts ? -1 : g_cur; s->no_ts = 0;
    c->npass = g_npass[g_cur]; memcpy(c->pmeta, g_pmeta[g_cur], sizeof(pass_meta) * (size_t)c->npass); c->noq = s->noq;
    if (s->npost) { c->ops = malloc(s->npost * sizeof *c->ops); memcpy(c->ops, s->post, s->npost * sizeof *c->ops); }
    pthread_mutex_lock(&g_cmu); if (g_ct) g_ct->next = c; else g_ch = c; g_ct = c; pthread_cond_signal(&g_ccv); pthread_mutex_unlock(&g_cmu);
    s->npost = 0;
    pthread_mutex_lock(&g_df_mu); g_cur = -1; pthread_mutex_unlock(&g_df_mu);   // (after the submission: a free from here on waits for it, df_add)
    pthread_mutex_unlock(&g_sub_lock);
    return f;
}
uint64_t mtl_last_fence(void) { return g_fence; }
int mtl_wait(uint64_t fence, uint64_t timeout_ns) {
    struct timespec dl; clock_gettime(CLOCK_REALTIME, &dl);
    uint64_t ns = (uint64_t)dl.tv_nsec + (timeout_ns > 3600ull * 1000000000ull ? 3600ull * 1000000000ull : timeout_ns);
    dl.tv_sec += (time_t)(ns / 1000000000ull); dl.tv_nsec = (long)(ns % 1000000000ull);
    pthread_mutex_lock(&g_done_mu);
    while (g_done < fence) if (pthread_cond_timedwait(&g_done_cv, &g_done_mu, &dl)) break;
    int ok = g_done >= fence; pthread_mutex_unlock(&g_done_mu);
    return ok;
}
void mtl_finish(void) { mtl_wait(g_fence, ~0ull); }
void mtl_drain(void) { mtl_finish(); vk_pipeline_cache_save(); }

// A device lost, reported once: which submissions the GPU had not finished and what they held, what happened since a little before the oldest of them (vk_ev), the
// driver's fault report (VK_EXT_device_fault: a page fault's address and kind, or a hang), and the crumbs (DM_VK_CRUMBS=1: the last pass the GPU finished). The first
// thread to meet it reports; another one that meets it meanwhile (the completion thread's wait and the replay's submit both fail) waits for the process to end
void vk_device_lost(const char *where, int result) {
    static _Atomic int once;
    if (atomic_exchange(&once, 1)) for (;;) pause();
    uint64_t now = pool_ns(), done = vk_fence_done(), dns = __atomic_load_n(&g_done_ns, __ATOMIC_RELAXED), tl = 0; int tlr = -1;
    if (V.has_timeline && vkGetSemaphoreCounterValue) tlr = vkGetSemaphoreCounterValue(V.dev, g_timeline, &tl);
    VKLOG("[RED] [lost] device lost at %s (%d) on thread %d: submissions committed up to %llu; the completion thread passed %llu, %.0f ms ago; the timeline semaphore reads %llu (%d)",
          where, result, (int)gettid(), (unsigned long long)g_fence, (unsigned long long)done, dns ? (now - dns) / 1e6 : -1.0, (unsigned long long)tl, tlr);
    uint64_t ns_sub = __atomic_load_n(&g_nsubr, __ATOMIC_ACQUIRE), oldest = now; int shown = 0;
    for (uint64_t i = ns_sub > SUBR_N ? ns_sub - SUBR_N : 0; i < ns_sub; i++) { const subrec_t *r = &g_subr[i % SUBR_N];
        if (r->fence + 3 <= done) continue;   // the last three the GPU finished, for contrast, and every one after them
        if (r->fence > done && r->ns < oldest) oldest = r->ns;
        VKLOG("[lost] submission %llu (%s): committed %.0f ms ago on thread %u, frame %llu, %u command buffers: %u draws, %u of them with linked pipelines; %u pipelines linked, %u whole ones took over",
              (unsigned long long)r->fence, r->fence <= done ? "finished" : "NOT finished", (now - r->ns) / 1e6, r->tid, (unsigned long long)r->frame, r->ncb, r->draws, r->fast, r->links, r->takeovers); shown++; }
    if (!shown) VKLOG("[lost] no submission recorded after the last finished one");
    uint64_t ne = atomic_load(&g_nev), from = oldest > 3000000000ull ? oldest - 3000000000ull : 0; int nl = 0, skipped = 0; uint64_t kinds[8] = {0};
    for (uint64_t i = ne > EV_N ? ne - EV_N : 0; i < ne; i++) { const vkev_t *e = &g_ev[i % EV_N]; int k = __atomic_load_n(&e->kind, __ATOMIC_ACQUIRE); if (k >= 0 && k < 8) kinds[k]++; }
    VKLOG("[lost] the last %llu events: %llu pipelines linked, %llu whole ones took over, %llu pools made, %llu dropped, %llu objects freed from another thread while the replay recorded, %llu pools' images dropped, %llu frees while a slot was recycled, %llu images evicted",
          (unsigned long long)(ne < EV_N ? ne : EV_N), (unsigned long long)kinds[VKEV_LINK], (unsigned long long)kinds[VKEV_TAKEOVER], (unsigned long long)kinds[VKEV_POOL_ADD], (unsigned long long)kinds[VKEV_POOL_DEL],
          (unsigned long long)kinds[VKEV_XFREE], (unsigned long long)kinds[VKEV_IMG_DROP], (unsigned long long)kinds[VKEV_RECYCLE_FREE], (unsigned long long)kinds[VKEV_EVICT]);
    uint64_t first = ne > EV_N ? ne - EV_N : 0, inwin = 0;   // the newest 160 of the window are shown: those nearest the device lost
    for (uint64_t i = first; i < ne; i++) { const vkev_t *e = &g_ev[i % EV_N]; if (__atomic_load_n(&e->kind, __ATOMIC_ACQUIRE) >= 0 && e->ns >= from) inwin++; }
    if (inwin > 160) VKLOG("[lost]   (%llu older events in that time not shown)", (unsigned long long)(inwin - 160));
    for (uint64_t i = first; i < ne; i++) {
        const vkev_t *e = &g_ev[i % EV_N]; int k = __atomic_load_n(&e->kind, __ATOMIC_ACQUIRE);
        if (k < 0 || e->ns < from) continue;
        if (inwin-- > 160) { skipped++; continue; }
        char b[300]; double ago = e->ns <= now ? (now - e->ns) / 1e6 : 0; unsigned long long a = e->a, bb = e->b, c = e->c, sz = bb & ((1ull << 56) - 1); int how = (int)(bb >> 56);
        if (k == VKEV_LINK) snprintf(b, sizeof b, "pipeline linked at a draw: shaders %016llx %016llx, pipeline %#llx", a, bb, c);
        else if (k == VKEV_TAKEOVER) snprintf(b, sizeof b, "whole pipeline took over from the linked one: shaders %016llx %016llx, pipeline %#llx", a, bb, c);
        else if (k == VKEV_POOL_ADD) snprintf(b, sizeof b, "memory pool made: %#llx +%#llx, %s, buffer %#llx", a, sz, how == 0 ? "copied" : how == 2 ? "a slab's slot" : "zero-copy", c);
        else if (k == VKEV_POOL_DEL) snprintf(b, sizeof b, "memory pool dropped: %#llx +%#llx, buffer %#llx %s", a, sz, c, how == 1 ? "kept for reuse" : how == 2 ? "(its slab slot given back)" : "freed after the open submission");
        else if (k == VKEV_XFREE) snprintf(b, sizeof b, "%s %#llx freed from another thread while the replay records (into the open submission's list; %llu such frees so far)", ev_free_kind(a), bb, c);
        else if (k == VKEV_IMG_DROP) snprintf(b, sizeof b, "images of a dropped pool: pool %#llx, %llu images", a, bb);
        else if (k == VKEV_RECYCLE_FREE) snprintf(b, sizeof b, "%s %#llx freed while a slot was recycled (waited for every submission first)", ev_free_kind(a), bb);
        else if (k == VKEV_EVICT) snprintf(b, sizeof b, "image evicted (a newer texture over its memory): pool %#llx +%#llx, %llux%llu nvn format %#llx, %llu samples", a, bb, c & 0xffff, c >> 16 & 0xffff, c >> 32 & 0xffff, c >> 48 & 0xff);
        else snprintf(b, sizeof b, "event %d %#llx %#llx %#llx", k, a, bb, c);
        VKLOG("[lost]   %.1f ms ago, thread %u, submission %llu open: %s", ago, e->tid, (unsigned long long)e->open, b); nl++;
    }
    (void)skipped;
    if (V.has_fault && g_fault_info) {
        VkDeviceFaultCountsEXT n = {.sType = VK_STRUCTURE_TYPE_DEVICE_FAULT_COUNTS_EXT};
        VkResult fr = g_fault_info(V.dev, &n, NULL);
        VKLOG("[lost] the driver's fault report: %d, %u addresses, %u vendor records", fr, n.addressInfoCount, n.vendorInfoCount);
        if (fr >= 0) {
            VkDeviceFaultAddressInfoEXT ad[16]; VkDeviceFaultVendorInfoEXT vd[16]; memset(ad, 0, sizeof ad); memset(vd, 0, sizeof vd);
            if (n.addressInfoCount > 16) n.addressInfoCount = 16; if (n.vendorInfoCount > 16) n.vendorInfoCount = 16; n.vendorBinarySize = 0;
            VkDeviceFaultInfoEXT fi; memset(&fi, 0, sizeof fi); fi.sType = VK_STRUCTURE_TYPE_DEVICE_FAULT_INFO_EXT; fi.pAddressInfos = n.addressInfoCount ? ad : NULL; fi.pVendorInfos = n.vendorInfoCount ? vd : NULL;
            fr = g_fault_info(V.dev, &n, &fi);
            static const char *const at[] = {"none", "a read of an invalid address", "a write to an invalid address", "execution at an invalid address", "instruction pointer unknown", "instruction pointer invalid", "instruction pointer at the fault"};
            VKLOG("[lost] fault (%d): %s", fr, fi.description);
            for (uint32_t i = 0; i < n.addressInfoCount; i++) VKLOG("[lost]   address %#llx (precision %#llx): %s", (unsigned long long)ad[i].reportedAddress, (unsigned long long)ad[i].addressPrecision,
                                                                     (unsigned)ad[i].addressType < 7 ? at[ad[i].addressType] : "?");
            for (uint32_t i = 0; i < n.vendorInfoCount; i++) VKLOG("[lost]   vendor: %s (code %#llx, data %#llx)", vd[i].description, (unsigned long long)vd[i].vendorFaultCode, (unsigned long long)vd[i].vendorFaultData);
        }
    } else VKLOG("[lost] no fault report from the driver (VK_EXT_device_fault %s)", V.has_fault ? "did not load" : "not enabled");
    { void vk_crumbs_report(void); vk_crumbs_report(); }
    die("[vk] %s failed: %d (device lost)", where, result);
}

// ---------------- memory: what the backend holds, and giving it back under memory pressure ----------------
// Super Mario Odyssey on an 8 GB AYN Thor (7.3 GB, about 4.7 GB free with the launcher, Google's services and the keyboard running; PurpleVK T30) was ended by Android's
// low-memory killer within one to two minutes of play, and the launchers it killed on the way (Cocoon, iiSU) restarted into their safe mode: the game's process held about
// 3.0 GB (1.55 GB of it GPU memory: the zero-copy pools, which no swap can take, and the images) with 1.1 GB more swapped out. The game's own memory is what the Switch gives
// it; what the backend adds on top is what it can give back. Only under memory pressure: a device with memory to spare keeps every image, pipeline and scratch block as
// before (re-uploads and vkAllocateMemory calls on the replay thread would cost it time and give it nothing); Breath of the Wild plays on that Thor at about 1.7 GB of
// MemAvailable, so the floor is below that. vk_mem_tick, on the replay thread at each submission
// (vk_exec_reset, where an image can go as evict_overlaps drops them), reads MemAvailable every TICK_AVAIL presents and sets g_mem_pressure:
// - 1, MemAvailable under DM_MEM_FLOOR_MB (default 1536): the pipeline prewarm and the compute warm-up stop (gfx_vk_exec.c prewarm_room); every TICK_IDLE presents the
//   uploaded images not drawn for DM_VK_TEX_IDLE presents go (made and uploaded again when drawn: vk_tex), with the image blocks left empty beyond one a class; slot_recycle
//   frees the scratch blocks its slot's last 4 submissions did not use; the graphics pipelines drawn with are noted (gfx_vk_exec.c pipe_seen)
// - 2, MemAvailable under DM_MEM_TRIM_MB (default 800), or Android said it is low on memory (onLowMemory: vk_mem_low), at most once every TICK_IDLE presents, a trim: also
//   the uploaded images not drawn for TICK_IDLE presents, every empty image block, the freed pools' hardware buffers kept for reuse, the allocator's free pages, and the
//   graphics pipelines not drawn with for DM_VK_PIPE_IDLE presents while under pressure (gfx_vk_exec.c vk_pipes_drop_idle: each holds memory of the driver's own)
// DM_MEM_FLOOR_MB=0: never under pressure (everything kept, the prewarm makes every recorded pipeline); DM_MEM_TRIM_MB=0: no trim from MemAvailable (onLowMemory still trims).
// - the same levels from a memory stall (PSI, /proc/pressure/memory): the `some` avg10 at or over DM_MEM_PSI_SOME percent (default 1.0) is level 1, the `full` avg10 at or over
//   DM_MEM_PSI_FULL (default 2.0) level 2; 0 turns one off. MemAvailable counts the file cache, and the game's data on a slow SD card is read through it: The Legend of Zelda:
//   Echoes of Wisdom on a Retroid Pocket 6 (7.3 GB) was ended by lmkd ("device is not responding", a PSI kill: memory some avg10 16%, full avg10 13% at the kill, 138 MB free but
//   1.66 GB of file cache) while MemAvailable stayed over DM_MEM_FLOOR_MB at every read and this governor never left level 0. The stall is what lmkd looks at, so it is read too
// A level is left only 256 MB above its threshold (a PSI level: while the value is still at half its threshold). A change of level and each trim write a line, and the [mem] line after them (memlog_main's, which DM_VK_MEMLOG=<s> writes every s seconds)
enum { TICK_AVAIL = 60, TICK_IDLE = 300 };   // presents: ~1-2 s and ~5-10 s at 60 and 30 fps
static _Atomic int g_mem_low_req;
void vk_mem_low(void) { atomic_store(&g_mem_low_req, 1); }
static uint64_t env_u64(const char *k, uint64_t dflt) { const char *e = getenv(k); return e && *e ? strtoull(e, NULL, 10) : dflt; }
long long vk_mem_floor_mb(void) { static long long v = -1; if (v < 0) v = (long long)env_u64("DM_MEM_FLOOR_MB", 1536); return v; }   // MB of MemAvailable; 0: never under pressure
static uint64_t trim_mb(void) { static uint64_t v = ~0ull; if (v == ~0ull) v = env_u64("DM_MEM_TRIM_MB", 800); return v; }      // MB of MemAvailable; 0: no trim from it
static int psi_mem(double *some10, double *full10) {   // /proc/pressure/memory's some and full avg10 (percent); 0 where the file cannot be read or parsed (the PSI trigger is then off)
    char ps[256]; if (!slurp_small("/proc/pressure/memory", ps, sizeof ps)) return 0;
    const char *s = strstr(ps, "some avg10="), *f = strstr(ps, "full avg10="); if (!s || !f) return 0;
    *some10 = strtod(s + 11, NULL); *full10 = strtod(f + 11, NULL); return 1;
}
static double env_pct(const char *k, double dflt) { const char *e = getenv(k); return e && *e ? strtod(e, NULL) : dflt; }
static double psi_some_thr(void) { static double v = -1; if (v < 0) { v = env_pct("DM_MEM_PSI_SOME", 1.0); if (v < 0) v = 0; } return v; }   // percent; 0: no level 1 from PSI
static double psi_full_thr(void) { static double v = -1; if (v < 0) { v = env_pct("DM_MEM_PSI_FULL", 2.0); if (v < 0) v = 0; } return v; }   // percent; 0: no level 2 from PSI
static uint64_t tex_idle(void) { static uint64_t v = ~0ull; if (v == ~0ull) v = env_u64("DM_VK_TEX_IDLE", 1800); return v; }   // presents; 0: images are kept, also under pressure
static uint64_t pipe_idle(void) { static uint64_t v = ~0ull; if (v == ~0ull) v = env_u64("DM_VK_PIPE_IDLE", 1800); return v; }  // presents; 0: pipelines are kept
long long vk_mem_avail_mb(void) { char mi[4096]; long kb = slurp_small("/proc/meminfo", mi, sizeof mi) ? kb_of(mi, "MemAvailable:") : -1; return kb < 0 ? -1 : kb >> 10; }
static long long gpu_mb(void) {   // the process's GPU memory as the Adreno kernel driver counts it (mapped and unmapped allocations), -1 elsewhere
    long long t = 0; char p[96];
    for (int i = 0; i < 2; i++) { snprintf(p, sizeof p, "/sys/class/kgsl/kgsl/proc/%d/gpumem_%smapped", (int)getpid(), i ? "un" : ""); FILE *f = fopen(p, "r"); unsigned long long v = 0;
        if (!f) return -1; if (fscanf(f, "%llu", &v) != 1) v = 0; fclose(f); t += (long long)v; }
    return t >> 20;
}
static uint64_t imgblk_trim(int keep) {   // empty image blocks beyond keep a class go (an empty block holds no image, and its slots' images were freed after the GPU was done)
    uint64_t freed = 0;
    pthread_mutex_lock(&g_imgblk_mu);
    for (int c = 0; c < IMG_CLASSES; c++) { int kept = 0;
        for (imgblk **pb = &g_imgblk[c]; *pb;) { imgblk *b = *pb;
            if (b->nfree != b->nslot || kept++ < keep) { pb = &b->next; continue; }
            *pb = b->next; vkFreeMemory(V.dev, b->m, NULL); freed += (uint64_t)b->nslot * img_class_size(c); free(b); } }
    pthread_mutex_unlock(&g_imgblk_mu);
    return freed;
}
static uint64_t zcf_trim(void) {   // the kept hardware buffers of freed pools the GPU is done with
    uint64_t done = vk_fence_done(), freed = 0; zcfree_t old[ZCF_N]; int nold = 0;
    pthread_mutex_lock(&g_zcf_mu);
    for (int i = 0; i < g_nzcf;) { if (g_zcf[i].fence > done) { i++; continue; }
        old[nold++] = g_zcf[i]; g_zcf_bytes -= g_zcf[i].size; memmove(g_zcf + i, g_zcf + i + 1, (size_t)(g_nzcf - i - 1) * sizeof *g_zcf); g_nzcf--; }
    pthread_mutex_unlock(&g_zcf_mu);
    for (int i = 0; i < nold; i++) { freed += old[i].size; zcf_free_now(&old[i]); }
    return freed;
}
// The [mem] line (memlog_main's, and after a level change or a trim): why, when not NULL, names the moment. Main's fields first (the process, the system, the pools made so far),
// then the pools live by what holds them, the GPU memory as the kernel driver counts it, and what the backend holds of its own
static void mem_line(const char *why) {
    char st[4096], mi[4096], ps[256];
    if (!slurp_small("/proc/self/status", st, sizeof st) || !slurp_small("/proc/meminfo", mi, sizeof mi)) return;
    const char *some = slurp_small("/proc/pressure/memory", ps, sizeof ps) ? strstr(ps, "avg10=") : NULL;
    uint64_t n = 0, b = 0, ni = 0, bi = 0, blk = 0, blk_free = 0, slab_free = 0, slabs, kept, idle = tex_idle() ? tex_idle() : 1800;
    vk_tex_mem(idle, &n, &b, &ni, &bi);
    pthread_mutex_lock(&g_imgblk_mu);
    for (int c = 0; c < IMG_CLASSES; c++) for (imgblk *k = g_imgblk[c]; k; k = k->next) { blk += (uint64_t)k->nslot * img_class_size(c); blk_free += (uint64_t)k->nfree * img_class_size(c); }
    pthread_mutex_unlock(&g_imgblk_mu);
    pthread_mutex_lock(&g_slab_mu); slabs = g_slab_bytes;
    for (int c = 0; c < SLAB_NCLS; c++) for (slab_t *s = g_slab[c]; s; s = s->next) slab_free += (uint64_t)s->nfree * s->slot_bytes;
    pthread_mutex_unlock(&g_slab_mu);
    pthread_mutex_lock(&g_zcf_mu); kept = g_zcf_bytes; pthread_mutex_unlock(&g_zcf_mu);
    extern uint64_t g_spv_bytes, g_spv_n;   // gfx_vk_shader.c
#define LIVE(i) (__atomic_load_n(&g_pool_live[i], __ATOMIC_RELAXED) / 1048576.0)
    char gpu[24]; long long gm = gpu_mb(); if (gm < 0) snprintf(gpu, sizeof gpu, "?"); else snprintf(gpu, sizeof gpu, "%lld", gm);   // (? where the kernel does not let the app read it: the AYN Thor on Android 17)
    VKLOG("[mem] %s%sprocess: anon %ld MB, file %ld MB, shared %ld MB, swapped %ld MB | system: available %ld MB, free %ld MB, swap free %ld MB, pressure %.*s | pools: zero-copy %.0f MB (%.0f MB of it backed when first used, %.0f MB not used yet), copied %.0f MB, used %.0f MB"
          " | live pools: own buffers %.0f MB, slab slots %.0f MB (slabs %.0f MB, %.0f MB free), copied %.0f MB, lazy without a buffer %.0f MB, kept for reuse %.0f MB"
          " | GPU %s MB | backend: images %llu (%.0f MB; %llu uploaded ones not drawn for %llu presents, %.0f MB), image blocks %.0f MB (%.0f MB free), pipelines %llu, scratch %.0f MB, shaders %llu (%.1f MB of SPIR-V), native heap %.0f MB | memory pressure %d",
          why ? why : "", why ? ": " : "", kb_of(st, "RssAnon:") >> 10, kb_of(st, "RssFile:") >> 10, kb_of(st, "RssShmem:") >> 10, kb_of(st, "VmSwap:") >> 10,
          kb_of(mi, "MemAvailable:") >> 10, kb_of(mi, "MemFree:") >> 10, kb_of(mi, "SwapFree:") >> 10, some ? 11 : 1, some ? some : "?", (g_zc_bytes + g_lazy_bytes) / 1048576.0, g_lazy_bytes / 1048576.0, (g_lazy_total - g_lazy_bytes) / 1048576.0, g_cp_bytes / 1048576.0, g_used_bytes / 1048576.0,
          LIVE(PL_OWN), LIVE(PL_SLAB), slabs / 1048576.0, slab_free / 1048576.0, LIVE(PL_COPIED), LIVE(PL_LAZY), kept / 1048576.0,
          gpu, (unsigned long long)n, b / 1048576.0, (unsigned long long)ni, (unsigned long long)idle, bi / 1048576.0, blk / 1048576.0, blk_free / 1048576.0,
          (unsigned long long)vk_pipes_live(), __atomic_load_n(&g_scratch_bytes, __ATOMIC_RELAXED) / 1048576.0, (unsigned long long)__atomic_load_n(&g_spv_n, __ATOMIC_RELAXED),
          __atomic_load_n(&g_spv_bytes, __ATOMIC_RELAXED) / 1048576.0, (double)mallinfo().uordblks / 1048576.0, atomic_load(&g_mem_pressure));
#undef LIVE
    { static int hist = -1; if (hist < 0) { const char *e = getenv("DM_VK_IMG_HIST"); hist = e && *e && strcmp(e, "0"); } if (hist) vk_tex_hist_log(); }   // DM_VK_IMG_HIST (start-up, debugging)
}
void vk_mem_tick(void) {
    extern uint64_t g_tex_frame; static uint64_t t_avail, t_idle, t_trim; static int read;
    uint64_t now = __atomic_load_n(&g_tex_frame, __ATOMIC_RELAXED); int asked = atomic_exchange(&g_mem_low_req, 0);
    long long floor_mb = vk_mem_floor_mb(); if (!floor_mb) return;   // DM_MEM_FLOOR_MB=0: everything kept, as before
    int prev = atomic_load(&g_mem_pressure), lvl = prev;
    if (asked || !read || now - t_avail >= TICK_AVAIL) {
        read = 1; t_avail = now; long long avail = vk_mem_avail_mb();
        lvl = asked ? 2 : avail < 0 ? 0 : trim_mb() && (uint64_t)avail < trim_mb() ? 2 : avail < floor_mb ? 1 : 0;   // (onLowMemory: until the next read)
        // a level is left only 256 MB above its threshold: Breath of the Wild plays at about the floor on the Thor, and went in and out of level 1 every few seconds
        if (lvl < prev && !asked && avail >= 0 && avail < (prev == 2 ? (long long)trim_mb() : floor_mb) + 256) lvl = prev;
        int lp = 0; double some = 0, full = 0, st = psi_some_thr(), ft = psi_full_thr();
        if (!asked && (st > 0 || ft > 0) && psi_mem(&some, &full)) {
            lp = ft > 0 && full >= ft ? 2 : st > 0 && some >= st ? 1 : 0;
            if (lp < prev) { if (prev == 2 && ft > 0 && full >= ft / 2) lp = 2; else if (prev >= 1 && st > 0 && some >= st / 2 && lp < 1) lp = 1; }
        }
        int by_psi = lp > lvl; if (lp > lvl) lvl = lp;
        atomic_store(&g_mem_pressure, lvl);
        if (lvl != prev) { static int n; if (n++ < 32) {
            if (by_psi) VKLOG("memory: a memory stall (PSI some avg10 %.2f%%, full avg10 %.2f%%, DM_MEM_PSI_SOME %.2f, DM_MEM_PSI_FULL %.2f; MemAvailable %lld MB): %s", some, full, st, ft, avail,
                              lvl == 2 ? "a trim" : "idle images and scratch blocks go, the prewarm stops");
            else
            VKLOG("memory: %s (MemAvailable %lld MB, DM_MEM_FLOOR_MB %lld, DM_MEM_TRIM_MB %llu)", asked ? "Android says it is low on memory (onLowMemory): a trim" :
                  lvl == 2 ? "MemAvailable is under the trim level: a trim" : lvl == 1 ? "MemAvailable is under the floor: idle images and scratch blocks go, the prewarm stops" :
                  "memory to spare again: images, scratch blocks and pipelines are kept", avail, floor_mb, (unsigned long long)trim_mb());
            if (lvl < 2) mem_line(lvl ? "under the floor" : "memory to spare again"); } }
    }
    if (lvl == 2 && (!t_trim || now - t_trim >= TICK_IDLE)) {   // a trim at most every TICK_IDLE presents: the images it takes are not drawn again at once
        t_trim = now ? now : 1; t_idle = now;
        uint64_t ni = 0, bi = vk_tex_drop_idle(TICK_IDLE, &ni), np = pipe_idle() ? vk_pipes_drop_idle(pipe_idle()) : 0, bk = imgblk_trim(0), bz = zcf_trim();
        size_t before = mallinfo().uordblks;
#ifdef M_PURGE
        mallopt(M_PURGE, 0);
#endif
        static int n; if (n++ < 64) {
            VKLOG("memory trim: %llu uploaded images not drawn for %d presents went (%.0f MB), %llu pipelines not drawn with for %llu presents, empty image blocks %.0f MB, kept pool buffers "
                  "%.0f MB; native heap %.0f MB before the purge", (unsigned long long)ni, TICK_IDLE, bi / 1048576.0, (unsigned long long)np, (unsigned long long)pipe_idle(), bk / 1048576.0, bz / 1048576.0, (double)before / 1048576.0);
            mem_line("after the trim"); }
        return;
    }
    if (lvl >= 1 && tex_idle() && now - t_idle >= TICK_IDLE) { t_idle = now;
        uint64_t ni = 0, bi = vk_tex_drop_idle(tex_idle(), &ni), bk = imgblk_trim(1);
        static int nl; if ((ni || bk) && nl++ < 40) VKLOG("memory: %llu uploaded images not drawn for %llu presents went (%.0f MB), empty image blocks %.0f MB (MemAvailable under the floor)", (unsigned long long)ni, (unsigned long long)tex_idle(), bi / 1048576.0, bk / 1048576.0); }
}
