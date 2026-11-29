// A system call writing into guest memory (dm_guest_kwrite_begin / _end, host/crash.c: hle_fs.c ReadFile's pread) holds back the page swap of the span it writes
// into, and only that span: the swap of a lazy pool's chunk (gfx_vk_core.c pool_back) used to be put off a second after any host write anywhere in the pool's whole
// registration (ROMANCE OF THE THREE KINGDOMS 8 REMAKE: a 1.5 GB pool, about 2 s of draws without their buffers). Through crash.c's hooks, as in the game:
//   in flight          nvn_dirty_quiet over a span it overlaps: 2; over a span of the same range it does not: 0; nvn_dirty_swap over it: 2, no fill, no page touched
//                      (states as before, a protected page still read-only); a swap of the disjoint span goes ahead
//   ended              both go ahead over the span it wrote
//   a later slice      a write begun while the swap's first slice is copied, into its third: the first two slices are swapped, the third is not (2, done = 32 MB)
//   after the look     a write begun while a slice is copied (its pages BUSY and read-only, its check done) waits in its prepare until the slice is done, and its
//                      read() then gets every byte, over a protected page and a writable one (no EFAULT)
//   table full         64 writes in flight elsewhere: a span none of them overlaps still goes ahead; a 65th makes every span written until it ends; an end with no
//                      begin (a read in flight when the hook was registered) changes nothing
#include "../nvn/nvn_dirty.c"
#include <assert.h>
#include <fcntl.h>
#include <errno.h>
#include <stdio.h>

module_t g_mod[MAX_MOD];
int g_nmod;
module_t *module_of(const void *p) { (void)p; return NULL; }
void crash_install(void);

static int g_fail;
#define EXPECT(name, want, got) do { \
    long long want_ = (long long)(want), got_ = (long long)(got); \
    printf("%-72s expected %-9lld → got %-9lld %s\n", name, want_, got_, want_ == got_ ? "✓" : "✗"); \
    if (want_ != got_) g_fail++; \
} while (0)

static size_t pg;
static int fills, fill_at;   // fill_at: what fill does at its first call (0 nothing, 1 begin a write into the third slice, 2 start a reader into the slice it is copying)
static uint8_t *g_third, *g_rd; static size_t g_rd_len;
static _Atomic int rd_done; static ssize_t rd_got; static int rd_err; static pthread_t rdr;
static void *reader(void *a) {   // a ReadFile: begin, read() straight into the destination, end
    (void)a; int z = open("/dev/zero", O_RDONLY);
    dm_guest_kwrite_begin(g_rd, g_rd_len); rd_got = read(z, g_rd, g_rd_len); rd_err = errno; dm_guest_kwrite_end(g_rd, g_rd_len);
    close(z); atomic_store(&rd_done, 1); return NULL;
}
static int rd_waited;   // the reader had not finished after 50 ms of the slice's copy
static int fill(void *at, size_t n, size_t off, void *ctx) {   // the pages stay where they are: the swap's own steps around fill are what is tested
    (void)at; (void)n; (void)off; (void)ctx;
    if (fills++ == 0 && fill_at == 1) dm_guest_kwrite_begin(g_third, 64);
    if (fills == 1 && fill_at == 2) {
        assert(pthread_create(&rdr, NULL, reader, NULL) == 0);
        for (int i = 0; i < 50 && !atomic_load(&rd_done); i++) usleep(1000);
        rd_waited = !atomic_load(&rd_done);
    }
    return 0;
}
static int writable(uint8_t *p) {   // a system call writing into the page works (EFAULT when it is read-only)
    int fd = open("/dev/zero", O_RDONLY); ssize_t r = read(fd, p, 16); close(fd); return r == 16;
}

int main(void) {
    crash_install();
    pg = (size_t)getpagesize();
    enum { MB = 1 << 20 };
    size_t len = 8 * MB;
    uint8_t *mem = mmap(NULL, len, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (mem == MAP_FAILED) { perror("mmap"); return 2; }
    nvn_dirty_add_range(mem, len);
    range_t *r = find_span((uintptr_t)mem, len);
    nvn_dirty_protect(mem + 40 * pg, 4 * pg);   // a texture inside the span written below, protected as the replay leaves it
    uint8_t *w = mem + 48 * pg + 100; size_t wn = 1000;   // the file read's destination
    uint8_t *near = mem + 32 * pg, *far = mem + 128 * pg; size_t nn = 32 * pg, fn = 16 * pg;   // a span over it, and one of the same range away from it

    dm_guest_kwrite_begin(w, wn);
    EXPECT("in flight: quiet over a span it overlaps", 2, nvn_dirty_quiet(near, nn));
    EXPECT("in flight: quiet over the whole range", 2, nvn_dirty_quiet(mem, len));
    EXPECT("in flight: quiet over a span of the same range it does not overlap", 0, nvn_dirty_quiet(far, fn));
    uint8_t before[64]; for (int i = 0; i < 64; i++) before[i] = atomic_load(&r->state[32 + i]);
    size_t done = 1; fills = 0; fill_at = 0;
    EXPECT("in flight: swap over a span it overlaps", 2, nvn_dirty_swap(near, nn, fill, NULL, &done));
    EXPECT("in flight: that swap filled nothing", 0, fills);
    EXPECT("in flight: that swap reports nothing swapped", 0, done);
    int same = 1; for (int i = 0; i < 64; i++) same &= before[i] == atomic_load(&r->state[32 + i]);
    EXPECT("in flight: every page state as before", 1, same);
    EXPECT("in flight: the texture's page is still protected (read-only)", 0, writable(mem + 41 * pg));
    EXPECT("in flight: a page beside it is writable", 1, writable(mem + 36 * pg));
    fills = 0;
    EXPECT("in flight: swap over the span it does not overlap", 0, nvn_dirty_swap(far, fn, fill, NULL, &done));
    EXPECT("in flight: that swap filled its one slice", 1, fills);
    dm_guest_kwrite_end(w, wn);
    EXPECT("ended: quiet over the span it wrote", 0, nvn_dirty_quiet(near, nn));
    fills = 0;
    EXPECT("ended: swap over the span it wrote", 0, nvn_dirty_swap(near, nn, fill, NULL, &done));
    EXPECT("ended: that swap filled its one slice", 1, fills);
    EXPECT("ended: the texture's page still protected after the swap", PG_PROT, atomic_load(&r->state[41]));
    nvn_dirty_remove_range(mem); munmap(mem, len);

    // a write begun while the first of three slices is copied, into the third
    len = 40 * MB; mem = mmap(NULL, len, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0); assert(mem != MAP_FAILED);
    nvn_dirty_add_range(mem, len); g_third = mem + 36 * MB;
    fills = 0; fill_at = 1; done = 0;
    EXPECT("a later slice: swap", 2, nvn_dirty_swap(mem, len, fill, NULL, &done));
    EXPECT("a later slice: slices filled", 2, fills);
    EXPECT("a later slice: bytes swapped (the two slices before it)", 32 * MB, done);
    EXPECT("a later slice: its page writable", 1, writable(g_third));
    dm_guest_kwrite_end(g_third, 64);
    fills = 0; fill_at = 0;
    EXPECT("a later slice, ended: swap", 0, nvn_dirty_swap(mem, len, fill, NULL, &done));
    EXPECT("a later slice, ended: slices filled", 3, fills);
    nvn_dirty_remove_range(mem); munmap(mem, len);

    // a write begun after the swap looked: it waits for the slice, then reads in full
    len = 8 * MB; mem = mmap(NULL, len, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0); assert(mem != MAP_FAILED);
    nvn_dirty_add_range(mem, len); r = find_span((uintptr_t)mem, len);
    nvn_dirty_protect(mem + 8 * pg, 4 * pg);
    g_rd = mem + 11 * pg; g_rd_len = 2 * pg;   // the texture's last page (protected) and the next (writable)
    fills = 0; fill_at = 2; atomic_store(&rd_done, 0);
    EXPECT("after the look: swap", 0, nvn_dirty_swap(mem, len, fill, NULL, &done));
    pthread_join(rdr, NULL);
    EXPECT("after the look: the read waited for the slice's copy", 1, rd_waited);
    EXPECT("after the look: read() got every byte (no EFAULT)", (long long)(2 * pg), rd_got < 0 ? -rd_err : rd_got);
    EXPECT("after the look: the protected page it read into is let through", PG_NONE, atomic_load(&r->state[11]));
    EXPECT("after the look: the rest of the texture still protected", PG_PROT, atomic_load(&r->state[10]));

    // the table full
    static uint8_t other[65 * 64];   // the writes' destinations: none in the range
    dm_guest_kwrite_end(other + 64 * 64, 64);   // an end with no begin
    for (int i = 0; i < 64; i++) dm_guest_kwrite_begin(other + i * 64, 64);
    EXPECT("table full: quiet over a span none of them writes", 0, nvn_dirty_quiet(mem, len));
    dm_guest_kwrite_begin(other + 64 * 64, 64);
    EXPECT("table full: a 65th write in flight, quiet over any span", 2, nvn_dirty_quiet(mem, len));
    dm_guest_kwrite_end(other, 64);
    EXPECT("table full: one in the table ended, the 65th still counted", 2, nvn_dirty_quiet(mem, len));
    dm_guest_kwrite_end(other + 64 * 64, 64);
    EXPECT("table full: the 65th ended", 0, nvn_dirty_quiet(mem, len));
    for (int i = 1; i < 64; i++) dm_guest_kwrite_end(other + i * 64, 64);
    EXPECT("every write ended", 0, nvn_dirty_quiet(mem, len) | g_nkw | g_kw_over);
    nvn_dirty_remove_range(mem); munmap(mem, len);

    printf("t_dirty_kwrite: %s\n", g_fail ? "FAILED" : "all passed"); return g_fail != 0;
}
