// The shader bundle's content hash (included by gfx_vk_shader.c; tests/test_vk_bundle_hash.py runs it on the computer): gpl_hash64 of the whole file, the main part of
// the shader preparation's reuse mark (gfx_vk_shader.c bundle_hash_once, vk_gpl.h gpl_id.bundle), kept from one start to the next in DM_ROOT/vk_bundle_hash.bin beside
// the pipeline cache, vk_gpl.id and vk_gpl_seen.bin (the record: bundle_rec.h, which the downloader writes too, as a downloaded bundle comes in). Hashed whole at every
// start, Romance of the Three Kingdoms XIV's 2.3 GB bundle on a Retroid Pocket 6's SD card took 18 s (the launcher's "nothing to prepare" line), with 975 MB of its pages
// resident midway and PSI io full avg10 at 11 %, and lmkd killed background apps in that window (kill reason 1: a PSI critical memory stall); in another run its pages
// filled the page cache (MemFree 157 MB, Cached 3.3 GB) and lmkd killed a VPN app as the game started.
// A start takes the kept hash when the record is of this bundle: its SHA-256 in the data pack (DM_ROOT/files.json's entry for it, at the file's size), its size and the
// gpl_hash64 of its index (the first 12 + 32 n bytes, which vk_shaders_open has read already) the record's; nothing past the index is read. The mtime is not compared
// then: exFAT keeps it to the nanosecond in memory but stores 10 ms units, and after an APK update the bundle's mtime no longer matched and 2.2 GB were hashed again (a
// Retroid Pocket 6, 2026-11-28: lmkd killed 108 processes within a second). A bundle the pack does not list (no files.json, another path, another size) is taken by its
// size, its mtime's seconds within 2 s (what FAT's 2 s and exFAT's 10 ms units keep through a reload) and its index. Not compared: the inode, which FAT and exFAT give a file
// anew each time it is loaded (iunique), logged when it changed; so a payload byte changed in place (the same size and index) is not seen. A stale hash costs a
// preparation skipped (vk_gpl.id): the parts are made at draws instead.
// A whole hash (no record yet: a bundle pushed by hand, the first start after this record's layout) reads at the idle I/O priority and at most BUNDLE_HASH_RATE: read at
// ~300 MB/s, even in 64 MB pieces each dropped from the page cache, it stalled the Retroid Pocket 6 into lmkd's kill storm above.
// DM_VK_BUNDLE_HASH_REUSE=0 (start-up): hashed whole at every start, and a kept hash that disagrees is logged (a check of that trade-off).
#include "bundle_rec.h"
#include <errno.h>
#include <fcntl.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#ifdef __linux__
#include <sys/syscall.h>
#endif

#ifndef BUNDLE_HASH_CHUNK
#define BUNDLE_HASH_CHUNK (64u << 20)   // a whole hash's piece, dropped from the page cache once hashed (the test sets a small one)
#endif
#ifndef BUNDLE_HASH_STEP
#define BUNDLE_HASH_STEP (1u << 20)     // the rate's step: hashed at the device's speed, then a pause until the step is due
#endif
#ifndef BUNDLE_HASH_RATE
#define BUNDLE_HASH_RATE (48u << 20)    // bytes a second at most: a 2.2 GB bundle in about 47 s, a sixth of the ~300 MB/s that set off the kill storm (the test sets its own)
#endif
_Static_assert(BUNDLE_HASH_CHUNK % 65536 == 0, "a piece ends on a page (4, 16 or 64 KB) and on a hash word");
_Static_assert(BUNDLE_HASH_STEP % 8 == 0 && BUNDLE_HASH_STEP > 0, "a step ends on a hash word");
_Static_assert(BUNDLE_HASH_RATE > 0, "a rate");
#ifdef __APPLE__
#define BUNDLE_MTIM(st) ((st)->st_mtimespec)   // (the computer's test)
#else
#define BUNDLE_MTIM(st) ((st)->st_mtim)
#endif
// The data pack's entry for the bundle at path: files.json under root (porter/publish.py writes it: an object per file with "path", "size", "sha256"; indented, or
// one line each) read and searched for the object whose "path" is the bundle's path under root. 1 with its SHA-256 and size; 0: none (no files.json, a path outside
// root or one JSON would escape, no such entry)
static int bundle_pack_entry(const char *root, const char *path, uint8_t sha[32], uint64_t *size) {
    size_t rl = strlen(root);
    if (strncmp(path, root, rl) || path[rl] != '/') return 0;
    const char *rel = path + rl + 1; size_t nl = strlen(rel);
    if (!nl || nl > 900) return 0;
    for (const char *s = rel; *s; s++) if (*s == '"' || *s == '\\' || (unsigned char)*s < 0x20) return 0;
    char p[1100]; if ((size_t)snprintf(p, sizeof p, "%s/files.json", root) >= sizeof p) return 0;
    FILE *f = fopen(p, "rb"); if (!f) return 0;
    char *t = NULL; size_t n = 0, cap = 0, k; int found = 0; char rd[65536];
    while ((k = fread(rd, 1, sizeof rd, f)) > 0) {   // (the downloader reads the same list at every start: mostly in the page cache)
        if (n + k + 1 > cap) { if (n + k > (256u << 20)) { n = 0; break; } cap = (n + k + 1) * 2; char *nt = realloc(t, cap); if (!nt) { n = 0; break; } t = nt; }
        memcpy(t + n, rd, k); n += k;
    }
    fclose(f);
    if (!n) { free(t); return 0; }
    t[n] = 0;
    char needle[910]; snprintf(needle, sizeof needle, "\"%s\"", rel);
    for (char *q = strstr(t, needle); q && !found; q = strstr(q + 1, needle)) {
        char *a = q; while (a > t && (a[-1] == ' ' || a[-1] == '\n' || a[-1] == '\r' || a[-1] == '\t')) a--;   // `"path": ` before the value
        if (a == t || a[-1] != ':') continue;
        a--; while (a > t && (a[-1] == ' ' || a[-1] == '\n' || a[-1] == '\r' || a[-1] == '\t')) a--;
        if (a - t < 6 || memcmp(a - 6, "\"path\"", 6)) continue;
        char *o = a - 6; while (o > t && *o != '{') o--;   // the entry's object: its members are numbers and hex strings, and its path is this one (no braces)
        char *e = strchr(q + strlen(needle), '}'); if (*o != '{' || !e) continue;
        char *hs = NULL, *sz = NULL;
        for (char *m = o; m < e; m++) {
            if (!hs && !strncmp(m, "\"sha256\"", 8)) hs = m + 8;
            if (!sz && !strncmp(m, "\"size\"", 6)) sz = m + 6;
        }
        if (!hs || !sz) continue;
        while (*hs == ' ' || *hs == ':') hs++;
        while (*sz == ' ' || *sz == ':') sz++;
        char hex[65]; if (*hs != '"' || hs + 66 > e) continue;
        memcpy(hex, hs + 1, 64); hex[64] = 0;
        if (hs[65] != '"' || bundle_sha_raw(hex, sha) || *sz < '0' || *sz > '9') continue;
        uint64_t v = 0; while (*sz >= '0' && *sz <= '9') v = v * 10 + (uint64_t)(*sz++ - '0');
        *size = v; found = 1;
    }
    free(t);
    return found;
}
// The thread's I/O priority while it hashes: the idle class (the I/O scheduler serves it when nothing else waits; BFQ, and mq-deadline since Linux 5.14, have the class),
// given back after (the first caller is the preparation's thread, which goes on to make the parts). *old: the priority to give back, -1 for none; the errno, 0 when set
static int bundle_io_idle(long *old) {
    *old = -1;
#if defined(__linux__) && defined(SYS_ioprio_set) && defined(SYS_ioprio_get) && (!defined(__ANDROID__) || defined(__LP64__))   // (bionic's seccomp lets apps' 64-bit code call it)
    long tid = syscall(SYS_gettid), cur = syscall(SYS_ioprio_get, 1L /* IOPRIO_WHO_PROCESS */, tid);
    if (cur < 0) return errno ? errno : EINVAL;
    if (syscall(SYS_ioprio_set, 1L, tid, 3L << 13 /* IOPRIO_CLASS_IDLE */)) return errno ? errno : EINVAL;
    *old = cur; return 0;
#else
    return ENOSYS;
#endif
}
static void bundle_io_back(long old) {
#if defined(__linux__) && defined(SYS_ioprio_set) && defined(SYS_ioprio_get) && (!defined(__ANDROID__) || defined(__LP64__))
    if (old < 0) return;
    long tid = syscall(SYS_gettid); if (syscall(SYS_ioprio_set, 1L, tid, old)) syscall(SYS_ioprio_set, 1L, tid, 0L);   // (a class the kernel gave back but does not take: none)
#else
    (void)old;
#endif
}
static uint64_t bundle_ns(const struct timespec *a, const struct timespec *b) { return (uint64_t)((int64_t)(b->tv_sec - a->tv_sec) * 1000000000 + (b->tv_nsec - a->tv_nsec)); }
static void bundle_pace(const struct timespec *t0, uint64_t done) {   // until done bytes are due at BUNDLE_HASH_RATE since t0
    uint64_t due = done / BUNDLE_HASH_RATE * 1000000000ull + done % BUNDLE_HASH_RATE * 1000000000ull / BUNDLE_HASH_RATE;
    struct timespec now; clock_gettime(CLOCK_MONOTONIC, &now); uint64_t el = bundle_ns(t0, &now);
    if (el < due) { struct timespec s = {(time_t)((due - el) / 1000000000ull), (long)((due - el) % 1000000000ull)}; while (nanosleep(&s, &s) && errno == EINTR) {} }
}
// gpl_hash64(b, len): the bundle mapped read-only at b (len bytes, its index the first index_len; path and st: the file vk_shaders_open mapped, and its fstat)
static uint64_t bundle_content_hash(const uint8_t *b, size_t len, size_t index_len, const char *path, const struct stat *st) {
    const char *root = getenv("DM_ROOT"), *e = getenv("DM_VK_BUNDLE_HASH_REUSE"); int reuse = !(e && *e && !atoi(e));
    char side[1100] = ""; if (root && *root && (size_t)snprintf(side, sizeof side, "%s/" BUNDLE_HASH_FILE, root) >= sizeof side) side[0] = 0;
    bundle_hash_rec want, have; memset(&want, 0, sizeof want);
    want.size = (uint64_t)len; want.mtime_s = (int64_t)BUNDLE_MTIM(st).tv_sec; want.mtime_ns = (int64_t)BUNDLE_MTIM(st).tv_nsec; want.ino = (uint64_t)st->st_ino;
    want.index_h = gpl_hash64(b, index_len);
    uint64_t psize = 0; int pack = side[0] && bundle_pack_entry(root, path, want.sha256, &psize), other = pack && psize != (uint64_t)len;
    if (other) { pack = 0; memset(want.sha256, 0, sizeof want.sha256); }   // files.json lists another file there: its SHA-256 says nothing of this one
    int had = side[0] ? bundle_rec_read(side, &have) : 0;
    int64_t dm = had > 0 ? want.mtime_s - have.mtime_s : 0;
    // what differs: the pack's SHA-256 (1), the size (2), the mtime (4: compared only without the pack's), the index (8)
    unsigned diff = had > 0 ? (unsigned)(pack && memcmp(have.sha256, want.sha256, 32)) | (unsigned)(have.size != want.size) << 1 | (unsigned)(!pack && (dm < -1 || dm > 1)) << 2
                              | (unsigned)(have.index_h != want.index_h) << 3 : 0;
    char by[96]; snprintf(by, sizeof by, pack ? "the data pack's SHA-256, the size and the index" : "the size, the mtime within 2 s and the index");
    if (had > 0 && !diff && reuse) {
        char note[200] = ""; int k = 0;
        if (pack && (have.mtime_s != want.mtime_s || have.mtime_ns != want.mtime_ns))
            k += snprintf(note + k, sizeof note - (size_t)k, "; its mtime %+.3f s from the record's (not compared)", (double)dm + (want.mtime_ns - have.mtime_ns) / 1e9);
        if (have.ino != want.ino) snprintf(note + k, sizeof note - (size_t)k, "; its inode %llu, was %llu (not compared)", (unsigned long long)want.ino, (unsigned long long)have.ino);
        VKLOG("shader bundle: content hash reused from " BUNDLE_HASH_FILE " (%s unchanged: %.1f MB not read)%s%s", by, (len - index_len) / 1048576.0,
              pack ? "" : other ? "; files.json lists the bundle at another size" : "; files.json does not list the bundle", note);
        return have.content_h;
    }
    char why[160];
    if (!side[0]) snprintf(why, sizeof why, "no DM_ROOT to keep it in");
    else if (!had) snprintf(why, sizeof why, "no " BUNDLE_HASH_FILE " yet");
    else if (had < 0) snprintf(why, sizeof why, BUNDLE_HASH_FILE " unreadable or of another layout");
    else if (diff) { static const char *const w[4] = {"SHA-256 in files.json", "size", "mtime", "index"}; int n = snprintf(why, sizeof why, "the bundle's");
        for (int i = 0, k = 0; i < 4; i++) if (diff >> i & 1) n += snprintf(why + n, sizeof why - (size_t)n, "%s %s", k++ ? "," : "", w[i]);
        snprintf(why + n, sizeof why - (size_t)n, " changed"); }
    else snprintf(why, sizeof why, "DM_VK_BUNDLE_HASH_REUSE=0");
    // In pieces (vk_gpl.h gpl_hash64_more: the same value), each given back once hashed, past the index (which every shader lookup reads): its pages in this mapping
    // (madvise; a read-only file mapping faults a page in from the file again, and only the shaders a run makes are read again: Final Fantasy Resonance's 1.2 GB
    // bundle, its pages left in the process's resident set, had a footprint of 3.1-3.4 GB at its title against 2.0-2.1 GB without the hash), then in the page cache,
    // where madvise left them (posix_fadvise DONTNEED, which skips pages still mapped: hence that order; through a descriptor of its own, since vk_shaders_open closes
    // its one after the mmap: another file at the path by now would only lose cached pages). The reads (page faults on the mapping) at the idle I/O priority, at most
    // BUNDLE_HASH_RATE: a step of BUNDLE_HASH_STEP at the device's speed, then a pause until it is due
    long io_old; int ioe = bundle_io_idle(&io_old);
    struct timespec t0, t1; clock_gettime(CLOCK_MONOTONIC, &t0);
    long pg = sysconf(_SC_PAGESIZE); size_t at = pg > 0 ? (index_len + (size_t)pg - 1) & ~((size_t)pg - 1) : len;   // the first page past the index
    int fd = open(path, O_RDONLY | O_CLOEXEC), fe = fd < 0 ? errno : 0;
    uint64_t h = gpl_hash64_begin(len);
    for (size_t off = 0, n; off < len; off += n) {
        n = len - off < BUNDLE_HASH_CHUNK ? len - off : BUNDLE_HASH_CHUNK;
        for (size_t s = 0, k; s < n; s += k) {   // (every step but the file's last a multiple of 8: the hash's words)
            k = n - s < BUNDLE_HASH_STEP ? n - s : BUNDLE_HASH_STEP;
            h = gpl_hash64_more(h, b + off + s, k);
            bundle_pace(&t0, off + s + k);
        }
        size_t from = off > at ? off : at;
        if (from >= off + n) continue;
        madvise((void *)(b + from), off + n - from, MADV_DONTNEED);
#ifdef POSIX_FADV_DONTNEED
        if (fd >= 0) { int r = posix_fadvise(fd, (off_t)from, (off_t)(off + n - from), POSIX_FADV_DONTNEED); if (r && !fe) fe = r; }
#else
        if (!fe) fe = ENOSYS;
#endif
    }
    if (fd >= 0) close(fd);
    clock_gettime(CLOCK_MONOTONIC, &t1);
    bundle_io_back(io_old);
    uint64_t ns = bundle_ns(&t0, &t1); long long ms = (long long)(ns / 1000000);
    want.content_h = h;
    if (had > 0 && !diff && have.content_h != h)
        VKLOG("[RED] shader bundle: " BUNDLE_HASH_FILE " kept content hash %016llx for this bundle (%s), the whole file hashes to %016llx: the bundle was changed in place",
              (unsigned long long)have.content_h, by, (unsigned long long)h);
    int we = side[0] ? bundle_rec_write(side, &want) : 0;
    char drop[160], keep[160], io[120];
    if (fe) snprintf(drop, sizeof drop, "given back to the file but left in the page cache (%s: %s)", fd < 0 ? "the bundle did not open again" : "posix_fadvise", strerror(fe));
    else snprintf(drop, sizeof drop, "each %g MB piece dropped from the page cache once hashed", BUNDLE_HASH_CHUNK / 1048576.0);
    if (!side[0]) snprintf(keep, sizeof keep, "not kept");
    else if (we) snprintf(keep, sizeof keep, BUNDLE_HASH_FILE " could not be written (%s): the next start hashes it whole again", strerror(we));
    else snprintf(keep, sizeof keep, "kept for the next start in " BUNDLE_HASH_FILE "%s", pack ? " with its SHA-256 in files.json" : " (files.json does not list it: by its mtime)");
    if (!ioe) snprintf(io, sizeof io, "the idle I/O priority");
    else snprintf(io, sizeof io, "the thread's own I/O priority (%s)", ioe == ENOSYS ? "no ioprio_set on this system" : strerror(ioe));
    VKLOG("%sshader bundle: content hash: %.1f MB read in %lld ms (%s): %.1f MB/s, held under %g MB/s at %s; %s; %s", we ? "[RED] " : "", len / 1048576.0, ms, why,
          ns ? len / 1048576.0 / (ns / 1e9) : 0.0, BUNDLE_HASH_RATE / 1048576.0, io, drop, keep);
    return h;
}
// The reuse mark from the content hash: the load-time clean-ups' words (xf: spv_xf's version and switches, the dynamic uniform buffers' mode) and DM_VK_FS_NOKILL's keys
// (nokill; NULL or "" when unset) folded in after it as bundle_hash_once always did, so the marks devices hold (vk_gpl.id, vk_gpl_seen.bin) stay good
static uint64_t bundle_mark(uint64_t content, const uint32_t xf[4], const char *nokill) {
    uint64_t h = content ^ gpl_hash64(xf, 4 * sizeof(uint32_t)) * 0x9E3779B97F4A7C15ull;
    if (nokill && *nokill) h ^= gpl_hash64(nokill, strlen(nokill)) * 0xC2B2AE3D27D4EB4Full;
    return h;
}
