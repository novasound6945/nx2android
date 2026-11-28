// The shader bundle's content hash (included by gfx_vk_shader.c; tests/test_vk_bundle_hash.py runs it on the computer): gpl_hash64 of the whole file, the main part of
// the shader preparation's reuse mark (gfx_vk_shader.c bundle_hash_once, vk_gpl.h gpl_id.bundle), kept from one start to the next in DM_ROOT/vk_bundle_hash.bin beside
// the pipeline cache, vk_gpl.id and vk_gpl_seen.bin. Hashed whole at every start, Romance of the Three Kingdoms XIV's 2.3 GB bundle on a Retroid Pocket 6's SD card took
// 18 s (the launcher's "nothing to prepare" line), with 975 MB of its pages resident midway and PSI io full avg10 at 11 %, and lmkd killed background apps in that window (kill reason 1: a PSI critical
// memory stall); in another run its pages filled the page cache (MemFree 157 MB, Cached 3.3 GB) and lmkd killed a VPN app as the game started.
// The record: the bundle's size, mtime (seconds and nanoseconds) and inode, gpl_hash64 of its index (the first 12 + 32 n bytes, which vk_shaders_open has read
// already), then the content hash. A bundle of the same size, mtime and index takes the kept hash, and nothing past its index is read. Not compared: the inode, which
// FAT and exFAT (an SD card's file systems) give a file anew each time it is loaded (iunique), so every reboot would hash again (it is logged when it changed); and
// so a payload byte changed in place with the mtime put back is not seen. A new bundle (a port, a download, a copy of another one) has another mtime or size, and the
// storage move (storage.h) copies the bytes with their times. A stale hash costs a preparation skipped (vk_gpl.id): the parts are made at draws instead.
// DM_VK_BUNDLE_HASH_REUSE=0 (start-up): hashed whole at every start, and a kept hash that disagrees is logged (a check of that trade-off).
#include "vk_gpl.h"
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

#define BUNDLE_HASH_FILE "vk_bundle_hash.bin"
#define BUNDLE_HASH_MAGIC 0x31484244u   // "DBH1"
#define BUNDLE_HASH_VER 1u              // the record's layout
#ifndef BUNDLE_HASH_CHUNK
#define BUNDLE_HASH_CHUNK (64u << 20)   // a whole hash's piece (the test sets a small one)
#endif
_Static_assert(BUNDLE_HASH_CHUNK % 65536 == 0, "a piece ends on a page (4, 16 or 64 KB) and on a hash word");
typedef struct {
    uint32_t magic, ver;
    uint64_t size; int64_t mtime_s, mtime_ns; uint64_t ino;   // the bundle file's, from the fstat of its open
    uint64_t index_h, content_h;                             // gpl_hash64 of its index; of the whole file
    uint64_t check;                                          // gpl_hash64 of the fields above: a torn or damaged record is not taken
} bundle_hash_rec;
_Static_assert(sizeof(bundle_hash_rec) == 64, "bundle_hash_rec layout");
#ifdef __APPLE__
#define BUNDLE_MTIM(st) ((st)->st_mtimespec)   // (the computer's test)
#else
#define BUNDLE_MTIM(st) ((st)->st_mtim)
#endif
static uint64_t bundle_rec_check(const bundle_hash_rec *r) { return gpl_hash64(r, offsetof(bundle_hash_rec, check)); }
static int bundle_rec_read(const char *path, bundle_hash_rec *out) {   // 1: a record; 0: no file; -1: a file that is not one record of this layout
    FILE *f = fopen(path, "rb"); if (!f) return errno == ENOENT ? 0 : -1;
    bundle_hash_rec r; int ok = fread(&r, 1, sizeof r, f) == sizeof r && fgetc(f) == EOF; fclose(f);
    if (!ok || r.magic != BUNDLE_HASH_MAGIC || r.ver != BUNDLE_HASH_VER || r.check != bundle_rec_check(&r)) return -1;
    *out = r; return 1;
}
// written whole to <path>.new, then renamed over (an app stopped midway keeps the old record). Not fsync'd: a record a power cut loses or tears fails its read, and that
// start hashes again. 0, else an errno
static int bundle_rec_write(const char *path, const bundle_hash_rec *r) {
    char tmp[1100]; if ((size_t)snprintf(tmp, sizeof tmp, "%s.new", path) >= sizeof tmp) return ENAMETOOLONG;
    FILE *f = fopen(tmp, "wb"); if (!f) return errno ? errno : EIO;
    int e = fwrite(r, 1, sizeof *r, f) == sizeof *r ? 0 : errno ? errno : EIO;
    if (fclose(f) && !e) e = errno ? errno : EIO;
    if (!e && rename(tmp, path)) e = errno ? errno : EIO;
    if (e) unlink(tmp);
    return e;
}
// gpl_hash64(b, len): the bundle mapped read-only at b (len bytes, its index the first index_len; path and st: the file vk_shaders_open mapped, and its fstat)
static uint64_t bundle_content_hash(const uint8_t *b, size_t len, size_t index_len, const char *path, const struct stat *st) {
    const char *root = getenv("DM_ROOT"), *e = getenv("DM_VK_BUNDLE_HASH_REUSE"); int reuse = !(e && *e && !atoi(e));
    char side[1100] = ""; if (root && *root && (size_t)snprintf(side, sizeof side, "%s/" BUNDLE_HASH_FILE, root) >= sizeof side) side[0] = 0;
    bundle_hash_rec want = {BUNDLE_HASH_MAGIC, BUNDLE_HASH_VER, (uint64_t)len, (int64_t)BUNDLE_MTIM(st).tv_sec, (int64_t)BUNDLE_MTIM(st).tv_nsec, (uint64_t)st->st_ino,
                            gpl_hash64(b, index_len), 0, 0}, have;
    int had = side[0] ? bundle_rec_read(side, &have) : 0;
    unsigned diff = had > 0 ? (unsigned)(have.size != want.size) | (unsigned)(have.mtime_s != want.mtime_s || have.mtime_ns != want.mtime_ns) << 1 | (unsigned)(have.index_h != want.index_h) << 2 : 0;
    if (had > 0 && !diff && reuse) {
        char ino[96] = ""; if (have.ino != want.ino) snprintf(ino, sizeof ino, "; its inode %llu, was %llu (not compared)", (unsigned long long)want.ino, (unsigned long long)have.ino);
        VKLOG("shader bundle: content hash reused from " BUNDLE_HASH_FILE " (size, mtime and index unchanged: %.1f MB not read)%s", (len - index_len) / 1048576.0, ino);
        return have.content_h;
    }
    char why[96];
    if (!side[0]) snprintf(why, sizeof why, "no DM_ROOT to keep it in");
    else if (!had) snprintf(why, sizeof why, "no " BUNDLE_HASH_FILE " yet");
    else if (had < 0) snprintf(why, sizeof why, BUNDLE_HASH_FILE " unreadable or of another layout");
    else if (diff) { static const char *const w[3] = {"size", "mtime", "index"}; int n = snprintf(why, sizeof why, "the bundle's");
        for (int i = 0, k = 0; i < 3; i++) if (diff >> i & 1) n += snprintf(why + n, sizeof why - (size_t)n, "%s %s", k++ ? "," : "", w[i]);
        snprintf(why + n, sizeof why - (size_t)n, " changed"); }
    else snprintf(why, sizeof why, "DM_VK_BUNDLE_HASH_REUSE=0");
    // In pieces (vk_gpl.h gpl_hash64_more: the same value), each given back once hashed, past the index (which every shader lookup reads): its pages in this mapping
    // (madvise; a read-only file mapping faults a page in from the file again, and only the shaders a run makes are read again: Final Fantasy Resonance's 1.2 GB
    // bundle, its pages left in the process's resident set, had a footprint of 3.1-3.4 GB at its title against 2.0-2.1 GB without the hash), then in the page cache,
    // where madvise left them (posix_fadvise DONTNEED, which skips pages still mapped: hence that order; through a descriptor of its own, since vk_shaders_open closes
    // its one after the mmap: another file at the path by now would only lose cached pages)
    struct timespec t0, t1; clock_gettime(CLOCK_MONOTONIC, &t0);
    long pg = sysconf(_SC_PAGESIZE); size_t at = pg > 0 ? (index_len + (size_t)pg - 1) & ~((size_t)pg - 1) : len;   // the first page past the index
    int fd = open(path, O_RDONLY | O_CLOEXEC), fe = fd < 0 ? errno : 0;
    uint64_t h = gpl_hash64_begin(len);
    for (size_t off = 0, n; off < len; off += n) {
        n = len - off < BUNDLE_HASH_CHUNK ? len - off : BUNDLE_HASH_CHUNK;
        h = gpl_hash64_more(h, b + off, n);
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
    long long ms = (long long)(t1.tv_sec - t0.tv_sec) * 1000 + (t1.tv_nsec - t0.tv_nsec) / 1000000;
    want.content_h = h; want.check = bundle_rec_check(&want);
    if (had > 0 && !diff && have.content_h != h)
        VKLOG("[RED] shader bundle: " BUNDLE_HASH_FILE " kept content hash %016llx for this size, mtime and index, the whole file hashes to %016llx: the bundle was changed in place with its mtime put back",
              (unsigned long long)have.content_h, (unsigned long long)h);
    int we = side[0] ? bundle_rec_write(side, &want) : 0;
    char drop[160], keep[160];
    if (fe) snprintf(drop, sizeof drop, "given back to the file but left in the page cache (%s: %s)", fd < 0 ? "the bundle did not open again" : "posix_fadvise", strerror(fe));
    else snprintf(drop, sizeof drop, "each %g MB piece dropped from the page cache once hashed", BUNDLE_HASH_CHUNK / 1048576.0);
    if (!side[0]) snprintf(keep, sizeof keep, "not kept");
    else if (we) snprintf(keep, sizeof keep, BUNDLE_HASH_FILE " could not be written (%s): the next start hashes it whole again", strerror(we));
    else snprintf(keep, sizeof keep, "kept for the next start in " BUNDLE_HASH_FILE);
    VKLOG("%sshader bundle: content hash: %.1f MB read in %lld ms (%s), %s; %s", we ? "[RED] " : "", len / 1048576.0, ms, why, drop, keep);
    return h;
}
// The reuse mark from the content hash: the load-time clean-ups' words (xf: spv_xf's version and switches, the dynamic uniform buffers' mode) and DM_VK_FS_NOKILL's keys
// (nokill; NULL or "" when unset) folded in after it as bundle_hash_once always did, so the marks devices hold (vk_gpl.id, vk_gpl_seen.bin) stay good
static uint64_t bundle_mark(uint64_t content, const uint32_t xf[4], const char *nokill) {
    uint64_t h = content ^ gpl_hash64(xf, 4 * sizeof(uint32_t)) * 0x9E3779B97F4A7C15ull;
    if (nokill && *nokill) h ^= gpl_hash64(nokill, strlen(nokill)) * 0xC2B2AE3D27D4EB4Full;
    return h;
}
