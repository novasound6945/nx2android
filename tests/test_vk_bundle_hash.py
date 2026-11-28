"""The shader bundle's content hash kept across starts (nxnative/dm/android/gfx_vk_bundle_hash.inc, its record bundle_rec.h), run on a bundle file of the test's own: the
reuse mark must stay the value bundle_hash_once made before the hash was kept, whether the hash is taken from vk_bundle_hash.bin or read whole in pieces. The record is
taken by the bundle's SHA-256 in files.json, its size and its index (its mtime not compared), else by the size, the mtime within 2 s and the index; a whole hash is
held to its rate. (The downloader's record: tests/test_datasync.py BundleRecord.)"""
from pathlib import Path
import subprocess
import tempfile
import unittest
from host_cc import posix, ubsan

ROOT = Path(__file__).resolve().parents[1]
DM = ROOT / 'nxnative/dm'

CODE = r'''
#define _GNU_SOURCE
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#ifndef POSIX_FADV_DONTNEED
#define POSIX_FADV_DONTNEED 4   // (macOS has no posix_fadvise: the recorder below stands in for it everywhere)
#endif
static char g_log[16][700]; static int g_nlog;
#define VKLOG(...) do { if (g_nlog < 16) { snprintf(g_log[g_nlog], sizeof g_log[0], __VA_ARGS__); printf("[vk] %s\n", g_log[g_nlog++]); } } while (0)
#define LAST (g_log[g_nlog - 1])
// the bundle as mapped by start(); the pages given back: madvise, then posix_fadvise on the same range, the pieces one after another, never the index
static const uint8_t *g_map; static size_t g_len, g_at;
static int mad_n, fadv_n, fadv_err; static size_t mad_from, mad_to, fadv_lo, fadv_hi;
static int madvise_rec(void *p, size_t n, int advice) {
    size_t from = (size_t)((const uint8_t *)p - g_map);
    assert(advice == MADV_DONTNEED && from >= g_at && from + n <= g_len);
    mad_from = from; mad_to = from + n; mad_n++; return madvise(p, n, advice);
}
static int fadvise_rec(int fd, off_t off, off_t n, int advice) {
    assert(fd >= 0 && advice == POSIX_FADV_DONTNEED);
    assert((size_t)off == mad_from && (size_t)(off + n) == mad_to);
    if (!fadv_n) fadv_lo = (size_t)off; else assert((size_t)off == fadv_hi);
    fadv_hi = (size_t)(off + n); fadv_n++; return fadv_err;
}
#define madvise madvise_rec
#define posix_fadvise fadvise_rec
#define BUNDLE_HASH_CHUNK (64u << 10)
#define BUNDLE_HASH_STEP (16u << 10)   // (four steps a piece)
#define BUNDLE_HASH_RATE (16u << 20)   // (a whole hash of a test bundle takes 20 ms or so: start() checks it took at least its due time)
#include "gfx_vk_bundle_hash.inc"
#undef madvise

static char dir[600], bpath[700], spath[700], npath[720];
static const uint32_t XF[4] = {1u, 1u, 0u, 1u | 0x44590000u};
// bundle_hash_once's mark as it was made before the content hash was kept (copied as it stood)
static uint64_t old_mark(const uint8_t *g_bundle, size_t g_bundle_len, const char *nokill) {
    uint32_t xf[4]; memcpy(xf, XF, sizeof xf);
    uint64_t g_bundle_h = gpl_hash64(g_bundle, g_bundle_len) ^ gpl_hash64(xf, sizeof xf) * 0x9E3779B97F4A7C15ull;
    { const char *e = nokill; if (e && *e) g_bundle_h ^= gpl_hash64(e, strlen(e)) * 0xC2B2AE3D27D4EB4Full; }
    return g_bundle_h;
}
enum { HASHED, REUSED };
static int g_lock;   // the bundle made unreadable once mapped: the second open (for posix_fadvise) fails
// one start: the bundle mapped as vk_shaders_open maps it (the descriptor closed), the mark made as bundle_hash_once makes it. *old: the old mark of the file as it is
static uint64_t start(int expect, const char *nokill, uint64_t *old) {
    int fd = open(bpath, O_RDONLY); assert(fd >= 0); struct stat st; assert(!fstat(fd, &st));
    size_t len = (size_t)st.st_size; const uint8_t *b = mmap(NULL, len, PROT_READ, MAP_SHARED, fd, 0); assert(b != MAP_FAILED); close(fd);
    uint32_t n; memcpy(&n, b + 8, 4); size_t index_len = 12 + 32 * (size_t)n; long pg = sysconf(_SC_PAGESIZE);
    g_map = b; g_len = len; g_at = (index_len + (size_t)pg - 1) & ~((size_t)pg - 1); mad_n = fadv_n = 0; g_nlog = 0;
    *old = old_mark(b, len, nokill);
    if (expect == REUSED && g_at < len) assert(!mprotect((void *)(b + g_at), len - g_at, PROT_NONE));   // a read past the index faults
    if (g_lock) assert(!chmod(bpath, 0));
    struct timespec h0, h1; clock_gettime(CLOCK_MONOTONIC, &h0);
    uint64_t m = bundle_mark(bundle_content_hash(b, len, index_len, bpath, &st), XF, nokill);
    clock_gettime(CLOCK_MONOTONIC, &h1);
    if (g_lock) assert(!chmod(bpath, 0644));
    double took = (h1.tv_sec - h0.tv_sec) + (h1.tv_nsec - h0.tv_nsec) / 1e9;
    if (expect == REUSED && g_at < len) assert(!mprotect((void *)(b + g_at), len - g_at, PROT_READ));
    assert(g_nlog >= 1);
    if (expect == REUSED) assert(strstr(LAST, "shader bundle: content hash reused from vk_bundle_hash.bin (") && !mad_n && !fadv_n);
    else assert(strstr(LAST, "shader bundle: content hash: ") && strstr(LAST, " MB read in ") && strstr(LAST, " MB/s, held under 16 MB/s at ") && took >= (double)len / BUNDLE_HASH_RATE);
#ifdef __linux__
    if (expect == HASHED) assert(strstr(LAST, "at the idle I/O priority") || strstr(LAST, "own I/O priority (Operation not permitted)"));   // (a container may refuse it)
#else
    if (expect == HASHED) assert(strstr(LAST, "at the thread's own I/O priority (no ioprio_set on this system)"));
#endif
    munmap((void *)b, len);
    assert(access(npath, F_OK));   // no <record>.new left
    return m;
}
static long fsize(const char *p) { struct stat st; return stat(p, &st) ? -1 : (long)st.st_size; }
static void set_mtime(long s, long ns) { struct timespec t[2] = {{0, UTIME_OMIT}, {s, ns}}; assert(!utimensat(AT_FDCWD, bpath, t, 0)); }
static void poke(size_t off, uint8_t v) { int fd = open(bpath, O_WRONLY); assert(fd >= 0); assert(pwrite(fd, &v, 1, (off_t)off) == 1); close(fd); }   // in place: the same inode
static void put_bundle(size_t payload, uint32_t seed) {   // a version 2 header, 3 entries, the payload
    size_t len = 12 + 32 * 3 + payload; uint8_t *d = calloc(1, len); assert(d);
    uint32_t ver = 2, n = 3; memcpy(d, "DMSV", 4); memcpy(d + 4, &ver, 4); memcpy(d + 8, &n, 4);
    for (uint32_t i = 0; i < 3; i++) { uint64_t key = 0x1000 + i; uint32_t e[6] = {i & 1, 108, (uint32_t)(payload / 4), 108, 20, 0};
        memcpy(d + 12 + 32 * i, &key, 8); memcpy(d + 20 + 32 * i, e, 24); }
    for (size_t i = 108; i < len; i++) { seed ^= seed << 13; seed ^= seed >> 17; seed ^= seed << 5; d[i] = (uint8_t)seed; }
    FILE *f = fopen(bpath, "wb"); assert(f && fwrite(d, 1, len, f) == len && !fclose(f)); free(d);
}
// files.json with the bundle's entry (sha: 64 hex digits, size: the bundle's size, or another) between two other files, as porter/publish.py writes it: compact (format 2:
// one line an entry) or indented (format 1); NULL: no files.json
static void put_list(const char *sha, long size, int compact) {
    char p[720]; snprintf(p, sizeof p, "%s/files.json", dir);
    if (!sha) { unlink(p); return; }
    FILE *f = fopen(p, "w"); assert(f);
    static const char *const other = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";
    if (compact) fprintf(f, "{\n \"format\": 2,\n \"id\": \"%s\",\n \"bundles\": [\n  {\"path\":\"bundles/b0000.tar\",\"size\":10,\"sha256\":\"%s\"}\n ],\n \"files\": [\n"
                         "  {\"path\":\"RomFS/a.bin\",\"size\":3,\"sha256\":\"%s\",\"bundle\":0},\n  {\"path\":\"shaders.dmsv\",\"size\":%ld,\"sha256\":\"%s\"},\n"
                         "  {\"path\":\"shaders.dmsv.old\",\"size\":1,\"sha256\":\"%s\"}\n ]\n}", other, other, other, size, sha, other);
    else fprintf(f, "{\n \"id\": \"%s\",\n \"files\": [\n  {\n   \"path\": \"RomFS/a.bin\",\n   \"size\": 3,\n   \"sha256\": \"%s\"\n  },\n  {\n   \"path\": \"shaders.dmsv\",\n"
                 "   \"size\": %ld,\n   \"sha256\": \"%s\"\n  }\n ]\n}", other, other, size, sha);
    assert(!fclose(f));
}
static void get_rec(bundle_hash_rec *r) { FILE *f = fopen(spath, "rb"); assert(f && fread(r, 1, sizeof *r, f) == sizeof *r); fclose(f); }
static void put_rec(const void *r, size_t n) { FILE *f = fopen(spath, "wb"); assert(f); assert(fwrite(r, 1, n, f) == n); assert(!fclose(f)); }

int main(int argc, char **argv) {
    assert(argc == 3); int mode = atoi(argv[2]);
    snprintf(dir, sizeof dir, "%s", argv[1]); snprintf(bpath, sizeof bpath, "%s/shaders.dmsv", dir);
    snprintf(spath, sizeof spath, "%s/vk_bundle_hash.bin", dir); snprintf(npath, sizeof npath, "%s.new", spath);
    setenv("DM_ROOT", dir, 1); unsetenv("DM_VK_BUNDLE_HASH_REUSE");
    uint64_t old, m, m2;
    if (mode == 0) {
        put_bundle(5 * 65536 + 1237, 1); set_mtime(1700000000, 123456789);   // 6 pieces, the last with a tail of bytes
        // a first start: hashed whole in pieces, each piece past the index given back to the mapping and the page cache; the record kept
        m = start(HASHED, NULL, &old); assert(m == old);
        assert(strstr(LAST, "(no vk_bundle_hash.bin yet)") && strstr(LAST, "dropped from the page cache") && strstr(LAST, "kept for the next start in vk_bundle_hash.bin"));
        assert(fadv_n == 6 && mad_n == 6 && fadv_lo == g_at && fadv_hi == g_len && fsize(spath) == 96 && strstr(LAST, "(files.json does not list it: by its mtime)"));
        // the next: the kept hash, the same mark, nothing past the index read
        m2 = start(REUSED, NULL, &old); assert(m2 == m && old == m);
        assert(strstr(LAST, "(the size, the mtime within 2 s and the index unchanged: ") && strstr(LAST, "files.json does not list the bundle"));
        // DM_VK_FS_NOKILL's keys: the old mark too, from the kept hash and from a whole one (DM_VK_BUNDLE_HASH_REUSE=0, the kept hash agreeing: no red line)
        const char *nk = "0x1234abcd,0x55";
        m2 = start(REUSED, nk, &old); assert(m2 == old && m2 != m);
        setenv("DM_VK_BUNDLE_HASH_REUSE", "0", 1); m2 = start(HASHED, nk, &old); unsetenv("DM_VK_BUNDLE_HASH_REUSE");
        assert(m2 == old && g_nlog == 1 && strstr(LAST, "(DM_VK_BUNDLE_HASH_REUSE=0)"));
        // the payload written in place (the same size and inode), a new mtime: hashed again
        for (int i = 0; i < 16; i++) poke(40000 + (size_t)i, 0xA5); set_mtime(1700000100, 5);
        m = start(HASHED, NULL, &old); assert(m == old && strstr(LAST, "(the bundle's mtime changed)"));
        // one payload byte changed and the mtime put back: the kept hash is taken, stale (the trade-off: the bytes past the index are not compared)
        poke(200000, 0x5A); set_mtime(1700000100, 5);
        m2 = start(REUSED, NULL, &old); assert(m2 == m && old != m);
        // DM_VK_BUNDLE_HASH_REUSE=0: hashed whole, the stale kept hash logged red, the right one kept for the next start
        setenv("DM_VK_BUNDLE_HASH_REUSE", "0", 1); m = start(HASHED, NULL, &old); unsetenv("DM_VK_BUNDLE_HASH_REUSE");
        assert(m == old && g_nlog == 2 && strstr(g_log[0], "[RED] shader bundle: vk_bundle_hash.bin kept content hash") && !strstr(LAST, "[RED]"));
        m2 = start(REUSED, NULL, &old); assert(m2 == old && m2 == m);
        // a shader's key changed (the index), size and mtime put back: hashed again
        poke(12 + 32, 0x77); set_mtime(1700000100, 5);
        m = start(HASHED, NULL, &old); assert(m == old && strstr(LAST, "(the bundle's index changed)"));
        // the mtime's nanoseconds alone, or a second more (what FAT's 2 s and exFAT's 10 ms units do to it when the inode is loaded again): the kept hash; two seconds: hashed
        set_mtime(1700000100, 6); m2 = start(REUSED, NULL, &old); assert(m2 == m && m2 == old);
        set_mtime(1700000101, 0); m2 = start(REUSED, NULL, &old); assert(m2 == m);
        set_mtime(1700000099, 990000000); m2 = start(REUSED, NULL, &old); assert(m2 == m);
        set_mtime(1700000102, 5); m = start(HASHED, NULL, &old); assert(m == old && strstr(LAST, "(the bundle's mtime changed)"));
        set_mtime(1700000100, 6); m = start(HASHED, NULL, &old); assert(m == old && strstr(LAST, "(the bundle's mtime changed)"));
        // the same bytes and times in a new file over it (a new inode: as FAT and exFAT give a file at each mount): the kept hash, the inode logged
        struct stat a, b2; assert(!stat(bpath, &a));
        { char t[720]; snprintf(t, sizeof t, "%s.copy", bpath); FILE *i = fopen(bpath, "rb"), *o = fopen(t, "wb"); assert(i && o); int c; while ((c = fgetc(i)) != EOF) fputc(c, o);
          fclose(i); assert(!fclose(o)); struct timespec ts[2] = {{0, UTIME_OMIT}, {1700000100, 6}}; assert(!utimensat(AT_FDCWD, t, ts, 0)); assert(!rename(t, bpath)); }
        assert(!stat(bpath, &b2) && b2.st_ino != a.st_ino);
        m2 = start(REUSED, NULL, &old); assert(m2 == old && m2 == m && strstr(LAST, "(not compared)"));
        // one byte longer, the mtime put back: hashed again (the size; the index the same)
        { FILE *f = fopen(bpath, "ab"); assert(f); fputc(1, f); assert(!fclose(f)); } set_mtime(1700000100, 6);
        m = start(HASHED, NULL, &old); assert(m == old && strstr(LAST, "(the bundle's size changed)"));
        // size, mtime and index at once
        put_bundle(4 * 65536 + 3, 9); set_mtime(1700000200, 0);
        m = start(HASHED, NULL, &old); assert(m == old && strstr(LAST, "(the bundle's size, mtime, index changed)"));
        m2 = start(REUSED, NULL, &old); assert(m2 == m);
        return 0;
    }
    if (mode == 1) {
        // a record that is not one of this layout: hashed again, and a good one written in its place
        put_bundle(3 * 65536 + 3, 2); set_mtime(1700000000, 0);
        m = start(HASHED, NULL, &old); assert(m == old);
        bundle_hash_rec good, r; get_rec(&good);
        assert(good.magic == BUNDLE_HASH_MAGIC && good.ver == BUNDLE_HASH_VER && good.size == (uint64_t)fsize(bpath) && good.mtime_s == 1700000000 && !good.mtime_ns);
        { static const uint8_t z[32]; assert(!memcmp(good.sha256, z, 32)); }   // (no files.json: no SHA-256)
        assert(bundle_mark(good.content_h, XF, NULL) == m && good.check == bundle_rec_check(&good));
        for (int k = 0; k < 7; k++) {
            r = good; uint8_t raw[sizeof r + 1]; size_t n = sizeof r;
            if (k == 0) n = 10;                                      // short
            if (k == 1) n = 0;                                       // empty
            if (k == 2) r.magic ^= 1;                                // another magic
            if (k == 3) { r.ver = BUNDLE_HASH_VER + 1; r.check = bundle_rec_check(&r); }   // another layout version (its check good)
            if (k == 4) r.content_h ^= 1;                            // damaged: its check fails
            memcpy(raw, &r, sizeof r); if (k == 5) { raw[sizeof r] = 0; n = sizeof r + 1; }   // a trailing byte
            if (k == 6) {   // a record of layout 1 (64 bytes, no SHA-256: what devices hold from before): hashed again once
                struct { uint32_t magic, ver; uint64_t size; int64_t s, ns; uint64_t ino, index_h, content_h, check; } v1 = {BUNDLE_HASH_MAGIC, 1, good.size, good.mtime_s, good.mtime_ns, good.ino, good.index_h, good.content_h, 0};
                v1.check = gpl_hash64(&v1, offsetof(bundle_hash_rec, ino) + 3 * 8); memcpy(raw, &v1, sizeof v1); n = sizeof v1; assert(n == 64);
            }
            put_rec(raw, n);
            m2 = start(HASHED, NULL, &old); assert(m2 == m && strstr(LAST, "(vk_bundle_hash.bin unreadable or of another layout)") && strstr(LAST, "kept for the next start"));
            m2 = start(REUSED, NULL, &old); assert(m2 == m);
        }
        // a folder where the record goes: not read, not written (logged red), the mark still right
        assert(!unlink(spath) && !mkdir(spath, 0755));
        m2 = start(HASHED, NULL, &old); assert(m2 == m && strstr(LAST, "[RED] shader bundle: content hash: ") && strstr(LAST, "vk_bundle_hash.bin could not be written"));
        assert(!rmdir(spath));
        m2 = start(HASHED, NULL, &old); assert(m2 == m && strstr(LAST, "(no vk_bundle_hash.bin yet)"));
        return 0;
    }
    if (mode == 2) {
        put_bundle(2 * 65536 + 1, 3); set_mtime(1700000000, 42);
        if (geteuid()) {
            // a folder that cannot be written: hashed, logged red, nothing left there
            assert(!chmod(dir, 0555));
            m = start(HASHED, NULL, &old); assert(m == old && strstr(LAST, "[RED] ") && strstr(LAST, "(no vk_bundle_hash.bin yet)") && strstr(LAST, "could not be written"));
            assert(!chmod(dir, 0755) && fsize(spath) < 0);
            // the bundle that does not open again (for posix_fadvise): its pieces given back to the file only, the record kept
            g_lock = 1; m = start(HASHED, NULL, &old); g_lock = 0;
            assert(m == old && !fadv_n && mad_n == 3 && strstr(LAST, "left in the page cache (the bundle did not open again") && strstr(LAST, "kept for the next start"));
            m2 = start(REUSED, NULL, &old); assert(m2 == m);
            assert(!unlink(spath));
        }
        // posix_fadvise refused: said so, the record kept
        fadv_err = EINVAL; m = start(HASHED, NULL, &old); fadv_err = 0;
        assert(m == old && fadv_n == 3 && strstr(LAST, "left in the page cache (posix_fadvise: ") && strstr(LAST, "kept for the next start"));
        // no DM_ROOT, or an empty one: hashed at every start, kept nowhere
        assert(!unlink(spath));
        unsetenv("DM_ROOT"); m = start(HASHED, NULL, &old); assert(m == old && strstr(LAST, "(no DM_ROOT to keep it in)") && strstr(LAST, "; not kept"));
        setenv("DM_ROOT", "", 1); m = start(HASHED, NULL, &old); assert(m == old && strstr(LAST, "(no DM_ROOT to keep it in)"));
        assert(fsize(spath) < 0); setenv("DM_ROOT", dir, 1);
        // a bundle within its index's page: nothing to give back
        put_bundle(40, 4); set_mtime(1700000000, 0);
        m = start(HASHED, NULL, &old); assert(m == old && !mad_n && !fadv_n);
        m2 = start(REUSED, NULL, &old); assert(m2 == m);
        return 0;
    }
    if (mode == 4) {
        // the bundle in files.json: the record taken by the pack's SHA-256, the size and the index, its mtime not compared (exFAT: nanoseconds in memory, 10 ms stored)
        const char *A = "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa", *B = "BBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBB";
        put_bundle(3 * 65536 + 5, 5); set_mtime(1700000000, 123456789); long len = fsize(bpath);
        put_list(A, len, 1);
        m = start(HASHED, NULL, &old); assert(m == old && strstr(LAST, "(no vk_bundle_hash.bin yet)") && strstr(LAST, "kept for the next start in vk_bundle_hash.bin with its SHA-256 in files.json"));
        bundle_hash_rec r; get_rec(&r); uint8_t ra[32]; assert(!bundle_sha_raw(A, ra) && !memcmp(r.sha256, ra, 32) && r.size == (uint64_t)len);
        m2 = start(REUSED, NULL, &old); assert(m2 == m && strstr(LAST, "(the data pack's SHA-256, the size and the index unchanged: ") && !strstr(LAST, "mtime"));
        set_mtime(1700000100, 0);   // (the mtime moved, the bytes the same: an APK update on exFAT; a copy with new times)
        m2 = start(REUSED, NULL, &old); assert(m2 == m && m2 == old && strstr(LAST, "; its mtime +99.877 s from the record's (not compared)"));
        put_list(A, len, 0); m2 = start(REUSED, NULL, &old); assert(m2 == m);   // (files.json indented, format 1)
        // another SHA-256 in files.json (a new pack's bundle of the same size and index): hashed, and kept with the new one
        put_list(B, len, 1); m2 = start(HASHED, NULL, &old); assert(m2 == m && strstr(LAST, "(the bundle's SHA-256 in files.json changed)"));
        get_rec(&r); assert(!bundle_sha_raw(B, ra) && !memcmp(r.sha256, ra, 32));
        m2 = start(REUSED, NULL, &old); assert(m2 == m);
        // the bundle changed (a byte of its payload in place, the mtime put back) and files.json says so: hashed, the new mark
        poke(70000, 0x11); set_mtime(1700000100, 0); put_list(A, len, 1);
        m = start(HASHED, NULL, &old); assert(m == old && m != m2 && strstr(LAST, "(the bundle's SHA-256 in files.json changed)"));
        // files.json lists the bundle at another size (not this file), or not at all: the size, the mtime within 2 s and the index decide
        put_list(A, len + 1, 1); m2 = start(REUSED, NULL, &old); assert(m2 == m && strstr(LAST, "mtime within 2 s") && strstr(LAST, "files.json lists the bundle at another size"));
        put_list(NULL, 0, 0); m2 = start(REUSED, NULL, &old); assert(m2 == m && strstr(LAST, "files.json does not list the bundle"));
        set_mtime(1700000200, 0); m2 = start(HASHED, NULL, &old); assert(m2 == m && strstr(LAST, "(the bundle's mtime changed)") && strstr(LAST, "(files.json does not list it: by its mtime)"));
        // a record with no SHA-256 and files.json back: hashed once, then taken by the SHA-256 whatever the mtime
        put_list(A, len, 1); m2 = start(HASHED, NULL, &old); assert(m2 == m && strstr(LAST, "(the bundle's SHA-256 in files.json changed)"));
        set_mtime(1600000000, 0); m2 = start(REUSED, NULL, &old); assert(m2 == m);
        // the index changed: hashed whatever files.json says
        poke(12 + 32 * 2, 0x42); m = start(HASHED, NULL, &old); assert(m == old && strstr(LAST, "(the bundle's index changed)"));
        // a path files.json cannot hold as it is, or one outside DM_ROOT: no entry
        { uint64_t sz; uint8_t sh[32]; assert(!bundle_pack_entry(dir, "/elsewhere/shaders.dmsv", sh, &sz));
          char q[720]; snprintf(q, sizeof q, "%s/sha\"ders.dmsv", dir); assert(!bundle_pack_entry(dir, q, sh, &sz));
          assert(bundle_pack_entry(dir, bpath, sh, &sz) == 1 && sz == (uint64_t)len); }
        put_list(NULL, 0, 0);
        return 0;
    }
    if (mode == 5) {
        // a files folder the downloader filled (datasync.h ds_bundle_kept: test_the_downloaders_record_is_taken): its record taken, nothing past the index read, the
        // mark the whole file's; and still after the mtime is cut to exFAT's 10 ms units (the inode loaded again)
        snprintf(spath, sizeof spath, "%s/vk_bundle_hash.bin", dir); assert(fsize(spath) == 96);
        m = start(REUSED, NULL, &old); assert(m == old && strstr(LAST, "(the data pack's SHA-256, the size and the index unchanged: "));
        struct stat st; assert(!stat(bpath, &st)); set_mtime((long)BUNDLE_MTIM(&st).tv_sec, BUNDLE_MTIM(&st).tv_nsec / 10000000 * 10000000);
        m2 = start(REUSED, NULL, &old); assert(m2 == m);
        return 0;
    }
    if (mode == 3) {
        // gpl_hash64 in pieces is gpl_hash64, for every length and every piece that is a multiple of 8 (the last any length)
        static uint8_t buf[4100]; uint32_t s = 7; for (size_t i = 0; i < sizeof buf; i++) { s ^= s << 13; s ^= s >> 17; s ^= s << 5; buf[i] = (uint8_t)s; }
        static const size_t piece[] = {8, 16, 24, 40, 64, 1024, 4096};
        for (size_t n = 0; n <= sizeof buf; n += n < 80 ? 1 : 61)
            for (size_t p = 0; p < sizeof piece / sizeof *piece; p++) {
                uint64_t h = gpl_hash64_begin(n);
                for (size_t off = 0, k; off < n; off += k) { k = n - off < piece[p] ? n - off : piece[p]; h = gpl_hash64_more(h, buf + off, k); }
                assert(h == gpl_hash64(buf, n));
            }
        return 0;
    }
    return 2;
}
'''


@unittest.skipUnless(posix(), 'a POSIX C compiler (mmap, mprotect, setenv) is required')
class BundleHash(unittest.TestCase):
    exe = None

    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory(prefix='nx2a_bundle_hash_')
        t = Path(cls.tmp.name); (t / 'test.c').write_text(CODE, encoding='utf-8')
        flags = ['-fsanitize=undefined', '-fno-sanitize-recover=all'] if ubsan() else []
        subprocess.run(['cc', '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-Wno-missing-field-initializers', *flags, '-I' + str(DM / 'android'),
                        str(t / 'test.c'), '-o', str(t / 'test')], check=True)
        cls.exe = t / 'test'

    @classmethod
    def tearDownClass(cls): cls.tmp.cleanup()

    def run_mode(self, mode):
        with tempfile.TemporaryDirectory(prefix='nx2a_bundle_hash_root_') as root:
            r = subprocess.run([str(self.exe), root, str(mode)], capture_output=True, text=True, timeout=120)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            left = sorted(p.name for p in Path(root).iterdir())
            self.assertEqual([n for n in left if n not in ('shaders.dmsv', 'vk_bundle_hash.bin')], [], 'only the bundle and its record are left')
            return r.stdout

    def test_kept_hash_and_whole_hash_give_the_old_mark(self): self.run_mode(0)
    def test_records_of_another_layout_are_hashed_again(self): self.run_mode(1)
    def test_no_room_to_keep_it_and_page_cache_failures(self): self.run_mode(2)
    def test_hash_in_pieces_is_the_same_hash(self): self.run_mode(3)
    def test_the_packs_sha256_keys_the_record_not_the_mtime(self): self.run_mode(4)

    def test_the_downloaders_record_is_taken(self):   # a shaders.dmsv downloaded (broken off and resumed) by datasync.h: the host takes the record it wrote
        import sys; sys.path.insert(0, str(Path(__file__).resolve().parent)); import test_datasync as tds
        if not tds.CC: self.skipTest(tds.NO_CC)
        with tempfile.TemporaryDirectory(prefix='nx2a_bundle_hash_dl_') as t:
            srv, _, _ = tds.make_pack(Path(t), 'server', shaders=tds.dmsv(300_001, 'e2e')); r = Path(t) / 'root'; r.mkdir()
            step = (srv / 'files.json').stat().st_size + 150_007
            for _ in range(20):
                x = tds.sync(srv, r, '--break', step)
                if x['result'] != 'ERR_NET': break
            self.assertEqual(x['result'], 'DONE', x['text']); self.assertIn('shaders.dmsv: its content hash', x['text'])
            out = subprocess.run([str(self.exe), str(r), '5'], capture_output=True, text=True, timeout=120)
            self.assertEqual(out.returncode, 0, out.stdout + out.stderr)

    def test_the_host_makes_its_mark_through_it(self):
        s = (DM / 'android/gfx_vk_shader.c').read_text(encoding='utf-8')
        self.assertIn('#include "gfx_vk_bundle_hash.inc"', s)
        self.assertIn('g_bundle_h = bundle_mark(bundle_content_hash(g_bundle, g_bundle_len, (size_t)(12 + 32ull * g_nent), g_bundle_path, &g_bundle_st), xf, getenv("DM_VK_FS_NOKILL"));', s)
        self.assertNotIn('gpl_hash64(g_bundle, g_bundle_len)', s, 'the whole hash runs only in gfx_vk_bundle_hash.inc')


if __name__ == '__main__': unittest.main()
