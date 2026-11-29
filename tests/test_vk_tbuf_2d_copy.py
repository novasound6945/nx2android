"""A sampled texel buffer binding over a texture (gfx_vk_tex.c "texel buffer reads of textures"): the production tbuf_desc_for, view_num, img_fmt_cls and
vk_tbuf_view_2d with its copy, compiled with Vulkan stubs that record what is made and recorded. The texture's row 0 of level 0 is copied into a 64 KB buffer of its
own (zeros past the row) at the first read, in the upload command buffer behind a full barrier, and a texel buffer view in the texture's format is bound (no dummy, no
[RED] line), its class going to the shader variants as for a buffer texture; it is copied again after a fill on the CPU's side (cgen) and, for a texture the GPU
writes, once a present; it goes with the texture's image (img_drop); textures the copy does not take keep the dummy and the [RED] line, which now names the reason;
storage bindings, DM_VK_TBUF_2D_COPY=0 and buffer textures are as before. Romance of the Three Kingdoms 8 Remake's d07ed992f95ff00f kinds: a 3D texture, an array or a
cube gives row 0 of slice 0 / layer 0 / face 0; a depth texture its depth aspect's row as floats (D24 through the GPU conversion); a colour texture whose channels are
mapped and that the GPU has not written, its row read on the CPU from guest storage with the mapping applied (the pure parts: tests/test_vk_small_tex.py)."""
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parent))
import csrc  # noqa: E402

ROOT = Path(__file__).resolve().parents[1]

STUBS = r'''
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan_core.h>
#include <assert.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "nxnative/dm/gfx/nvn/nvn_obj.h"
static char logs[64][768]; static int nlog, nred;   // the replay's log lines (VKLOG, LOG), the [RED] ones counted
static void capture(const char *fmt, ...) { va_list ap; va_start(ap, fmt); char *l = logs[nlog++ % 64]; vsnprintf(l, sizeof logs[0], fmt, ap); va_end(ap); if (strstr(l, "[RED]")) nred++; }
#define VKLOG(...) capture(__VA_ARGS__)
#define LOG(...) capture(__VA_ARGS__)
static const char *last_log(void) { return nlog ? logs[(nlog - 1) % 64] : ""; }
static int logged(const char *a, const char *b) { for (int i = 0; i < nlog && i < 64; i++) if (strstr(logs[i], a) && (!b || strstr(logs[i], b))) return 1; return 0; }
@RED_ONCE@
@TB2D_HOW@
@FMT@
@IMG@
@BIND@
static struct { VkDevice dev; VkPhysicalDevice pd; VkPhysicalDeviceProperties props; } V;
static uint64_t g_tex_frame, g_up_gen = 1; static int g_tracing, g_x_tracepass = -1, g_tbuf2d_copy = 1;
static struct { struct { uint64_t key; } *sh[6]; } S;
static struct { uint64_t key; } vs_shader = {0xae839f0c53f1f54cull};
// the formats this harness binds (vk_fmt): NVN format -> what gfx_vk_tex.c's table makes of it
static vkfmt_t FMTS[0x9D];
static void fmt(int n, VkFormat vk, int bpb, int is_int, int is_sint) { vkfmt_t *f = &FMTS[n]; f->vk = vk; f->kind = 1; f->bpb = (uint8_t)bpb; f->bw = f->bh = 1; f->is_int = (uint8_t)is_int; f->is_sint = (uint8_t)is_sint; }
static void fmts(void) {
    fmt(0x01, VK_FORMAT_R8_UNORM, 1, 0, 0); fmt(0x0A, VK_FORMAT_R32_SFLOAT, 4, 0, 0); fmt(0x0B, VK_FORMAT_R32_UINT, 4, 1, 0); fmt(0x0C, VK_FORMAT_R32_SINT, 4, 1, 1);
    fmt(0x25, VK_FORMAT_R8G8B8A8_UNORM, 4, 0, 0); fmt(0x27, VK_FORMAT_R8G8B8A8_UINT, 4, 1, 0); fmt(0x28, VK_FORMAT_R8G8B8A8_SINT, 4, 1, 1);
    fmt(0x29, VK_FORMAT_R16G16B16A16_SFLOAT, 8, 0, 0); fmt(0x2E, VK_FORMAT_R32G32B32A32_SFLOAT, 16, 0, 0); fmt(0x38, VK_FORMAT_R8G8B8A8_SRGB, 4, 0, 0);
    fmt(0x6D, VK_FORMAT_R8G8B8A8_UNORM, 4, 0, 0); FMTS[0x6D].swz.a = VK_COMPONENT_SWIZZLE_ONE;   // RGBX8: alpha read as one
    fmt(0x34, VK_FORMAT_D32_SFLOAT, 4, 0, 0); FMTS[0x34].depth = 1;
    fmt(0x31, VK_FORMAT_S8_UINT, 1, 1, 0); FMTS[0x31].stencil = 1; fmt(0x32, VK_FORMAT_D16_UNORM, 2, 0, 0); FMTS[0x32].depth = 1;
    fmt(0x33, VK_FORMAT_X8_D24_UNORM_PACK32, 4, 0, 0); FMTS[0x33].depth = 1; fmt(0x35, VK_FORMAT_D24_UNORM_S8_UINT, 4, 0, 0); FMTS[0x35].depth = FMTS[0x35].stencil = 1;
    fmt(0x9A, VK_FORMAT_B8G8R8A8_UNORM, 4, 0, 0); fmt(0x9C, VK_FORMAT_B8G8R8A8_SRGB, 4, 0, 0); fmt(0x3D, VK_FORMAT_A2B10G10R10_UNORM_PACK32, 4, 0, 0);
    fmt(0x41, VK_FORMAT_BC1_RGB_UNORM_BLOCK, 8, 0, 0); FMTS[0x41].bw = FMTS[0x41].bh = 4; FMTS[0x41].compressed = 1;
    fmt(0x44, VK_FORMAT_BC3_UNORM_BLOCK, 16, 0, 0); FMTS[0x44].bw = FMTS[0x44].bh = 4; FMTS[0x44].compressed = 1;
    fmt(0x48, VK_FORMAT_BC3_SRGB_BLOCK, 16, 0, 0); FMTS[0x48].bw = FMTS[0x48].bh = 4; FMTS[0x48].compressed = 1;
}
static const vkfmt_t *vk_fmt(int f) { return f > 0 && f < 0x9D && FMTS[f].kind ? &FMTS[f] : NULL; }
// the texture being bound: its registration, its view and the image vk_tex finds for it
static tex_t cur_tex; static view_t cur_view; static int has_view; static vkimg_t *cur_im; static int sub_open = 1;
static int ntex;   // vk_tex calls: an image made or uploaded for the binding
static vkimg_t *vk_tex(const tex_t *t) { (void)t; ntex++; return cur_im; }
static vkimg_t *vk_tex_by_id(int tid, const view_t **v, const tex_t **t) { if (!tid) return NULL; *v = has_view ? &cur_view : NULL; *t = &cur_tex; return (vkimg_t *)1; }
static void alias_check(vkimg_t *im) { (void)im; }
static int vk_sub_open(void) { return sub_open; }
static void vk_lrz_forget(vkimg_t *im) { (void)im; }
static void vk_tex_view_drop_all(vkimg_t *im) { (void)im; }
static void nvn_dirty_release(const void *m, size_t n) { (void)m; (void)n; }
static uint64_t g_img_n = 100, g_img_bytes = 1 << 30;
// a buffer texture's own view (gfx_vk_tex.c vk_tbuf_view_f): not this harness's subject, its calls are counted
static int ntbufv, tbufv_float, tbufv_storage;
static VkBufferView vk_tbuf_view_f(const tex_t *t, int storage, int as_float) { (void)t; ntbufv++; tbufv_float = as_float; tbufv_storage = storage; return (VkBufferView)(uintptr_t)0x7b; }
// what is recorded, in order: B a full barrier, F a fill of a buffer, C a copy from an image into a buffer (cb: which command buffer)
#define UPLOAD_CB ((VkCommandBuffer)(uintptr_t)0x55)
static struct { char op; VkCommandBuffer cb; uint64_t obj; } ev[256]; static int nev;
static void note(char op, VkCommandBuffer cb, uint64_t obj) { assert(nev < 256); ev[nev].op = op; ev[nev].cb = cb; ev[nev].obj = obj; nev++; }
static VkCommandBuffer vk_upload_cmd(void) { assert(sub_open); return UPLOAD_CB; }
static void vk_img_barrier_all(VkCommandBuffer cb) { note('B', cb, 0); }
static VkDeviceSize fill_off, fill_size; static uint32_t fill_data;
static void vkCmdFillBuffer(VkCommandBuffer cb, VkBuffer b, VkDeviceSize o, VkDeviceSize n, uint32_t d) { note('F', cb, (uint64_t)(uintptr_t)b); fill_off = o; fill_size = n; fill_data = d; }
// block-compressed rows decoded on the CPU (vk_tbuf_view_2d's bc branch; the decode itself: tests/test_vk_small_tex.py): refused with no reason of its own (the "not an uncompressed
// colour or depth format" line) unless bc_on, then a decoded row of bc_vk texels of bc_bpt bytes, byte i (i * 7 + 3) & 255, as wide as the texture and the cap allow; what it was asked
static int bc_on, nbc_rows; static VkFormat bc_vk = VK_FORMAT_R8G8B8A8_UNORM; static unsigned bc_bpt = 4; static size_t bc_cap;
static int vk_tex_bc_row_check(const nvn_texdesc *d, VkFormat *vkf, unsigned *bpt, const char **why) { (void)d; (void)why; if (!bc_on) return 0; *vkf = bc_vk; *bpt = bc_bpt; return 1; }
static int vk_tex_bc_row0(const nvn_texdesc *d, const void *mem, uint64_t size, uint8_t *row, size_t cap, uint32_t *texels, VkFormat *vkf, unsigned *bpt, const char **why) {
    (void)size; (void)why; assert(bc_on && mem); nbc_rows++; bc_cap = cap;
    uint32_t n = d->width < cap / bc_bpt ? d->width : (uint32_t)(cap / bc_bpt); for (size_t i = 0; i < (size_t)n * bc_bpt; i++) row[i] = (uint8_t)((i * 7 + 3) & 255);
    *texels = n; *vkf = bc_vk; *bpt = bc_bpt; return 1; }
// a texture of a sparse virtual pool (gfx_vk_tex.c sparse_tex): its storage is not at t->mem
static int sparse_flag;
static int sparse_tex(const tex_t *t) { (void)t; return sparse_flag; }
// rows mapped on the CPU (vk_tex_swz_row0, tests/test_vk_small_tex.py): what it was asked, and a row of 0xab texels in the mapped format (vk_swz_fmt, the production table)
static int swz_calls, swz_refuse, swz_sw[4]; static VkFormat swz_vk; static unsigned swz_bpb; static const void *swz_mem;
int vk_swz_fmt(VkFormat vk, VkFormat *out, unsigned *bpt);   // (the production one, cut below)
static int vk_tex_swz_row0(const nvn_texdesc *d, const void *mem, uint64_t size, VkFormat vk, unsigned bpb, const int sw[4], uint8_t *row, size_t cap, uint32_t *texels, VkFormat *vkf, unsigned *bpt, const char **why) {
    (void)size; swz_calls++; memcpy(swz_sw, sw, sizeof swz_sw); swz_vk = vk; swz_bpb = bpb; swz_mem = mem;
    if (swz_refuse) { *why = "its storage was refused by the deswizzle"; return 0; }
    VkFormat out; unsigned ob; assert(vk_swz_fmt(vk, &out, &ob)); uint32_t n = d->width < cap / ob ? d->width : (uint32_t)(cap / ob); memset(row, 0xab, (size_t)n * ob);
    *texels = n; *vkf = out; *bpt = ob; return 1; }
// scratch memory of the submission (vk_scratch) and copies between buffers: K (cb: which command buffer; the destination)
#define SCRATCH_BUF ((VkBuffer)(uintptr_t)0x5d)
static uint8_t scratch_mem[65536];
static void *vk_scratch(VkDeviceSize n, VkDeviceSize al, VkBuffer *b, VkDeviceSize *o) { (void)al; assert(n <= sizeof scratch_mem); *b = SCRATCH_BUF; *o = 0; return scratch_mem; }
static VkBufferCopy kopy_r; static VkBuffer kopy_src, kopy_dst;
// image regions staged through the scratch buffer, D24 depth made floats there (gfx_vk_tex.c stage_image, its GPU pass): Z, what it was given; its buffer, or none (dz_refuse)
#define DZ_BUF ((VkBuffer)(uintptr_t)0x5c)
static int dz_refuse, dz_conv; static uint32_t dz_n; static VkDeviceSize dz_bytes; static VkBufferImageCopy dz_r; static VkImage dz_img;
static VkBufferImageCopy copy_r; static uint32_t copy_n; static VkImage copy_src; static VkBuffer copy_dst;
static void vkCmdCopyImageToBuffer(VkCommandBuffer cb, VkImage s, VkImageLayout sl, VkBuffer d, uint32_t n, const VkBufferImageCopy *r) {
    assert(sl == VK_IMAGE_LAYOUT_GENERAL && n == 1); note('C', cb, (uint64_t)(uintptr_t)d); copy_src = s; copy_dst = d; copy_n = n; copy_r = *r; }
static void vkCmdCopyBuffer(VkCommandBuffer cb, VkBuffer s, VkBuffer d, uint32_t n, const VkBufferCopy *r) { assert(n == 1); note('K', cb, (uint64_t)(uintptr_t)d); kopy_src = s; kopy_dst = d; kopy_r = *r; }
static VkBuffer stage_image(VkCommandBuffer cb, const vkimg_t *im, const VkBufferImageCopy *r, uint32_t n, VkDeviceSize bytes, int conv) {
    assert(cb == UPLOAD_CB && n == 1); note('Z', cb, 0); dz_img = im->img; dz_r = *r; dz_n = n; dz_bytes = bytes; dz_conv = conv; return dz_refuse ? VK_NULL_HANDLE : DZ_BUF; }
// a row's channel mapping on the GPU (gfx_vk_tex.c "channel mappings on the GPU": swz_init, stage_swz, shaders/swzrow.comp; the moves are vk_swz_codes's, compiled below, and the
// shader's are tests/test_vk_small_tex.py's subject): W, what it was given; its buffer and the mapped texels' offset in it, or none (sw_refuse: no scratch buffer; sw_bad: no pipeline)
#define SWZ_BUF ((VkBuffer)(uintptr_t)0x5e)
enum { SWZ_OFF = 4096 };
static int sw_refuse, sw_bad, nsw_init, nswz_gpu, sw_srgb; static uint32_t sw_n, sw_one, sw_codes; static unsigned sw_nc, sw_cb; static VkImage sw_img;
static int swz_init(void) { nsw_init++; return !sw_bad; }
static VkBuffer stage_swz(VkCommandBuffer ucb, const vkimg_t *im, uint32_t n, unsigned nc, unsigned cb, uint32_t one, uint32_t codes, int srgb, VkDeviceSize *off) {
    assert(ucb == UPLOAD_CB && !sw_bad); note('W', ucb, 0); nswz_gpu++; sw_img = im->img; sw_n = n; sw_nc = nc; sw_cb = cb; sw_one = one; sw_codes = codes; sw_srgb = srgb;
    if (sw_refuse) return VK_NULL_HANDLE;
    *off = SWZ_OFF; return SWZ_BUF; }
static uintptr_t handles = 1000; static VkBufferCreateInfo made_bi; static int nbuf, buf_refuse, nbuf_destroyed, nmem_freed; static VkBuffer bound_buf; static VkDeviceMemory bound_mem;
static VkResult vkCreateBuffer(VkDevice d, const VkBufferCreateInfo *ci, const VkAllocationCallbacks *a, VkBuffer *out) {
    (void)d; (void)a; if (buf_refuse) return VK_ERROR_OUT_OF_DEVICE_MEMORY; made_bi = *ci; nbuf++; *out = (VkBuffer)++handles; return VK_SUCCESS; }
static void vkGetBufferMemoryRequirements(VkDevice d, VkBuffer b, VkMemoryRequirements *r) { (void)d; (void)b; *r = (VkMemoryRequirements){made_bi.size, 256, 3}; }
static uint32_t mem_want, mem_avoid;
static uint32_t vk_mem_type(uint32_t bits, VkMemoryPropertyFlags w, VkMemoryPropertyFlags av) { (void)bits; mem_want = w; mem_avoid = av; return 1; }
static int nalloc;   // driver allocations of memory of a copy's own (vkAllocateMemory)
static VkResult vkAllocateMemory(VkDevice d, const VkMemoryAllocateInfo *ai, const VkAllocationCallbacks *a, VkDeviceMemory *m) { (void)d; (void)a; assert(ai->allocationSize == made_bi.size && ai->memoryTypeIndex == 1); nalloc++; *m = (VkDeviceMemory)++handles; return VK_SUCCESS; }
// the image blocks (gfx_vk_core.c vk_image_memory): each copy a slot of one block (BLOCK_MEM) at its offset, *sub a token naming the slot; what it was asked
#define BLOCK_MEM ((VkDeviceMemory)(uintptr_t)0xb10c)
static int nslot; static VkDeviceSize slot_off; static uint32_t slot_type; static VkMemoryRequirements slot_req;
static VkDeviceMemory vk_image_memory(const VkMemoryRequirements *r, uint32_t type, VkDeviceSize *off, void **sub) {
    slot_req = *r; slot_type = type; int *tok = malloc(sizeof *tok); assert(tok); *tok = nslot; *off = slot_off = (VkDeviceSize)(nslot++ % 512) * 65536 + 65536; *sub = tok; return BLOCK_MEM; }
static VkDeviceSize bound_off;
static VkResult vkBindBufferMemory(VkDevice d, VkBuffer b, VkDeviceMemory m, VkDeviceSize o) { (void)d; bound_buf = b; bound_mem = m; bound_off = o; return VK_SUCCESS; }
static void vkDestroyBuffer(VkDevice d, VkBuffer b, const VkAllocationCallbacks *a) { (void)d; (void)b; (void)a; nbuf_destroyed++; }
static void vkFreeMemory(VkDevice d, VkDeviceMemory m, const VkAllocationCallbacks *a) { (void)d; (void)m; (void)a; nmem_freed++; }
static VkBufferViewCreateInfo last_bview; static int nbview;
static VkResult vkCreateBufferView(VkDevice d, const VkBufferViewCreateInfo *ci, const VkAllocationCallbacks *a, VkBufferView *out) { (void)d; (void)a; last_bview = *ci; nbview++; *out = (VkBufferView)++handles; return VK_SUCCESS; }
static int nfmtq;
static void vkGetPhysicalDeviceFormatProperties(VkPhysicalDevice p, VkFormat f, VkFormatProperties *o) {   // (sRGB: no texel buffers, as on most devices)
    (void)p; nfmtq++; *o = (VkFormatProperties){.bufferFeatures = f == VK_FORMAT_R8G8B8A8_SRGB ? 0 : VK_FORMAT_FEATURE_UNIFORM_TEXEL_BUFFER_BIT}; }
static VkBufferView freed_bview[2048]; static int nfreed_bview; static VkBuffer freed_buf[2048]; static VkDeviceMemory freed_mem[2048]; static int nfreed_buf, nfreed_img;
static char free_order[4096]; static int nfree_order;   // V a texel buffer view, U a buffer, S a buffer in a block's slot, in the order they were listed for freeing
static void vk_defer_free_bview(VkBufferView v) { assert(nfreed_bview < 2048 && nfree_order < 4096); freed_bview[nfreed_bview++] = v; free_order[nfree_order++] = 'V'; }
static void vk_defer_free_buffer(VkBuffer b, VkDeviceMemory m) { assert(nfreed_buf < 2048 && nfree_order < 4096); freed_buf[nfreed_buf] = b; freed_mem[nfreed_buf++] = m; free_order[nfree_order++] = 'U'; }
// a buffer in a slot (gfx_vk_core.c vk_defer_free_buffer_sub): listed with the buffers (its memory the block's), the slot it gives back recorded and its token freed
static int freed_slot[2048], nfreed_sub;
static void vk_defer_free_buffer_sub(VkBuffer b, void *sub) { assert(nfreed_buf < 2048 && nfree_order < 4096 && sub); freed_buf[nfreed_buf] = b; freed_mem[nfreed_buf++] = BLOCK_MEM; free_order[nfree_order++] = 'S';
    freed_slot[nfreed_sub++] = *(int *)sub; free(sub); }
static void vk_defer_free_image(VkImage i, VkDeviceMemory m) { (void)i; (void)m; nfreed_img++; }
static void vk_defer_free_image_sub(VkImage i, void *sub) { (void)i; (void)sub; nfreed_img++; }
static void vk_defer_free_view(VkImageView v) { (void)v; }
'''

MAIN = r'''
static unsigned nsrc;
// a texture's image as img_new makes it: one level and layer, single-sample, colour, looked up and filled in this submission
static vkimg_t *image(int nvn, uint32_t w, uint32_t h, VkImageViewType vt) {
    vkimg_t *im = calloc(1, sizeof *im); assert(im);
    im->img = (VkImage)(uintptr_t)(100 + ++nsrc); im->w = w; im->h = h; im->d = 1; im->layers = 1; im->levels = 1; im->samples = 1; im->target = vt == VK_IMAGE_VIEW_TYPE_1D ? 0 : 1;
    im->nvn_format = nvn; im->fmt = FMTS[nvn].vk; im->vtype = vt;
    im->aspect = FMTS[nvn].depth ? VK_IMAGE_ASPECT_DEPTH_BIT | (FMTS[nvn].stencil ? VK_IMAGE_ASPECT_STENCIL_BIT : 0) : FMTS[nvn].stencil ? VK_IMAGE_ASPECT_STENCIL_BIT : VK_IMAGE_ASPECT_COLOR_BIT;
    im->usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT; im->layout = VK_IMAGE_LAYOUT_GENERAL; im->cgen = 1;   // (its upload)
    return im;
}
static void use(vkimg_t *im, int target) {
    cur_im = im; has_view = 0; memset(&cur_tex, 0, sizeof cur_tex); cur_tex.magic = MAGIC('T', 'E', 'X', 0); cur_tex.serial = nsrc;
    cur_tex.d = (nvn_texdesc){.target = target, .format = im->nvn_format, .width = im->w, .height = im->h, .depth = 1, .levels = 1};
}
static int g_num;   // the class tbuf_desc_for gave
static VkBufferView bind(int kind, int reg, uint8_t fmt) {   // vertex shader ae839f0c53f1f54c's texel buffer binding 2 at slot reg (fmt: the image format it declares, 0 none)
    dmsv_bind b; memset(&b, 0, sizeof b); b.kind = (uint8_t)kind; b.desc = kind == RK_IMG_TBUF ? RD_STORAGE_TBUF : RD_TBUF; b.binding = 2; b.reg = (int16_t)reg; b.fmt = fmt;
    return tbuf_desc_for(0, &b, 10670, &g_num);
}
static int ops_since(int from, char op) { int n = 0; for (int i = from; i < nev; i++) n += ev[i].op == op; return n; }
static void submission(void) { nev = 0; g_up_gen++; }   // (each has an upload command buffer of its own)
static void drop_all(vkimg_t **v, int n) { for (int i = 0; i < n; i++) img_drop(v[i]); }
int main(void) {
    fmts(); S.sh[0] = (void *)&vs_shader; V.props.limits.maxTexelBufferElements = 1u << 27; V.props.limits.bufferImageGranularity = 64;
    setenv("DM_VK_TBUF_FLOAT", "1", 1);   // (read once: the float view of 32-bit integer texels, case 6)
    // 1. the neutral 8x8 RGBA8 texture under slot 3, read as a texel buffer: its row 0 is copied into a buffer of its own and an RGBA8 texel buffer view of it is bound
    vkimg_t *a = image(0x25, 8, 8, VK_IMAGE_VIEW_TYPE_2D); use(a, NVN_TEXTURE_TARGET_2D);
    VkBufferView v1 = bind(RK_TBUF, 3, 0);
    assert(v1 && a->tb2d && nbuf == 1 && nbview == 1 && !nred && g_num == 0 && !ntbufv);
    assert(made_bi.size == 8192 && made_bi.usage == (VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT) && made_bi.sharingMode == VK_SHARING_MODE_EXCLUSIVE);   // (its 32-byte row and 4 KB of zeros at least, in 4 KB)
    assert(mem_want == VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT && mem_avoid == VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT && bound_buf == a->tb2d->buf && bound_mem == a->tb2d->mem);
    //    its memory a slot of the image blocks (vk_image_memory, asked with the buffer's requirements and memory type), bound at the slot's offset: no allocation of its own
    assert(a->tb2d->mem == BLOCK_MEM && a->tb2d->sub && *(int *)a->tb2d->sub == 0 && bound_off == slot_off && slot_req.size == 8192 && slot_type == 1 && nslot == 1 && !nalloc);
    //    and in its image's count of its copies' memory, which the [mem] line reads (cp_bytes)
    assert(a->cp_bytes == 8192 && a->tb2d->bytes == 8192);
    assert(last_bview.buffer == a->tb2d->buf && last_bview.format == VK_FORMAT_R8G8B8A8_UNORM && last_bview.offset == 0 && last_bview.range == 8192 && a->tb2d->size == 8192);   // (2048 texels: the row, then zeros)
    // recorded in order in the upload command buffer: a full barrier, zeros over the whole buffer, a barrier, then row 0 of level 0 (8 x 1 texels) at the buffer's start
    assert(nev == 4 && ev[0].op == 'B' && ev[1].op == 'F' && ev[2].op == 'B' && ev[3].op == 'C');
    for (int i = 0; i < nev; i++) assert(ev[i].cb == UPLOAD_CB);
    assert(fill_off == 0 && fill_size == VK_WHOLE_SIZE && fill_data == 0 && ev[1].obj == (uint64_t)(uintptr_t)a->tb2d->buf);
    assert(copy_src == a->img && copy_dst == a->tb2d->buf && copy_r.bufferOffset == 0 && copy_r.bufferRowLength == 0 && copy_r.bufferImageHeight == 0);
    assert(copy_r.imageSubresource.aspectMask == VK_IMAGE_ASPECT_COLOR_BIT && copy_r.imageSubresource.mipLevel == 0 && copy_r.imageSubresource.baseArrayLayer == 0 && copy_r.imageSubresource.layerCount == 1);
    assert(!copy_r.imageOffset.x && !copy_r.imageOffset.y && !copy_r.imageOffset.z && copy_r.imageExtent.width == 8 && copy_r.imageExtent.height == 1 && copy_r.imageExtent.depth == 1);
    assert(g_tb2d_made == 1 && g_tb2d_copies == 1 && g_tb2d_binds == 1 && g_tb2d_live == 1 && g_tb2d_mem == 8192);
    assert(logged("shader ae839f0c53f1f54c binding 2 (slot 3) reads texture id 10670 (nvn format 0x25 target 1 8x8) as a texel buffer: it reads a copy of its row 0 of level 0 (8 texels, then zeros; a float view; 1 copies made)", NULL));
    assert(strstr(last_log(), "texel buffer bindings over textures: 1 reads of their row copies, 1 copies made, 1 copies into them recorded (0 rows mapped on the CPU, 0 on the GPU, 0 of depth; 0 copies evicted for room)"));
    // 2. bound again, the texture unchanged: the same view, nothing recorded or made (the count line at 2, then at 4)
    submission(); assert(bind(RK_TBUF, 3, 0) == v1 && nev == 0 && nbuf == 1 && nbview == 1 && strstr(last_log(), "2 reads"));
    int nl = nlog; assert(bind(RK_TBUF, 3, 0) == v1 && nlog == nl);   // (3: no line)
    // 3. the texture uploaded again (pkg_upload_: cgen): its row copied again over the same buffer behind a barrier, no fill, the view kept
    a->cgen++; submission(); assert(bind(RK_TBUF, 3, 0) == v1 && nev == 2 && ev[0].op == 'B' && ev[1].op == 'C' && copy_dst == a->tb2d->buf && nbuf == 1 && g_tb2d_copies == 2);
    // 4. a texture the GPU writes (gpu_w, no generation): copied again once a present while it is read so
    a->gpu_w = 1; submission(); bind(RK_TBUF, 3, 0); assert(ops_since(0, 'C') == 0);   // (copied in this present already)
    g_tex_frame++; submission(); bind(RK_TBUF, 3, 0); assert(ops_since(0, 'C') == 1 && g_tb2d_copies == 3);
    submission(); bind(RK_TBUF, 3, 0); assert(ops_since(0, 'C') == 0 && g_tb2d_copies == 3);
    // 5. the texture's image goes (an eviction, its pool's end, the idle trim: img_drop): the copy's view, then its buffer and its block's slot, once the GPU is past the submission
    VkBuffer abuf = a->tb2d->buf; VkDeviceMemory amem = a->tb2d->mem;
    img_drop(a);
    assert(nfreed_bview == 1 && freed_bview[0] == v1 && nfreed_buf == 1 && freed_buf[0] == abuf && freed_mem[0] == amem && g_tb2d_live == 0 && nfreed_img == 1);
    assert(nfreed_sub == 1 && freed_slot[0] == 0);
    assert(nfree_order == 2 && free_order[0] == 'V' && free_order[1] == 'S');   // (the view before its buffer)
    // 6. integer textures: a view in their class, which goes to the shader variants; 32-bit integer texels take the float view where the binding declares no integer format
    //    (DM_VK_TBUF_FLOAT, as a buffer texture's), and keep the integer one where it declares one (r32ui, SPIR-V image format 33)
    vkimg_t *u8 = image(0x27, 16, 4, VK_IMAGE_VIEW_TYPE_2D); use(u8, NVN_TEXTURE_TARGET_2D); bind(RK_TBUF, 3, 0); assert(g_num == 1 && last_bview.format == VK_FORMAT_R8G8B8A8_UINT);
    vkimg_t *s8 = image(0x28, 16, 4, VK_IMAGE_VIEW_TYPE_2D); use(s8, NVN_TEXTURE_TARGET_2D); bind(RK_TBUF, 3, 0); assert(g_num == 2 && last_bview.format == VK_FORMAT_R8G8B8A8_SINT);
    vkimg_t *u32 = image(0x0B, 64, 1, VK_IMAGE_VIEW_TYPE_2D); use(u32, NVN_TEXTURE_TARGET_2D);
    VkBufferView vf = bind(RK_TBUF, 3, 0); assert(g_num == 0 && last_bview.format == VK_FORMAT_R32_SFLOAT);
    VkBufferView vu = bind(RK_TBUF, 3, 33); assert(g_num == 1 && last_bview.format == VK_FORMAT_R32_UINT && vu != vf && u32->tb2d->v[1] == vu);   // (a second view of the same copy)
    int b0 = nbuf; assert(bind(RK_TBUF, 3, 0) == vf && bind(RK_TBUF, 3, 33) == vu && nbuf == b0);
    //    a view of the texture in another format of the same texel size reads the same bytes in it (R32F over RGBA8, as on the Switch); a third format is refused
    vkimg_t *rv = image(0x25, 32, 32, VK_IMAGE_VIEW_TYPE_2D); use(rv, NVN_TEXTURE_TARGET_2D); has_view = 1; memset(&cur_view, 0, sizeof cur_view); cur_view.set_format = 1; cur_view.format = 0x0A;
    bind(RK_TBUF, 3, 0); assert(last_bview.format == VK_FORMAT_R32_SFLOAT && rv->tb2d && g_num == 0);
    has_view = 0; bind(RK_TBUF, 3, 0); assert(last_bview.format == VK_FORMAT_R8G8B8A8_UNORM);
    has_view = 1; cur_view.format = 0x0C; nred = 0; assert(!bind(RK_TBUF, 4, 33) && nred == 1 && strstr(last_log(), "(no row copy of it: its copy has views in two other formats already)"));
    //    a view in a format of another texel size is refused
    cur_view.format = 0x29; assert(!bind(RK_TBUF, 5, 0) && nred == 2 && strstr(last_log(), "(no row copy of it: its format is not an uncompressed colour or depth format of its image's texel size)")); has_view = 0;
    // 7. a 1D texture: its texels, the same way
    vkimg_t *line = image(0x01, 300, 1, VK_IMAGE_VIEW_TYPE_1D); use(line, NVN_TEXTURE_TARGET_1D); submission();
    assert(bind(RK_TBUF, 3, 0) && last_bview.format == VK_FORMAT_R8_UNORM && last_bview.range == 8192 && copy_src == line->img && copy_r.imageExtent.width == 300 && copy_r.imageExtent.height == 1);
    //    the row's texels from a wider format: a row of 64 KB, the most a copy holds (4096 RGBA32F texels, no zeros past them)
    vkimg_t *wide = image(0x2E, 4096, 2, VK_IMAGE_VIEW_TYPE_2D); use(wide, NVN_TEXTURE_TARGET_2D); assert(bind(RK_TBUF, 3, 0) && last_bview.range == 65536 && copy_r.imageExtent.width == 4096);
    // 8. what the copy does not take: the dummy (VK_NULL_HANDLE here) and the [RED] line as before, which names the reason (once a shader and slot, as before)
    nred = 0; int c = nbuf;
    vkimg_t *big = image(0x2E, 4097, 1, VK_IMAGE_VIEW_TYPE_2D); use(big, NVN_TEXTURE_TARGET_2D);
    assert(!bind(RK_TBUF, 6, 0) && big->tb2d_no == 1 && nbuf == c && nred == 1);
    assert(strstr(last_log(), "[RED] [vk] shader ae839f0c53f1f54c reads texture slot 6 as a texel buffer (the answer table says buffer) but a texture of target 1 (nvn format 0x2e, 4097x1) is bound there: it reads zeros (no row copy of it: its row is over 64 KB)"));
    nl = nlog; assert(!bind(RK_TBUF, 6, 0) && nlog == nl && nred == 1);   // (refused once; the line once a shader and slot)
    vkimg_t *bc = image(0x41, 64, 64, VK_IMAGE_VIEW_TYPE_2D); use(bc, NVN_TEXTURE_TARGET_2D); assert(!bind(RK_TBUF, 7, 0) && nred == 2 && strstr(last_log(), "its format is not an uncompressed colour or depth format"));
    //    RGBX8 (alpha read as one) with no guest storage to map its row from: taken, its row mapped on the GPU from its image (case 20; case 16 maps such rows on the CPU)
    vkimg_t *x8 = image(0x6D, 8, 8, VK_IMAGE_VIEW_TYPE_2D); use(x8, NVN_TEXTURE_TARGET_2D); assert(bind(RK_TBUF, 8, 0) && x8->tb2d && nred == 2 && sw_codes == (0u | 1u << 4 | 2u << 8 | 5u << 12)); c = nbuf;
    //    an sRGB texture (no device has an sRGB texel buffer), its plain mapping too: its row as linear values in RGBA16F, here mapped on the GPU (no guest storage; case 20)
    vkimg_t *srgb = image(0x38, 8, 8, VK_IMAGE_VIEW_TYPE_2D); use(srgb, NVN_TEXTURE_TARGET_2D);
    assert(bind(RK_TBUF, 9, 0) && srgb->tb2d && nred == 2 && last_bview.format == VK_FORMAT_R16G16B16A16_SFLOAT && sw_srgb == 1 && sw_codes == (0u | 1u << 4 | 2u << 8 | 3u << 12) && sw_one == 0x3c00); c = nbuf;
    vkimg_t *sten = image(0x31, 8, 8, VK_IMAGE_VIEW_TYPE_2D); use(sten, NVN_TEXTURE_TARGET_2D); assert(!bind(RK_TBUF, 10, 0) && nred == 3 && strstr(last_log(), "(no row copy of it: a stencil texture"));
    //    the registration says so (multisample): no image is made or uploaded for the binding (vk_tex); the image says so (a multisampled image behind a single-sample registration): refused after it
    int nt = ntex;
    vkimg_t *ms = image(0x25, 8, 8, VK_IMAGE_VIEW_TYPE_2D); ms->samples = 4; use(ms, NVN_TEXTURE_TARGET_2D_MULTISAMPLE); cur_tex.d.samples = 4; assert(!bind(RK_TBUF, 12, 0) && nred == 4 && strstr(last_log(), "(no row copy of it: multisampled, or of a target with no row 0 to read)"));
    assert(ntex == nt);
    vkimg_t *msi = image(0x25, 8, 8, VK_IMAGE_VIEW_TYPE_2D); msi->samples = 4; use(msi, NVN_TEXTURE_TARGET_2D); assert(!bind(RK_TBUF, 11, 0) && nred == 5 && strstr(last_log(), "multisampled") && ntex == nt + 1 && !msi->tb2d);
    //    an identity swizzle set on the texture moves no channel: taken
    vkimg_t *sw = image(0x25, 8, 8, VK_IMAGE_VIEW_TYPE_2D); use(sw, NVN_TEXTURE_TARGET_2D); cur_tex.set_swz = 1; cur_tex.swz = 2 | 3 << 3 | 4 << 6 | 5 << 9; assert(bind(RK_TBUF, 14, 0) && sw->tb2d);
    submission(); cur_tex.swz = 4 | 3 << 3 | 2 << 6 | 5 << 9; assert(bind(RK_TBUF, 15, 0) && nred == 5 && ops_since(0, 'W') == 1 && sw_codes == (2u | 1u << 4 | 0u << 8 | 3u << 12));   // (BGRA with no guest storage: mapped on the GPU)
    //    the buffer cannot be made: refused once, not tried at every read
    buf_refuse = 1; vkimg_t *nob = image(0x25, 8, 8, VK_IMAGE_VIEW_TYPE_2D); use(nob, NVN_TEXTURE_TARGET_2D); assert(!bind(RK_TBUF, 16, 0) && nob->tb2d_no == 2 && strstr(last_log(), "its buffer could not be made"));
    buf_refuse = 0; assert(!bind(RK_TBUF, 16, 0) && nbuf == c + 1);   // (c + 1: sw's copy; x8's and srgb's before c)
    //    what still has no copy names the format the row would be read in and the mapping: a view of a packed format (A2B10G10R10 over RGBA8) with a mapping
    vkimg_t *pk = image(0x25, 8, 8, VK_IMAGE_VIEW_TYPE_2D); use(pk, NVN_TEXTURE_TARGET_2D); has_view = 1; memset(&cur_view, 0, sizeof cur_view); cur_view.set_format = 1; cur_view.format = 0x3D;
    cur_tex.set_swz = 1; cur_tex.swz = 4 | 3 << 3 | 2 << 6 | 1 << 9; nred = 0;
    assert(!bind(RK_TBUF, 17, 0) && nred == 1 && strstr(last_log(), "(no row copy of it: its channels are swizzled (a texel buffer view has no channel mapping) and its format is not one whose channels the CPU maps) (read as nvn format 0x3d, its channels selected BGR1)"));
    has_view = 0; nred = 6;   // (the count this case went on from)
    // 8b. a 3D texture, a 2D array, a cube, a cube array and a 1D array (RotK8 Remake's d07ed992f95ff00f, slot 2: a 1x1 RGBA8 3D texture): row 0 of level 0 of slice 0 / layer 0 /
    //     face 0, the same copy of a w x 1 x 1 region at layer 0 and depth 0, which the line names; no [RED]
    nred = 0; submission();
    vkimg_t *v3 = image(0x25, 1, 1, VK_IMAGE_VIEW_TYPE_3D); use(v3, NVN_TEXTURE_TARGET_3D);
    assert(bind(RK_TBUF, 2, 0) && v3->tb2d && !nred && copy_src == v3->img && copy_r.imageSubresource.baseArrayLayer == 0 && copy_r.imageSubresource.layerCount == 1 && !copy_r.imageOffset.z);
    assert(copy_r.imageExtent.width == 1 && copy_r.imageExtent.height == 1 && copy_r.imageExtent.depth == 1 && last_bview.format == VK_FORMAT_R8G8B8A8_UNORM);
    assert(logged("binding 2 (slot 2) reads texture id 10670 (nvn format 0x25 target 2 1x1) as a texel buffer: it reads a copy of its row 0 of level 0 of slice 0 (1 texels, then zeros; a float view;", NULL));
    vkimg_t *vol = image(0x25, 8, 8, VK_IMAGE_VIEW_TYPE_3D); vol->d = 4; use(vol, NVN_TEXTURE_TARGET_3D); cur_tex.d.depth = 4;
    assert(bind(RK_TBUF, 13, 0) && vol->tb2d && copy_src == vol->img && copy_r.imageExtent.width == 8 && copy_r.imageExtent.height == 1 && copy_r.imageExtent.depth == 1 && !copy_r.imageOffset.z);
    vkimg_t *lay = image(0x25, 8, 8, VK_IMAGE_VIEW_TYPE_2D_ARRAY); lay->layers = 6; use(lay, NVN_TEXTURE_TARGET_2D_ARRAY); cur_tex.d.depth = 6;
    assert(bind(RK_TBUF, 25, 0) && lay->tb2d && copy_r.imageSubresource.baseArrayLayer == 0 && copy_r.imageSubresource.layerCount == 1 && copy_r.imageExtent.width == 8);
    assert(logged("(nvn format 0x25 target 4 8x8) as a texel buffer: it reads a copy of its row 0 of level 0 of layer 0 (8 texels", NULL));
    vkimg_t *arr = image(0x25, 8, 8, VK_IMAGE_VIEW_TYPE_2D_ARRAY); arr->layers = 2; use(arr, NVN_TEXTURE_TARGET_2D_ARRAY); assert(bind(RK_TBUF, 11, 0) && arr->tb2d);   // (two layers behind a registration of depth 1)
    vkimg_t *cube = image(0x25, 16, 16, VK_IMAGE_VIEW_TYPE_CUBE); cube->layers = 6; use(cube, NVN_TEXTURE_TARGET_CUBEMAP);
    assert(bind(RK_TBUF, 2, 0) && cube->tb2d && copy_r.imageSubresource.baseArrayLayer == 0 && copy_r.imageExtent.width == 16 && logged("(nvn format 0x25 target 8 16x16) as a texel buffer: it reads a copy of its row 0 of level 0 of face 0", NULL));
    vkimg_t *carr = image(0x25, 4, 4, VK_IMAGE_VIEW_TYPE_CUBE_ARRAY); carr->layers = 12; use(carr, NVN_TEXTURE_TARGET_CUBEMAP_ARRAY); cur_tex.d.depth = 12; assert(bind(RK_TBUF, 2, 0) && carr->tb2d);
    vkimg_t *a1 = image(0x0A, 64, 1, VK_IMAGE_VIEW_TYPE_1D_ARRAY); a1->layers = 3; use(a1, NVN_TEXTURE_TARGET_1D_ARRAY); cur_tex.d.height = 3;
    assert(bind(RK_TBUF, 2, 0) && a1->tb2d && copy_r.imageExtent.width == 64 && copy_r.imageSubresource.baseArrayLayer == 0 && last_bview.format == VK_FORMAT_R32_SFLOAT && !nred);
    // 9. (no count of copies to run out of: past TB2D_COUNT or TB2D_BUDGET the least recently read goes, case 17)
    // 10. a texture with no content yet (never prepared): zeros bound, its row copied at the next read once it has content
    vkimg_t *late = image(0x25, 8, 8, VK_IMAGE_VIEW_TYPE_2D); late->layout = VK_IMAGE_LAYOUT_UNDEFINED; use(late, NVN_TEXTURE_TARGET_2D); submission();
    assert(bind(RK_TBUF, 3, 0) && nev == 2 && ev[0].op == 'B' && ev[1].op == 'F' && late->tb2d->zeroed);
    late->layout = VK_IMAGE_LAYOUT_GENERAL; late->cgen++; submission(); assert(bind(RK_TBUF, 3, 0) && nev == 2 && ev[0].op == 'B' && ev[1].op == 'C' && copy_src == late->img);
    // 11. a handle read from a uniform buffer (RK_TBUF_UBO) takes the copy too, and a refusal there stays quiet as before; a storage binding keeps the dummy (its
    //     writes would go to the copy) with no line, as before
    vkimg_t *ub = image(0x25, 8, 8, VK_IMAGE_VIEW_TYPE_2D); use(ub, NVN_TEXTURE_TARGET_2D); assert(bind(RK_TBUF_UBO, 3, 0) && ub->tb2d);
    nred = 0; use(bc, NVN_TEXTURE_TARGET_2D); assert(!bind(RK_TBUF_UBO, 20, 0) && !nred);
    vkimg_t *st = image(0x25, 8, 8, VK_IMAGE_VIEW_TYPE_2D); use(st, NVN_TEXTURE_TARGET_2D); c = nbuf; assert(!bind(RK_IMG_TBUF, 21, 0) && !st->tb2d && nbuf == c && !nred);
    // 12. DM_VK_TBUF_2D_COPY=0: the dummy and the [RED] line as before (no reason), nothing made; outside a submission nothing is recorded, so no copy either
    g_tbuf2d_copy = 0; vkimg_t *off = image(0x25, 8, 8, VK_IMAGE_VIEW_TYPE_2D); use(off, NVN_TEXTURE_TARGET_2D); assert(!bind(RK_TBUF, 22, 0) && !off->tb2d && nbuf == c && nred == 1);
    assert(strstr(last_log(), "is bound there: it reads zeros") && !strstr(last_log(), "no row copy")); g_tbuf2d_copy = 1;
    sub_open = 0; assert(!bind(RK_TBUF, 23, 0) && !off->tb2d && nbuf == c && strstr(last_log(), "(no row copy of it: outside a submission)")); sub_open = 1;
    // 13. a buffer texture: its own view as before (vk_tbuf_view_f), with DM_VK_TBUF_FLOAT's float view where the binding declares no integer format
    vkimg_t *none = image(0x0B, 64, 1, VK_IMAGE_VIEW_TYPE_2D); use(none, NVN_TEXTURE_TARGET_BUFFER); c = nbuf; int nb = ntbufv;
    assert(bind(RK_TBUF, 3, 0) == (VkBufferView)(uintptr_t)0x7b && ntbufv == nb + 1 && tbufv_float && !tbufv_storage && g_num == 0 && nbuf == c && !none->tb2d);
    assert(bind(RK_TBUF, 3, 33) && !tbufv_float && g_num == 1);
    assert(bind(RK_IMG_TBUF, 3, 33) && tbufv_storage && g_num == 1);
    //    no texture registered: the dummy, no line
    nred = 0; dmsv_bind eb; memset(&eb, 0, sizeof eb); eb.kind = RK_TBUF; eb.reg = 24; assert(!tbuf_desc_for(0, &eb, 0, &g_num) && !nred && g_num == 0);
    // 15. a depth texture (d07ed992f95ff00f's slots 0 and 1: the 1280x720 DEPTH24_STENCIL8 depth buffer): row 0 of level 0 of its depth aspect as floats, through a float view; D16
    //     and D32F copied as they are (R16_UNORM, R32_SFLOAT views), D24 made floats on the way (depth_floats, then a copy out of its buffer); copied again once a present while the
    //     GPU writes it; the line says so; no [RED]
    nred = 0; submission();
    vkimg_t *d32 = image(0x34, 1280, 720, VK_IMAGE_VIEW_TYPE_2D); d32->gpu_w = 1; use(d32, NVN_TEXTURE_TARGET_2D);
    VkBufferView dv = bind(RK_TBUF, 0, 0);
    assert(dv && d32->tb2d && !nred && g_num == 0 && last_bview.format == VK_FORMAT_R32_SFLOAT && last_bview.range == 12288);   // (5120 bytes of floats, then 7 KB of zeros)
    assert(nev == 4 && ev[0].op == 'B' && ev[1].op == 'F' && ev[2].op == 'B' && ev[3].op == 'C' && copy_src == d32->img && copy_dst == d32->tb2d->buf);
    assert(copy_r.imageSubresource.aspectMask == VK_IMAGE_ASPECT_DEPTH_BIT && copy_r.imageSubresource.baseArrayLayer == 0 && copy_r.imageExtent.width == 1280 && copy_r.imageExtent.height == 1);
    assert(logged("shader ae839f0c53f1f54c binding 2 (slot 0) reads texture id 10670 (nvn format 0x34 target 1 1280x720, a depth texture) as a texel buffer: it reads its row 0 of level 0 as depth floats (1280 texels, then zeros; vk format 100; refreshed while the GPU writes it)", NULL));
    submission(); assert(bind(RK_TBUF, 0, 0) == dv && ops_since(0, 'C') == 0);   // (copied in this present already)
    g_tex_frame++; submission(); assert(bind(RK_TBUF, 0, 0) == dv && ops_since(0, 'C') == 1 && copy_r.imageSubresource.aspectMask == VK_IMAGE_ASPECT_DEPTH_BIT && nev == 2);
    //     D16 (the 1024x1024 shadow map): an R16_UNORM view, 32768 texels of the buffer
    vkimg_t *d16 = image(0x32, 1024, 1024, VK_IMAGE_VIEW_TYPE_2D); use(d16, NVN_TEXTURE_TARGET_2D);
    assert(bind(RK_TBUF, 1, 0) && last_bview.format == VK_FORMAT_R16_UNORM && last_bview.range == 8192 && copy_r.imageSubresource.aspectMask == VK_IMAGE_ASPECT_DEPTH_BIT && copy_r.imageExtent.width == 1024 && g_num == 0);
    //     D24S8: the depth aspect into the conversion's buffer as D24 words, made floats there, then copied over the row's start (1280 x 4 bytes); an R32_SFLOAT view
    vkimg_t *d24 = image(0x35, 1280, 720, VK_IMAGE_VIEW_TYPE_2D); d24->gpu_w = 1; use(d24, NVN_TEXTURE_TARGET_2D); submission();
    assert(bind(RK_TBUF, 0, 0) && last_bview.format == VK_FORMAT_R32_SFLOAT && g_num == 0 && !nred);
    assert(nev == 5 && ev[0].op == 'B' && ev[1].op == 'F' && ev[2].op == 'B' && ev[3].op == 'Z' && ev[4].op == 'K');
    assert(dz_conv == 1 && dz_n == 1 && dz_bytes == 1280 * 4 && dz_img == d24->img && dz_r.imageSubresource.aspectMask == VK_IMAGE_ASPECT_DEPTH_BIT && dz_r.imageExtent.width == 1280 && dz_r.imageExtent.height == 1 && !dz_r.bufferOffset);
    assert(kopy_src == DZ_BUF && kopy_dst == d24->tb2d->buf && kopy_r.srcOffset == 0 && kopy_r.dstOffset == 0 && kopy_r.size == 1280 * 4);
    g_tex_frame++; submission(); bind(RK_TBUF, 0, 0); assert(ops_since(0, 'Z') == 1 && ops_since(0, 'K') == 1 && ops_since(0, 'F') == 0);
    //     X8_D24 (DEPTH24 where the device renders to it) the same way; DEPTH24 kept as D32F (a device without X8_D24 attachments) copied as its floats are
    vkimg_t *x24 = image(0x33, 64, 64, VK_IMAGE_VIEW_TYPE_2D); use(x24, NVN_TEXTURE_TARGET_2D); submission(); assert(bind(RK_TBUF, 0, 0) && ops_since(0, 'Z') == 1 && dz_conv == 1 && dz_bytes == 256);
    vkimg_t *f24 = image(0x33, 64, 64, VK_IMAGE_VIEW_TYPE_2D); f24->fmt = VK_FORMAT_D32_SFLOAT; use(f24, NVN_TEXTURE_TARGET_2D); submission();
    assert(bind(RK_TBUF, 0, 0) && ops_since(0, 'Z') == 0 && ops_since(0, 'C') == 1 && last_bview.format == VK_FORMAT_R32_SFLOAT);
    assert(g_tb2d_depth_rows >= 6);
    //     the conversion cannot be had (its pipeline or buffer): the dummy and the reason, tried again at the next read
    dz_refuse = 1; vkimg_t *d24b = image(0x35, 64, 64, VK_IMAGE_VIEW_TYPE_2D); use(d24b, NVN_TEXTURE_TARGET_2D); submission();
    assert(!bind(RK_TBUF, 30, 0) && nred == 1 && strstr(last_log(), "(no row copy of it: its depth could not be made floats (no scratch buffer for it))") && !d24b->tb2d_no);
    dz_refuse = 0; submission(); assert(bind(RK_TBUF, 30, 0) && ops_since(0, 'Z') == 1 && ops_since(0, 'K') == 1);
    //     a combined texture read through its stencil (its registration's mode, its view's) and a mapping on a depth texture keep the dummy; a mapping that moves nothing once the
    //     missing components are filled (R, 0, 0, 1) is taken
    vkimg_t *ds = image(0x35, 8, 8, VK_IMAGE_VIEW_TYPE_2D); int nt2 = ntex;
    use(ds, NVN_TEXTURE_TARGET_2D); cur_tex.stencil = 1; assert(!bind(RK_TBUF, 31, 0) && nred == 2 && strstr(last_log(), "(no row copy of it: it is read through its stencil"));
    use(ds, NVN_TEXTURE_TARGET_2D); has_view = 1; memset(&cur_view, 0, sizeof cur_view); cur_view.set_dsmode = 1; cur_view.dsmode = 1;
    assert(!bind(RK_TBUF, 32, 0) && nred == 3 && strstr(last_log(), "it is read through its stencil")); has_view = 0;
    use(ds, NVN_TEXTURE_TARGET_2D); cur_tex.set_swz = 1; cur_tex.swz = 2 | 2 << 3 | 2 << 6 | 2 << 9; assert(!bind(RK_TBUF, 33, 0) && nred == 4 && strstr(last_log(), "its depth is only on the GPU"));   // (R, R, R, R)
    assert(ntex == nt2);   // (none of them made the image)
    use(ds, NVN_TEXTURE_TARGET_2D); cur_tex.set_swz = 1; cur_tex.swz = 2 | 0 << 3 | 0 << 6 | 1 << 9; assert(bind(RK_TBUF, 33, 0) && ds->tb2d && nred == 4);
    // 16. a colour texture whose channels are mapped (d07ed992f95ff00f's slot 3: a 4x4 RGBA8 one) and that the GPU has not written: its row 0 read on the CPU from its guest storage
    //     with the mapping applied (vk_tex_swz_row0), uploaded over the copy's start through scratch memory behind the same barriers; read again after a CPU-side fill, not at each
    //     present; refused once the GPU writes it
    static uint8_t guest[4096]; nred = 0; submission();
    vkimg_t *sz = image(0x25, 4, 4, VK_IMAGE_VIEW_TYPE_2D); use(sz, NVN_TEXTURE_TARGET_2D); cur_tex.mem = guest; cur_tex.L.size = sizeof guest; cur_tex.set_swz = 1; cur_tex.swz = 4 | 3 << 3 | 2 << 6 | 1 << 9;   // (B, G, R, 1)
    VkBufferView zv = bind(RK_TBUF, 3, 0);
    assert(zv && sz->tb2d && !nred && swz_calls == 1 && swz_vk == VK_FORMAT_R8G8B8A8_UNORM && swz_bpb == 4 && swz_mem == guest && g_num == 0);
    assert(swz_sw[0] == VK_COMPONENT_SWIZZLE_B && swz_sw[1] == VK_COMPONENT_SWIZZLE_G && swz_sw[2] == VK_COMPONENT_SWIZZLE_R && swz_sw[3] == VK_COMPONENT_SWIZZLE_ONE);
    assert(last_bview.format == VK_FORMAT_R8G8B8A8_UNORM && last_bview.buffer == sz->tb2d->buf);
    assert(nev == 4 && ev[0].op == 'B' && ev[1].op == 'F' && ev[2].op == 'B' && ev[3].op == 'K' && kopy_src == SCRATCH_BUF && kopy_dst == sz->tb2d->buf && kopy_r.size == 16 && kopy_r.dstOffset == 0);
    for (int i = 0; i < nev; i++) assert(ev[i].cb == UPLOAD_CB);
    assert(logged("shader ae839f0c53f1f54c binding 2 (slot 3) reads texture id 10670 (nvn format 0x25 target 1 4x4, its channels selected BGR1) as a texel buffer: it reads its row 0 of level 0 read on the CPU from its guest storage with the mapping applied (4 texels, then zeros; vk format 37; read again when its storage is)", NULL));
    submission(); assert(bind(RK_TBUF, 3, 0) == zv && nev == 0 && swz_calls == 1);   // (unchanged: nothing)
    g_tex_frame++; submission(); assert(bind(RK_TBUF, 3, 0) == zv && nev == 0 && swz_calls == 1);   // (the GPU does not write it: nothing at a present)
    sz->cgen++; submission(); assert(bind(RK_TBUF, 3, 0) == zv && swz_calls == 2 && nev == 2 && ev[0].op == 'B' && ev[1].op == 'K');   // (a CPU-side fill: read again over the zeros already there)
    //     a one-component texture under (R, R, R, R): its row in four-component texels of its component type (300 R8 texels, 1200 bytes)
    vkimg_t *r8 = image(0x01, 300, 2, VK_IMAGE_VIEW_TYPE_2D); use(r8, NVN_TEXTURE_TARGET_2D); cur_tex.mem = guest; cur_tex.L.size = sizeof guest; cur_tex.set_swz = 1; cur_tex.swz = 2 | 2 << 3 | 2 << 6 | 2 << 9;
    assert(bind(RK_TBUF, 3, 0) && last_bview.format == VK_FORMAT_R8G8B8A8_UNORM && swz_vk == VK_FORMAT_R8_UNORM && kopy_r.size == 1200 && g_tb2d_swz_rows == 3);
    //     RGBX8 (its alpha read as one) the same way; a mapping that moves nothing once the missing components are filled needs none (R32F under R, 0, 0, 1: the GPU copy)
    vkimg_t *x8b = image(0x6D, 8, 8, VK_IMAGE_VIEW_TYPE_2D); use(x8b, NVN_TEXTURE_TARGET_2D); cur_tex.mem = guest; cur_tex.L.size = sizeof guest; int sc0 = swz_calls;
    assert(bind(RK_TBUF, 3, 0) && swz_calls == sc0 + 1 && swz_sw[3] == VK_COMPONENT_SWIZZLE_ONE && swz_sw[0] == VK_COMPONENT_SWIZZLE_IDENTITY);
    vkimg_t *r32 = image(0x0A, 16, 1, VK_IMAGE_VIEW_TYPE_2D); use(r32, NVN_TEXTURE_TARGET_2D); cur_tex.mem = guest; cur_tex.set_swz = 1; cur_tex.swz = 2 | 0 << 3 | 0 << 6 | 1 << 9; submission(); sc0 = swz_calls;
    assert(bind(RK_TBUF, 3, 0) && swz_calls == sc0 && ops_since(0, 'C') == 1 && last_bview.format == VK_FORMAT_R32_SFLOAT);
    //     what the CPU path does not take is mapped on the GPU from the image instead (case 20): an image the GPU writes (the copy mapped on the CPU so far is filled there from the next
    //     present on, with the same content kind: no zeros again), no guest storage, linear or sparse storage. Still refused: a format whose channels neither maps, storage the CPU
    //     refuses (once)
#define BGR1 (4 | 3 << 3 | 2 << 6 | 1 << 9)
    sz->gpu_w = 1; use(sz, NVN_TEXTURE_TARGET_2D); cur_tex.mem = guest; cur_tex.L.size = sizeof guest; cur_tex.set_swz = 1; cur_tex.swz = BGR1; sc0 = swz_calls; submission();
    assert(bind(RK_TBUF, 34, 0) == zv && !nred && nev == 0);   // (filled in this present already)
    g_tex_frame++; submission(); assert(bind(RK_TBUF, 34, 0) == zv && !nred && nev == 3 && ev[0].op == 'B' && ev[1].op == 'W' && ev[2].op == 'K' && swz_calls == sc0 && sw_img == sz->img);
    assert(kopy_src == SWZ_BUF && kopy_dst == sz->tb2d->buf && kopy_r.srcOffset == SWZ_OFF && kopy_r.size == 16 && sw_codes == (2u | 1u << 4 | 0u << 8 | 5u << 12) && sw_n == 4);
    sz->gpu_w = 0; nt2 = ntex;
    vkimg_t *nomem = image(0x25, 4, 4, VK_IMAGE_VIEW_TYPE_2D); use(nomem, NVN_TEXTURE_TARGET_2D); cur_tex.set_swz = 1; cur_tex.swz = BGR1; submission();
    assert(bind(RK_TBUF, 35, 0) && !nred && nomem->tb2d && ops_since(0, 'W') == 1 && swz_calls == sc0);
    use(nomem, NVN_TEXTURE_TARGET_2D); cur_tex.mem = guest; cur_tex.set_swz = 1; cur_tex.swz = BGR1; cur_tex.d.flags = NVN_TEXTURE_FLAGS_LINEAR; nomem->cgen++; submission();
    assert(bind(RK_TBUF, 36, 0) && !nred && ops_since(0, 'W') == 1 && swz_calls == sc0);   // (its linear copy filled it: mapped again)
    use(nomem, NVN_TEXTURE_TARGET_2D); cur_tex.mem = guest; cur_tex.set_swz = 1; cur_tex.swz = BGR1; sparse_flag = 1; nomem->cgen++; submission();
    assert(bind(RK_TBUF, 37, 0) && !nred && ops_since(0, 'W') == 1 && swz_calls == sc0); sparse_flag = 0;
    assert(ntex == nt2 + 3);   // (the image looked up for each)
    //     RGBA8 sRGB (no texel buffer of it): read and mapped on the CPU into linear halves (RGBA16F; the bytes: tests/test_vk_small_tex.py)
    vkimg_t *bg = image(0x38, 4, 4, VK_IMAGE_VIEW_TYPE_2D); use(bg, NVN_TEXTURE_TARGET_2D); cur_tex.mem = guest; cur_tex.L.size = sizeof guest; cur_tex.set_swz = 1; cur_tex.swz = 2 | 2 << 3 | 2 << 6 | 1 << 9; sc0 = swz_calls;
    assert(bind(RK_TBUF, 38, 0) && !nred && swz_calls == sc0 + 1 && swz_vk == VK_FORMAT_R8G8B8A8_SRGB && last_bview.format == VK_FORMAT_R16G16B16A16_SFLOAT && g_num == 0 && kopy_r.size == 32);
    //     BGRA8 is mapped where its channels sit (B, G, R, A in memory), into RGBA8 texels
    vkimg_t *bgra = image(0x9A, 4, 4, VK_IMAGE_VIEW_TYPE_2D); use(bgra, NVN_TEXTURE_TARGET_2D); cur_tex.mem = guest; cur_tex.L.size = sizeof guest; cur_tex.set_swz = 1; cur_tex.swz = 2 | 2 << 3 | 2 << 6 | 1 << 9;
    assert(bind(RK_TBUF, 38, 0) && !nred && swz_vk == VK_FORMAT_B8G8R8A8_UNORM && last_bview.format == VK_FORMAT_R8G8B8A8_UNORM && bgra->tb2d);
    swz_refuse = 1; vkimg_t *rf = image(0x25, 4, 4, VK_IMAGE_VIEW_TYPE_2D); use(rf, NVN_TEXTURE_TARGET_2D); cur_tex.mem = guest; cur_tex.L.size = sizeof guest; cur_tex.set_swz = 1; cur_tex.swz = BGR1; sc0 = swz_calls;
    assert(!bind(RK_TBUF, 39, 0) && nred == 1 && rf->tb2d_no == 4 && strstr(last_log(), "(no row copy of it: its storage was refused by the deswizzle) (read as nvn format 0x25, its channels selected BGR1)") && swz_calls == sc0 + 1);
    use(rf, NVN_TEXTURE_TARGET_2D); cur_tex.mem = guest; cur_tex.set_swz = 1; cur_tex.swz = BGR1; assert(!bind(RK_TBUF, 39, 0) && swz_calls == sc0 + 1); swz_refuse = 0;   // (refused once)
    //     one image read with and without a mapping in one upload command buffer: the copy holds the last fill for both, a [RED] line once; zeros over it again at each change of kind
    vkimg_t *two = image(0x25, 4, 4, VK_IMAGE_VIEW_TYPE_2D); use(two, NVN_TEXTURE_TARGET_2D); cur_tex.mem = guest; cur_tex.L.size = sizeof guest; submission();
    VkBufferView tv = bind(RK_TBUF, 3, 0); assert(tv && ops_since(0, 'C') == 1 && nred == 1);   // (no mapping: the GPU copy)
    int e0 = nev; cur_tex.set_swz = 1; cur_tex.swz = BGR1; assert(bind(RK_TBUF, 3, 0) == tv && nred == 2 && strstr(last_log(), "is read as a texel buffer with two channel mappings (or with and without one) in one upload command buffer"));
    assert(nev == e0 + 4 && ev[e0].op == 'B' && ev[e0 + 1].op == 'F' && ev[e0 + 2].op == 'B' && ev[e0 + 3].op == 'K');
    submission(); use(two, NVN_TEXTURE_TARGET_2D); cur_tex.mem = guest; assert(bind(RK_TBUF, 3, 0) == tv && nred == 2 && nev == 4 && ev[1].op == 'F' && ev[3].op == 'C');   // (another upload buffer: no line)
    submission(); cur_tex.set_swz = 1; cur_tex.swz = 4 | 3 << 3 | 2 << 6 | 0 << 9; assert(bind(RK_TBUF, 3, 0) == tv && nred == 2 && ops_since(0, 'K') == 1 && swz_sw[3] == VK_COMPONENT_SWIZZLE_ZERO);   // (another mapping: read again)
    //     a view of a wider texel than its copy was made for (an R8 row of 8192 texels, then the same mapped into RGBA8): the copy is made again, larger (the old one through the
    //     deferred frees)
    vkimg_t *r8w = image(0x01, 8192, 1, VK_IMAGE_VIEW_TYPE_2D); use(r8w, NVN_TEXTURE_TARGET_2D); submission(); assert(bind(RK_TBUF, 3, 0) && r8w->tb2d->size == 12288 && last_bview.range == 12288);
    VkBuffer oldb = r8w->tb2d->buf; int fb = nfreed_buf;
    use(r8w, NVN_TEXTURE_TARGET_2D); cur_tex.mem = guest; cur_tex.L.size = sizeof guest; cur_tex.set_swz = 1; cur_tex.swz = 2 | 2 << 3 | 2 << 6 | 2 << 9;
    assert(bind(RK_TBUF, 3, 0) && r8w->tb2d->size == 36864 && last_bview.range == 36864 && last_bview.format == VK_FORMAT_R8G8B8A8_UNORM && nfreed_buf == fb + 1 && freed_buf[fb] == oldb && kopy_r.size == 32768);
    assert(r8w->cp_bytes == 36864);   // (the old copy's memory out of its image's count, the new one's in)
    vkimg_t *rest[] = {u8, s8, u32, rv, line, wide, big, bc, x8, srgb, pk, sten, arr, ms, msi, vol, lay, sw, nob, late, ub, st, off, none, v3, cube, carr, a1,
                       d32, d16, d24, x24, f24, d24b, ds, sz, r8, x8b, r32, nomem, bg, bgra, rf, two, r8w};
    assert(nfreed_sub == nfreed_buf && !nalloc);   // (every copy so far in a block's slot, each given back with its buffer)
    drop_all(rest, (int)(sizeof rest / sizeof *rest)); assert(g_tb2d_live == 0 && g_tb2d_mem == 0 && !g_tb2d_head);
    // 17. eviction: past TB2D_COUNT (256) copies or TB2D_BUDGET (8 MB) of them, the least recently read copy goes, its views then its buffer through the deferred frees (a submission
    //     that read it keeps it), and its image is left without one: a read makes it again. No refusal, no [RED] line
    nred = 0; submission(); uint64_t ev0 = g_tb2d_evicted; int nb0 = nbuf;
    static vkimg_t *lru[257], *wide2[140];
    for (int i = 0; i < 256; i++) { submission(); lru[i] = image(0x25, 4, 4, VK_IMAGE_VIEW_TYPE_2D); use(lru[i], NVN_TEXTURE_TARGET_2D); assert(bind(RK_TBUF, 3, 0) && lru[i]->tb2d && lru[i]->tb2d->size == 8192); }
    assert(g_tb2d_live == 256 && g_tb2d_mem == 256u * 8192 && g_tb2d_evicted == ev0 && nbuf == nb0 + 256 && !nred);
    //     lru[0] read again, the most recent now: nothing made. The 257th takes lru[1]'s room, the least recently read
    use(lru[0], NVN_TEXTURE_TARGET_2D); assert(bind(RK_TBUF, 3, 0) && nbuf == nb0 + 256);
    VkBuffer b1 = lru[1]->tb2d->buf; VkBufferView v1b = lru[1]->tb2d->v[0]; int fv0 = nfreed_buf, fw0 = nfreed_bview;
    lru[256] = image(0x25, 4, 4, VK_IMAGE_VIEW_TYPE_2D); use(lru[256], NVN_TEXTURE_TARGET_2D);
    assert(bind(RK_TBUF, 3, 0) && lru[256]->tb2d && !lru[1]->tb2d && lru[0]->tb2d && lru[2]->tb2d && g_tb2d_live == 256 && g_tb2d_evicted == ev0 + 1 && !nred && !lru[1]->tb2d_no);
    assert(nfreed_buf == fv0 + 1 && freed_buf[fv0] == b1 && nfreed_bview == fw0 + 1 && freed_bview[fw0] == v1b && free_order[nfree_order - 2] == 'V' && free_order[nfree_order - 1] == 'S');
    assert(!lru[1]->cp_bytes && lru[0]->cp_bytes == 8192 && lru[256]->cp_bytes == 8192);   // (its image's count of copies' memory follows the eviction)
    //     lru[1] read again: made again and filled again; lru[2], the least recently read now, goes
    submission(); use(lru[1], NVN_TEXTURE_TARGET_2D); assert(bind(RK_TBUF, 3, 0) && lru[1]->tb2d && !lru[2]->tb2d && ops_since(0, 'C') == 1 && g_tb2d_evicted == ev0 + 2 && g_tb2d_live == 256);
    assert(lru[1]->cp_bytes == 8192 && !lru[2]->cp_bytes);
    //     the byte budget: 64 KB copies (4096 RGBA32F texels) fill 8 MB with 128; the small ones go first (each the least recently read), then the oldest wide ones
    for (int i = 0; i < 140; i++) { submission(); wide2[i] = image(0x2E, 4096, 1, VK_IMAGE_VIEW_TYPE_2D); use(wide2[i], NVN_TEXTURE_TARGET_2D); assert(bind(RK_TBUF, 3, 0) && wide2[i]->tb2d);
        assert(g_tb2d_live <= 256 && g_tb2d_mem <= 8u << 20); }
    assert(g_tb2d_live == 128 && g_tb2d_mem == 128u * 65536 && !wide2[11]->tb2d && wide2[12]->tb2d && wide2[139]->tb2d && !nred);
    for (int i = 0; i < 257; i++) assert(!lru[i]->tb2d);
    //     an image that goes takes its copy out of the list; an evicted one's image goes with none
    drop_all(wide2, 140); drop_all(lru, 257); assert(g_tb2d_live == 0 && g_tb2d_mem == 0 && !g_tb2d_head);
    // 18. memory: the 400 and more copies so far each took a slot of the image blocks (vk_image_memory) and no allocation of its own, and gave it back with its buffer. A device
    //     whose bufferImageGranularity is over 4 KB gives a copy memory of its own (as before), freed with its buffer
    assert(!nalloc && nslot >= 256 + 140 && nfreed_sub == nfreed_buf);
    V.props.limits.bufferImageGranularity = 8192; submission(); int ns0 = nslot, fb2 = nfreed_buf;
    vkimg_t *own = image(0x25, 4, 4, VK_IMAGE_VIEW_TYPE_2D); use(own, NVN_TEXTURE_TARGET_2D);
    assert(bind(RK_TBUF, 3, 0) && own->tb2d && !own->tb2d->sub && nalloc == 1 && nslot == ns0 && bound_mem == own->tb2d->mem && own->tb2d->mem != BLOCK_MEM && !bound_off);
    VkDeviceMemory omem = own->tb2d->mem; img_drop(own); assert(nfreed_buf == fb2 + 1 && freed_mem[fb2] == omem && free_order[nfree_order - 1] == 'U' && nfreed_sub == fb2);
    V.props.limits.bufferImageGranularity = 64;
    // 19. a colour texture with a channel mapping whose content is only the GPU's (RotK8 Remake in battle, build 1.0.1-17: d07ed992f95ff00f's slot 3 over a 1024x1024 RGBA8 texture
    //     with a mapping whose storage the CPU does not read; here one the GPU draws): its row 0 copied as the image holds it and mapped on the GPU (stage_swz: the moves vk_swz_codes gives), copied out over the copy's
    //     start behind the same barriers; no [RED], the line says so
    nred = 0; submission(); int sc1 = swz_calls, w1 = nswz_gpu;
    vkimg_t *gs = image(0x25, 1024, 1024, VK_IMAGE_VIEW_TYPE_2D); gs->gpu_w = 1; use(gs, NVN_TEXTURE_TARGET_2D); cur_tex.set_swz = 1; cur_tex.swz = BGR1;
    VkBufferView gv = bind(RK_TBUF, 3, 0);
    assert(gv && gs->tb2d && !nred && swz_calls == sc1 && nswz_gpu == w1 + 1 && g_num == 0 && last_bview.format == VK_FORMAT_R8G8B8A8_UNORM && last_bview.range == 8192);
    assert(nev == 5 && ev[0].op == 'B' && ev[1].op == 'F' && ev[2].op == 'B' && ev[3].op == 'W' && ev[4].op == 'K');
    for (int i = 0; i < nev; i++) assert(ev[i].cb == UPLOAD_CB);
    assert(sw_img == gs->img && sw_n == 1024 && sw_nc == 4 && sw_cb == 1 && sw_one == 0xff && sw_codes == (2u | 1u << 4 | 0u << 8 | 5u << 12));   // (B, G, R, one)
    assert(kopy_src == SWZ_BUF && kopy_dst == gs->tb2d->buf && kopy_r.srcOffset == SWZ_OFF && kopy_r.dstOffset == 0 && kopy_r.size == 4096);
    assert(logged("shader ae839f0c53f1f54c binding 2 (slot 3) reads texture id 10670 (nvn format 0x25 target 1 1024x1024, its channels selected BGR1) as a texel buffer: it reads its row 0 of level 0 copied from its image and mapped on the GPU with the mapping applied (1024 texels, then zeros; vk format 37; refreshed while the GPU writes it)", NULL));
    assert(gs->cp_bytes == gs->tb2d->bytes);
    //     mapped again once a present while the GPU writes it (no zeros again), not within one; after a CPU-side fill too
    submission(); assert(bind(RK_TBUF, 3, 0) == gv && nev == 0);
    g_tex_frame++; submission(); assert(bind(RK_TBUF, 3, 0) == gv && nev == 3 && ev[0].op == 'B' && ev[1].op == 'W' && ev[2].op == 'K' && nswz_gpu == w1 + 2);
    gs->cgen++; submission(); assert(bind(RK_TBUF, 3, 0) == gv && ops_since(0, 'W') == 1);
    //     another mapping of it in a later upload buffer: mapped again with its moves, over zeros (another kind of content); no line
    submission(); cur_tex.swz = 2 | 2 << 3 | 2 << 6 | 2 << 9; assert(bind(RK_TBUF, 3, 0) == gv && ops_since(0, 'F') == 1 && ops_since(0, 'W') == 1 && sw_codes == 0 && !nred);
    //     integer, 16-bit and 32-bit components and BGRA8 the same way: the view in the four-component format of its component type, its class to the shader variants
    vkimg_t *gu = image(0x27, 8, 8, VK_IMAGE_VIEW_TYPE_2D); gu->gpu_w = 1; use(gu, NVN_TEXTURE_TARGET_2D); cur_tex.set_swz = 1; cur_tex.swz = 2 | 2 << 3 | 2 << 6 | 1 << 9;
    assert(bind(RK_TBUF, 3, 0) && g_num == 1 && last_bview.format == VK_FORMAT_R8G8B8A8_UINT && sw_nc == 4 && sw_cb == 1 && sw_one == 1 && sw_codes == (0u | 0u << 4 | 0u << 8 | 5u << 12));
    vkimg_t *gh = image(0x29, 8, 8, VK_IMAGE_VIEW_TYPE_2D); gh->gpu_w = 1; use(gh, NVN_TEXTURE_TARGET_2D); cur_tex.set_swz = 1; cur_tex.swz = 5 | 4 << 3 | 3 << 6 | 2 << 9;
    assert(bind(RK_TBUF, 3, 0) && g_num == 0 && last_bview.format == VK_FORMAT_R16G16B16A16_SFLOAT && sw_nc == 4 && sw_cb == 2 && sw_one == 0x3c00 && sw_codes == (3u | 2u << 4 | 1u << 8 | 0u << 12) && kopy_r.size == 64);
    vkimg_t *gf = image(0x0A, 16, 1, VK_IMAGE_VIEW_TYPE_1D); gf->gpu_w = 1; use(gf, NVN_TEXTURE_TARGET_1D); cur_tex.set_swz = 1; cur_tex.swz = 2 | 2 << 3 | 2 << 6 | 1 << 9;
    assert(bind(RK_TBUF, 3, 0) && last_bview.format == VK_FORMAT_R32G32B32A32_SFLOAT && sw_nc == 1 && sw_cb == 4 && sw_one == 0x3f800000u && sw_codes == (0u | 0u << 4 | 0u << 8 | 5u << 12) && kopy_r.size == 256);
    vkimg_t *gb = image(0x9A, 4, 4, VK_IMAGE_VIEW_TYPE_2D); gb->gpu_w = 1; use(gb, NVN_TEXTURE_TARGET_2D); cur_tex.set_swz = 1; cur_tex.swz = 2 | 2 << 3 | 2 << 6 | 1 << 9;
    assert(bind(RK_TBUF, 3, 0) && last_bview.format == VK_FORMAT_R8G8B8A8_UNORM && sw_codes == (2u | 2u << 4 | 2u << 8 | 5u << 12));   // (R where BGRA8 keeps it: the third byte)
    //     an sRGB view of an RGBA8 texture the GPU draws (RotK8 Remake's slots 0 and 2, most likely): linear halves through the sRGB table, an RGBA16F view, the row's 8 bytes a texel;
    //     BGRA8 sRGB the same with B, G, R where it keeps them
    vkimg_t *gq = image(0x25, 2048, 1024, VK_IMAGE_VIEW_TYPE_2D); gq->gpu_w = 1; use(gq, NVN_TEXTURE_TARGET_2D); has_view = 1; memset(&cur_view, 0, sizeof cur_view); cur_view.set_format = 1; cur_view.format = 0x38;
    assert(bind(RK_TBUF, 0, 0) && !nred && sw_srgb == 1 && sw_n == 2048 && sw_nc == 4 && sw_cb == 1 && sw_one == 0x3c00 && sw_codes == (0u | 1u << 4 | 2u << 8 | 3u << 12) && g_num == 0);
    assert(last_bview.format == VK_FORMAT_R16G16B16A16_SFLOAT && kopy_r.size == 2048u * 8 && gq->tb2d->size == 20480 && last_bview.range == 20480);
    assert(logged("(nvn format 0x25 target 1 2048x1024, its channels selected RGBA) as a texel buffer: it reads its row 0 of level 0 copied from its image and mapped on the GPU with the mapping applied (2048 texels, then zeros; vk format 97; refreshed while the GPU writes it)", NULL));
    vkimg_t *gq2 = image(0x9A, 4, 4, VK_IMAGE_VIEW_TYPE_2D); gq2->gpu_w = 1; use(gq2, NVN_TEXTURE_TARGET_2D); has_view = 1; cur_view.set_format = 1; cur_view.format = 0x9C; cur_tex.set_swz = 1; cur_tex.swz = BGR1;
    assert(bind(RK_TBUF, 2, 0) && sw_srgb == 1 && sw_codes == (0u | 1u << 4 | 2u << 8 | 5u << 12) && last_bview.format == VK_FORMAT_R16G16B16A16_SFLOAT); has_view = 0;   // (B at byte 0: code 0)
    vkimg_t *g3 = image(0x25, 2, 2, VK_IMAGE_VIEW_TYPE_3D); g3->gpu_w = 1; use(g3, NVN_TEXTURE_TARGET_3D); cur_tex.set_swz = 1; cur_tex.swz = BGR1;
    assert(bind(RK_TBUF, 2, 0) && g3->tb2d && sw_img == g3->img && sw_n == 2 && !nred);   // (a 3D one: its slice 0's row, one region at depth 0, as the GPU copy's)
    //     a texture with no content yet (never prepared): zeros, mapped at the next read once it has some
    vkimg_t *gz = image(0x25, 8, 8, VK_IMAGE_VIEW_TYPE_2D); gz->gpu_w = 1; gz->layout = VK_IMAGE_LAYOUT_UNDEFINED; use(gz, NVN_TEXTURE_TARGET_2D); cur_tex.set_swz = 1; cur_tex.swz = BGR1; submission();
    assert(bind(RK_TBUF, 3, 0) && nev == 2 && ev[0].op == 'B' && ev[1].op == 'F');
    gz->layout = VK_IMAGE_LAYOUT_GENERAL; submission(); assert(bind(RK_TBUF, 3, 0) && ops_since(0, 'W') == 1 && ops_since(0, 'F') == 0);
    //     no scratch buffer for it: the dummy and the reason, tried again at the next read; the pipeline cannot be made: refused once, the reason named
    sw_refuse = 1; vkimg_t *gr = image(0x25, 8, 8, VK_IMAGE_VIEW_TYPE_2D); gr->gpu_w = 1; use(gr, NVN_TEXTURE_TARGET_2D); cur_tex.set_swz = 1; cur_tex.swz = BGR1; submission();
    assert(!bind(RK_TBUF, 40, 0) && nred == 1 && !gr->tb2d_no && strstr(last_log(), "(no row copy of it: its channels are swizzled and its row could not be staged for the mapping on the GPU (no scratch buffer for it))"));
    sw_refuse = 0; submission(); assert(bind(RK_TBUF, 40, 0) && ops_since(0, 'W') == 1);
    sw_bad = 1; vkimg_t *gp = image(0x25, 8, 8, VK_IMAGE_VIEW_TYPE_2D); gp->gpu_w = 1; use(gp, NVN_TEXTURE_TARGET_2D); cur_tex.set_swz = 1; cur_tex.swz = BGR1; int ni = nsw_init;
    assert(!bind(RK_TBUF, 41, 0) && nred == 2 && gp->tb2d_no == 5 && !gp->tb2d && strstr(last_log(), "(no row copy of it: its channels are swizzled and the channel-mapping compute pipeline could not be made (shaders/swzrow.comp))"));
    use(gp, NVN_TEXTURE_TARGET_2D); cur_tex.set_swz = 1; cur_tex.swz = BGR1; assert(!bind(RK_TBUF, 41, 0) && nsw_init == ni + 1); sw_bad = 0;   // (refused once)
    //     an image the GPU writes that cannot be copied from keeps the dummy
    vkimg_t *gc = image(0x25, 8, 8, VK_IMAGE_VIEW_TYPE_2D); gc->gpu_w = 1; gc->usage &= ~VK_IMAGE_USAGE_TRANSFER_SRC_BIT; use(gc, NVN_TEXTURE_TARGET_2D); cur_tex.set_swz = 1; cur_tex.swz = BGR1;
    assert(!bind(RK_TBUF, 42, 0) && nred == 3 && strstr(last_log(), "(no row copy of it: its image cannot be copied from)"));
    vkimg_t *gl[] = {gs, gu, gh, gf, gb, gq, gq2, g3, gz, gr, gp, gc}; drop_all(gl, (int)(sizeof gl / sizeof *gl)); assert(g_tb2d_live == 0 && g_tb2d_mem == 0 && !g_tb2d_head);
    // 20. a block-compressed texture's decoded row read through an sRGB view (RotK8 Remake, build 1.0.1-22: a 4096x2048 BC3 texture, 0x44, under d07ed992f95ff00f's and 93428b7671daeae3's
    //     texel buffer slots through BC3 sRGB views, 0x48): its texels' bytes as sRGB, written as linear halves (vk_swz_texels over RGBA8 sRGB: the sRGB table), an RGBA16F view; its row
    //     of 4096 texels within the buffer (8 bytes each: 8192 at most, the decode asked for that many); no [RED]
    bc_on = 1; nred = 0; submission(); int nb20 = nbc_rows;
    vkimg_t *b3 = image(0x44, 4096, 2048, VK_IMAGE_VIEW_TYPE_2D); use(b3, NVN_TEXTURE_TARGET_2D); cur_tex.mem = guest; cur_tex.L.size = sizeof guest;
    has_view = 1; memset(&cur_view, 0, sizeof cur_view); cur_view.set_format = 1; cur_view.format = 0x48;
    VkBufferView b3v = bind(RK_TBUF, 3, 0);
    assert(b3v && b3->tb2d && !nred && nbc_rows == nb20 + 1 && bc_cap == 8192u * 4 && last_bview.format == VK_FORMAT_R16G16B16A16_SFLOAT && g_num == 0);
    assert(b3->tb2d->size == 36864 && kopy_r.size == 4096u * 8 && kopy_dst == b3->tb2d->buf && kopy_src == SCRATCH_BUF);
    {   // (the bytes uploaded: the decoded row mapped as RGBA8 sRGB, through the production table)
        static uint8_t dec[4096 * 4], lin[4096 * 8]; for (size_t i = 0; i < sizeof dec; i++) dec[i] = (uint8_t)((i * 7 + 3) & 255);
        int id[4] = {0, 0, 0, 0}; assert(vk_swz_texels(VK_FORMAT_R8G8B8A8_SRGB, id, dec, 4096, lin) && !memcmp(scratch_mem, lin, sizeof lin));
        uint16_t lut[512]; vk_srgb_halves(lut); uint16_t h0; memcpy(&h0, scratch_mem, 2); assert(h0 == lut[3] && h0 != 0);   // (texel 0's R: byte 3 decoded)
    }
    assert(logged("reads texture id 10670 (nvn format 0x44 target 1 4096x2048, block-compressed) as a texel buffer: it reads its row 0 of level 0 decoded on the CPU (4096 texels, then zeros; vk format 97)", NULL));
    //     unchanged: nothing; its storage filled again (cgen): decoded again
    submission(); assert(bind(RK_TBUF, 3, 0) == b3v && nev == 0 && nbc_rows == nb20 + 1);
    b3->cgen++; submission(); assert(bind(RK_TBUF, 3, 0) == b3v && nbc_rows == nb20 + 2 && ops_since(0, 'K') == 1);
    //     through its own UNORM format the same texture's row is the decoded bytes as they are (RGBA8, no mapping): the copy's other view, filled again over zeros
    submission(); has_view = 0; assert(bind(RK_TBUF, 3, 0) && last_bview.format == VK_FORMAT_R8G8B8A8_UNORM && kopy_r.size == 4096u * 4 && ops_since(0, 'F') == 1);
    {   static uint8_t dec[4096 * 4]; for (size_t i = 0; i < sizeof dec; i++) dec[i] = (uint8_t)((i * 7 + 3) & 255); assert(!memcmp(scratch_mem, dec, sizeof dec)); }
    //     a mapping over a decoded row, refused before, now applied on the CPU after the decode (B, G, R, one into RGBA8)
    vkimg_t *bm20 = image(0x44, 16, 16, VK_IMAGE_VIEW_TYPE_2D); use(bm20, NVN_TEXTURE_TARGET_2D); cur_tex.mem = guest; cur_tex.L.size = sizeof guest; cur_tex.set_swz = 1; cur_tex.swz = BGR1; submission();
    assert(bind(RK_TBUF, 3, 0) && !nred && last_bview.format == VK_FORMAT_R8G8B8A8_UNORM && kopy_r.size == 64 && scratch_mem[0] == 17 && scratch_mem[1] == 10 && scratch_mem[2] == 3 && scratch_mem[3] == 0xff);
    bc_on = 0; vkimg_t *bl20[] = {b3, bm20}; drop_all(bl20, 2); assert(g_tb2d_live == 0);
    puts("row copies of textures for texel buffer bindings (1D, 2D, 3D, arrays, cubes; depth as floats; channel-mapped on the CPU or the GPU; in slots of the image blocks): made, copied, bound, copied again, freed, refused with a reason");
    return 0;
}
'''


@unittest.skipUnless(shutil.which('cc'), 'host C compiler required')
class TexelBuffer2DCopy(unittest.TestCase):
    def test_texel_buffer_binding_over_2d_texture_reads_its_row_copy(self):
        tex = csrc.read('nxnative/dm/android/gfx_vk_tex.c')
        exe = csrc.unit('nxnative/dm/android/gfx_vk_exec.c')
        header = csrc.read('nxnative/dm/android/gfx_vk.h')
        code = STUBS.replace('@RED_ONCE@', next(line for line in header.splitlines() if line.startswith('#define VKRED_ONCE(')).replace('LOG(', 'capture('))
        code = code.replace('@TB2D_HOW@', next(line for line in header.splitlines() if line.startswith('enum { TB2D_GPU')))
        code = code.replace('@FMT@', csrc.between(header, 'typedef struct { VkFormat vk;', 'const vkfmt_t *vk_fmt', 'gfx_vk.h'))
        code = code.replace('@IMG@', csrc.between(header, 'typedef struct vkimg vkimg_t;', 'vkimg_t *vk_tex(', 'gfx_vk.h'))
        code = code.replace('@BIND@', csrc.between(header, 'enum { RK_SUPPORT', '_Static_assert(sizeof(dmsv_bind)', 'gfx_vk.h'))
        code += csrc.function(tex, 'static unsigned layers_of(', 'gfx_vk_tex.c')
        code += csrc.between(tex, '// -- texel buffer rows: kinds and formats', '// -- end of the texel buffer row kinds and formats --', 'gfx_vk_tex.c')
        code += csrc.between(tex, 'static VkComponentSwizzle swz_comp', '__thread VkFormat vk_view_fmt', 'gfx_vk_tex.c')
        code += csrc.function(tex, 'static void alias_unlink(', 'gfx_vk_tex.c')
        code += csrc.between(tex, '// an image an image keeps of its own', 'static void img_evict(', 'gfx_vk_tex.c')
        code += csrc.between(tex, 'static int tbuf_float_on(void) {', 'VkBufferView vk_tbuf_view_f(const tex_t *t, int storage, int as_float);', 'gfx_vk_tex.c')
        code += csrc.between(tex, '// ---- texel buffer reads of textures ----', '// A depth / stencil image read back by the CPU', 'gfx_vk_tex.c')
        code += csrc.function(exe, 'static int view_num(const tex_t *t, const view_t *v) {', 'gfx_vk_exec.c')
        code += csrc.function(exe, 'static int img_fmt_cls(uint8_t f) {', 'gfx_vk_exec.c')
        code += csrc.function(exe, 'static VkBufferView tbuf_desc_for(', 'gfx_vk_exec.c')
        code += MAIN
        with tempfile.TemporaryDirectory(prefix='nx2a_tbuf2d_') as d:
            src = Path(d) / 'tbuf2d.c'; src.write_text(code, encoding='utf-8'); binary = Path(d) / 'tbuf2d'
            build = subprocess.run(['cc', '-std=gnu11', '-O1', '-g', '-Wall', '-Wextra', '-Werror', '-Wno-missing-field-initializers', '-Wno-unused-function', '-Wno-unused-variable',
                                    '-Wno-unused-but-set-variable', '-Wno-misleading-indentation', '-I', str(ROOT), '-I', str(ROOT / 'nxnative/dm/gfx/nvn/include'),
                                    '-I', str(ROOT / 'nxnative/dm/third_party/vulkan-headers/include'), str(src), '-o', str(binary), '-pthread'], capture_output=True, text=True)
            self.assertEqual(build.returncode, 0, build.stdout + build.stderr)
            r = subprocess.run([str(binary)], capture_output=True, text=True, timeout=60)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)

    def test_memory_readers_follow_no_copy_pointer(self):
        # the [mem] line's readers run on another thread under g_img_mu, while the replay thread makes copies and evicts row copies without it: they read each image's cp_bytes
        # (kept by the copies as they come and go), never a copy through im->as3d, im->shp or im->tb2d
        tex = csrc.read('nxnative/dm/android/gfx_vk_tex.c')
        for head in ('uint64_t vk_tex_drop_idle(uint64_t idle, uint64_t *n_out) {', 'void vk_tex_mem(uint64_t idle, uint64_t *n, uint64_t *bytes, uint64_t *n_idle, uint64_t *idle_bytes) {',
                     'void vk_tex_hist_log(void) {'):
            with self.subTest(reader=head):
                body = csrc.function(tex, head, 'gfx_vk_tex.c')
                self.assertIn('cp_bytes(im)', body)
                for field in ('->as3d', '->shp', '->tb2d'):
                    self.assertNotIn(field, body)
        # each copy adds its memory to its image's count where it is made, and a row copy takes it away where it leaves the list
        self.assertIn('cp_add(c->owner, c->bytes)', csrc.function(tex, 'static void tb2d_link(struct vk_tb2d *c) {', 'gfx_vk_tex.c'))
        self.assertIn('cp_sub(c->owner, c->bytes)', csrc.function(tex, 'static void tb2d_unlink(struct vk_tb2d *c) {', 'gfx_vk_tex.c'))
        self.assertIn('cp_add(im, sh->vk_bytes)', csrc.function(tex, 'static vkimg_t *as3d_get(', 'gfx_vk_tex.c'))
        self.assertIn('cp_add(im, sp->vk_bytes)', csrc.function(tex, 'static vkimg_t *shp_get(', 'gfx_vk_tex.c'))

    def test_stage_set_takes_the_texel_buffer_view_from_tbuf_desc_for(self):
        exe = csrc.unit('nxnative/dm/android/gfx_vk_exec.c')
        stage = csrc.function(exe, 'static VkDescriptorSet stage_set(', 'gfx_vk_exec.c')
        case = csrc.between(stage, '        case RK_TBUF: case RK_TBUF_UBO: case RK_IMG_TBUF: {', '            continue; }', 'gfx_vk_exec.c')
        self.assertIn('bv[nbv] = tbuf_desc_for(st, b, h, &num);', case)
        self.assertIn('if (!bv[nbv]) bv[nbv] = vk_dummy_tbuf(b->kind == RK_IMG_TBUF);', case)
        self.assertIn('g_num_um |= 1ull << i', case)
        # the switch is read once a submission (x_read) and gates the row copy in tbuf_desc_for
        self.assertIn('getenv("DM_VK_TBUF_2D_COPY")', csrc.function(exe, 'static void x_read(void) {', 'gfx_vk_exec.c'))
        self.assertIn('g_tbuf2d_copy', csrc.function(exe, 'static VkBufferView tbuf_desc_for(', 'gfx_vk_exec.c'))


if __name__ == '__main__':
    unittest.main()
