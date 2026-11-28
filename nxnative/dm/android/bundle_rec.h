// The shader bundle's content hash record, DM_ROOT/vk_bundle_hash.bin: gpl_hash64 of the whole bundle file (the main part of the shader preparation's reuse mark,
// gfx_vk_shader.c bundle_hash_once), kept so that a start does not read the bundle (gigabytes on an SD card) to make the mark. Written by the downloader as the bundle
// comes in (datasync.h ds_get: every byte goes through this hash on its way to the file, so the first start after a download reads nothing), and by the host after a
// whole hash (gfx_vk_bundle_hash.inc); read by the host. One implementation for both: no Vulkan here (vk_gpl.h, where gpl_hash64 is, is the preparation's bookkeeping
// that needs none), so datasync.h includes it.
// The record is keyed on the bundle's identity in the data pack: the SHA-256 files.json lists for it (the one the downloader checked it by), its size and its index.
// Version 1 compared the mtime: exFAT keeps a file's mtime to the nanosecond in memory but stores it in 10 ms units, so once its inode was loaded again (an APK update,
// a reboot) the mtime no longer matched and the start hashed 2.2 GB again, and lmkd killed 108 processes within a second of it (a Retroid Pocket 6, 2026-11-28)
#ifndef DM_BUNDLE_REC_H
#define DM_BUNDLE_REC_H
#include "vk_gpl.h"
#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define BUNDLE_HASH_FILE "vk_bundle_hash.bin"
#define BUNDLE_REL "shaders.dmsv"     // the bundle's path in a data pack (porter/datapack.py build) and under DM_ROOT (fork_hooks_android.inc root_apply: DM_VK_SHADERS)
#define BUNDLE_HASH_MAGIC 0x31484244u   // "DBH1"
#define BUNDLE_HASH_VER 2u              // the record's layout (2: the pack's SHA-256 of the file; a record of 1 is hashed again once)
typedef struct {
    uint32_t magic, ver;
    uint64_t size; int64_t mtime_s, mtime_ns; uint64_t ino;   // the bundle file's (its stat): the size is compared; the mtime only without the pack's SHA-256; the inode logged
    uint64_t index_h, content_h;                             // gpl_hash64 of its index (the first 12 + 32 n bytes); of the whole file
    uint8_t sha256[32];                                      // the SHA-256 files.json lists for the file; all zero: none (a bundle not from a data pack)
    uint64_t check;                                          // gpl_hash64 of the fields above: a torn or damaged record is not taken
} bundle_hash_rec;
_Static_assert(sizeof(bundle_hash_rec) == 96, "bundle_hash_rec layout");
static inline uint64_t bundle_rec_check(const bundle_hash_rec *r) { return gpl_hash64(r, offsetof(bundle_hash_rec, check)); }
static inline int bundle_rec_read(const char *path, bundle_hash_rec *out) {   // 1: a record; 0: no file; -1: a file that is not one record of this layout
    FILE *f = fopen(path, "rb"); if (!f) return errno == ENOENT ? 0 : -1;
    bundle_hash_rec r; int ok = fread(&r, 1, sizeof r, f) == sizeof r && fgetc(f) == EOF; fclose(f);
    if (!ok || r.magic != BUNDLE_HASH_MAGIC || r.ver != BUNDLE_HASH_VER || r.check != bundle_rec_check(&r)) return -1;
    *out = r; return 1;
}
// r (its check filled in here) written whole to <path>.new, then renamed over (an app stopped midway keeps the old record). Not fsync'd: a record a power cut loses or
// tears fails its read, and that start hashes again. 0, else an errno
static inline int bundle_rec_write(const char *path, bundle_hash_rec *r) {
    r->magic = BUNDLE_HASH_MAGIC; r->ver = BUNDLE_HASH_VER; r->check = bundle_rec_check(r);
    char tmp[1100]; if ((size_t)snprintf(tmp, sizeof tmp, "%s.new", path) >= sizeof tmp) return ENAMETOOLONG;
    FILE *f = fopen(tmp, "wb"); if (!f) return errno ? errno : EIO;
    int e = fwrite(r, 1, sizeof *r, f) == sizeof *r ? 0 : errno ? errno : EIO;
    if (fclose(f) && !e) e = errno ? errno : EIO;
#ifdef _WIN32
    if (!e) remove(path);
#endif
    if (!e && rename(tmp, path)) e = errno ? errno : EIO;
    if (e) remove(tmp);
    return e;
}
static inline int bundle_sha_raw(const char *hex, uint8_t out[32]) {   // 64 hex digits into 32 bytes: 0, or -1 for anything else
    for (int i = 0; i < 64; i++) {
        char h = hex[i]; int d = h >= '0' && h <= '9' ? h - '0' : h >= 'a' && h <= 'f' ? h - 'a' + 10 : h >= 'A' && h <= 'F' ? h - 'A' + 10 : -1;
        if (d < 0) return -1;
        if (i & 1) out[i / 2] = (uint8_t)(out[i / 2] | d); else out[i / 2] = (uint8_t)(d << 4);
    }
    return hex[64] ? -1 : 0;
}
// The index's length from a bundle's first 12 bytes ("DMSV", version 1 or 2, the shader count n: 12 + 32 n, as gfx_vk_shader.c vk_shaders_open reads it), for a file of
// size bytes: 0 when they are not a bundle's or the index does not fit
static inline uint64_t bundle_index_len(const uint8_t head[12], uint64_t size) {
    uint32_t ver, n; memcpy(&ver, head + 4, 4); memcpy(&n, head + 8, 4);
    uint64_t len = 12 + 32ull * n;
    return size >= 12 && !memcmp(head, "DMSV", 4) && (ver == 1 || ver == 2) && len <= size ? len : 0;
}
// gpl_hash64 of a stream of bytes that come in pieces of any length (a download's): the pieces cut into whole 8-byte words, the rest kept for the next one
// (gpl_hash64_more takes words: every piece but the last a multiple of 8). The same value as gpl_hash64 of all of it
typedef struct { uint64_t h; uint8_t t[8]; unsigned tn; } bundle_hstream;
static inline void bundle_hs_begin(bundle_hstream *s, uint64_t total) { s->h = gpl_hash64_begin((size_t)total); s->tn = 0; }
static inline void bundle_hs_more(bundle_hstream *s, const void *p, size_t n) {
    const uint8_t *b = (const uint8_t *)p;
    if (s->tn) {
        size_t k = 8 - s->tn < n ? 8 - s->tn : n; memcpy(s->t + s->tn, b, k); s->tn += (unsigned)k; b += k; n -= k;
        if (s->tn < 8) return;
        s->h = gpl_hash64_more(s->h, s->t, 8); s->tn = 0;
    }
    size_t w = n & ~(size_t)7; if (w) s->h = gpl_hash64_more(s->h, b, w);
    memcpy(s->t, b + w, n - w); s->tn = (unsigned)(n - w);
}
static inline uint64_t bundle_hs_end(const bundle_hstream *s) { return gpl_hash64_more(s->h, s->t, s->tn); }   // (the bytes after the last word: hashed one by one)
#endif
