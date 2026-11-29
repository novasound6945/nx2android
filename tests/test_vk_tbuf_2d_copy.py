"""A sampled texel buffer binding over a 1D or 2D texture (gfx_vk_tex.c "texel buffer reads of 1D and 2D textures"): the production tbuf_desc_for, view_num,
img_fmt_cls and vk_tbuf_view_2d with its copy, compiled with Vulkan stubs that record what is made and recorded. The texture's row 0 of level 0 is copied into a
64 KB buffer of its own (zeros past the row) at the first read, in the upload command buffer behind a full barrier, and a texel buffer view in the texture's format is
bound (no dummy, no [RED] line), its class going to the shader variants as for a buffer texture; it is copied again after a fill on the CPU's side (cgen) and, for a
texture the GPU writes, once a present; it goes with the texture's image (img_drop); textures the copy does not take keep the dummy and the [RED] line, which now names
the reason; storage bindings, DM_VK_TBUF_2D_COPY=0 and buffer textures are as before."""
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
#include "nxnative/dm/gfx/nvn/nvn_obj.h"
static char logs[64][768]; static int nlog, nred;   // the replay's log lines (VKLOG, LOG), the [RED] ones counted
static void capture(const char *fmt, ...) { va_list ap; va_start(ap, fmt); char *l = logs[nlog++ % 64]; vsnprintf(l, sizeof logs[0], fmt, ap); va_end(ap); if (strstr(l, "[RED]")) nred++; }
#define VKLOG(...) capture(__VA_ARGS__)
#define LOG(...) capture(__VA_ARGS__)
static const char *last_log(void) { return nlog ? logs[(nlog - 1) % 64] : ""; }
static int logged(const char *a, const char *b) { for (int i = 0; i < nlog && i < 64; i++) if (strstr(logs[i], a) && (!b || strstr(logs[i], b))) return 1; return 0; }
@FMT@
@IMG@
@BIND@
static struct { VkDevice dev; VkPhysicalDevice pd; VkPhysicalDeviceProperties props; } V;
static uint64_t g_tex_frame; static int g_tracing, g_x_tracepass = -1, g_tbuf2d_copy = 1;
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
    fmt(0x41, VK_FORMAT_BC1_RGB_UNORM_BLOCK, 8, 0, 0); FMTS[0x41].bw = FMTS[0x41].bh = 4; FMTS[0x41].compressed = 1;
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
// block-compressed rows decoded on the CPU (vk_tbuf_view_2d's bc branch): not this harness's subject (tests/test_vk_small_tex.py), a block-compressed texture is refused as it was before
static int vk_tex_bc_row_check(const nvn_texdesc *d, VkFormat *vkf, unsigned *bpt, const char **why) { (void)d; (void)vkf; (void)bpt; (void)why; return 0; }   // (refuses with no reason of its own: the "not an uncompressed colour format" line of old)
static int vk_tex_bc_row0(const nvn_texdesc *d, const void *mem, uint64_t size, uint8_t *row, size_t cap, uint32_t *texels, VkFormat *vkf, unsigned *bpt, const char **why) { (void)d; (void)mem; (void)size; (void)row; (void)cap; (void)texels; (void)vkf; (void)bpt; (void)why; assert(!"no BC texture in this harness"); return 0; }
static void *vk_scratch(VkDeviceSize n, VkDeviceSize al, VkBuffer *b, VkDeviceSize *o) { (void)n; (void)al; (void)b; (void)o; assert(!"no BC texture in this harness"); return 0; }
static void vkCmdCopyBuffer(VkCommandBuffer cb, VkBuffer s, VkBuffer d, uint32_t n, const VkBufferCopy *r) { (void)cb; (void)s; (void)d; (void)n; (void)r; assert(!"no BC texture in this harness"); }
static VkBufferImageCopy copy_r; static uint32_t copy_n; static VkImage copy_src; static VkBuffer copy_dst;
static void vkCmdCopyImageToBuffer(VkCommandBuffer cb, VkImage s, VkImageLayout sl, VkBuffer d, uint32_t n, const VkBufferImageCopy *r) {
    assert(sl == VK_IMAGE_LAYOUT_GENERAL && n == 1); note('C', cb, (uint64_t)(uintptr_t)d); copy_src = s; copy_dst = d; copy_n = n; copy_r = *r; }
static uintptr_t handles = 1000; static VkBufferCreateInfo made_bi; static int nbuf, buf_refuse, nbuf_destroyed, nmem_freed; static VkBuffer bound_buf; static VkDeviceMemory bound_mem;
static VkResult vkCreateBuffer(VkDevice d, const VkBufferCreateInfo *ci, const VkAllocationCallbacks *a, VkBuffer *out) {
    (void)d; (void)a; if (buf_refuse) return VK_ERROR_OUT_OF_DEVICE_MEMORY; made_bi = *ci; nbuf++; *out = (VkBuffer)++handles; return VK_SUCCESS; }
static void vkGetBufferMemoryRequirements(VkDevice d, VkBuffer b, VkMemoryRequirements *r) { (void)d; (void)b; *r = (VkMemoryRequirements){made_bi.size, 256, 3}; }
static uint32_t mem_want, mem_avoid;
static uint32_t vk_mem_type(uint32_t bits, VkMemoryPropertyFlags w, VkMemoryPropertyFlags av) { (void)bits; mem_want = w; mem_avoid = av; return 1; }
static VkResult vkAllocateMemory(VkDevice d, const VkMemoryAllocateInfo *ai, const VkAllocationCallbacks *a, VkDeviceMemory *m) { (void)d; (void)a; assert(ai->allocationSize == 65536 && ai->memoryTypeIndex == 1); *m = (VkDeviceMemory)++handles; return VK_SUCCESS; }
static VkResult vkBindBufferMemory(VkDevice d, VkBuffer b, VkDeviceMemory m, VkDeviceSize o) { (void)d; assert(!o); bound_buf = b; bound_mem = m; return VK_SUCCESS; }
static void vkDestroyBuffer(VkDevice d, VkBuffer b, const VkAllocationCallbacks *a) { (void)d; (void)b; (void)a; nbuf_destroyed++; }
static void vkFreeMemory(VkDevice d, VkDeviceMemory m, const VkAllocationCallbacks *a) { (void)d; (void)m; (void)a; nmem_freed++; }
static VkBufferViewCreateInfo last_bview; static int nbview;
static VkResult vkCreateBufferView(VkDevice d, const VkBufferViewCreateInfo *ci, const VkAllocationCallbacks *a, VkBufferView *out) { (void)d; (void)a; last_bview = *ci; nbview++; *out = (VkBufferView)++handles; return VK_SUCCESS; }
static int nfmtq;
static void vkGetPhysicalDeviceFormatProperties(VkPhysicalDevice p, VkFormat f, VkFormatProperties *o) {   // (sRGB: no texel buffers, as on most devices)
    (void)p; nfmtq++; *o = (VkFormatProperties){.bufferFeatures = f == VK_FORMAT_R8G8B8A8_SRGB ? 0 : VK_FORMAT_FEATURE_UNIFORM_TEXEL_BUFFER_BIT}; }
static VkBufferView freed_bview[256]; static int nfreed_bview; static VkBuffer freed_buf[256]; static VkDeviceMemory freed_mem[256]; static int nfreed_buf, nfreed_img;
static char free_order[512]; static int nfree_order;   // V a texel buffer view, U a buffer, in the order they were listed for freeing
static void vk_defer_free_bview(VkBufferView v) { freed_bview[nfreed_bview++] = v; free_order[nfree_order++] = 'V'; }
static void vk_defer_free_buffer(VkBuffer b, VkDeviceMemory m) { freed_buf[nfreed_buf] = b; freed_mem[nfreed_buf++] = m; free_order[nfree_order++] = 'U'; }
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
    im->nvn_format = nvn; im->fmt = FMTS[nvn].vk; im->vtype = vt; im->aspect = FMTS[nvn].depth ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT;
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
static void submission(void) { nev = 0; }
static void drop_all(vkimg_t **v, int n) { for (int i = 0; i < n; i++) img_drop(v[i]); }
int main(void) {
    fmts(); S.sh[0] = (void *)&vs_shader; V.props.limits.maxTexelBufferElements = 1u << 27;
    setenv("DM_VK_TBUF_FLOAT", "1", 1);   // (read once: the float view of 32-bit integer texels, case 6)
    // 1. the neutral 8x8 RGBA8 texture under slot 3, read as a texel buffer: its row 0 is copied into a buffer of its own and an RGBA8 texel buffer view of it is bound
    vkimg_t *a = image(0x25, 8, 8, VK_IMAGE_VIEW_TYPE_2D); use(a, NVN_TEXTURE_TARGET_2D);
    VkBufferView v1 = bind(RK_TBUF, 3, 0);
    assert(v1 && a->tb2d && nbuf == 1 && nbview == 1 && !nred && g_num == 0 && !ntbufv);
    assert(made_bi.size == 65536 && made_bi.usage == (VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT) && made_bi.sharingMode == VK_SHARING_MODE_EXCLUSIVE);
    assert(mem_want == VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT && mem_avoid == VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT && bound_buf == a->tb2d->buf && bound_mem == a->tb2d->mem);
    assert(last_bview.buffer == a->tb2d->buf && last_bview.format == VK_FORMAT_R8G8B8A8_UNORM && last_bview.offset == 0 && last_bview.range == 65536);   // (16384 texels: the row, then zeros)
    // recorded in order in the upload command buffer: a full barrier, zeros over the whole buffer, a barrier, then row 0 of level 0 (8 x 1 texels) at the buffer's start
    assert(nev == 4 && ev[0].op == 'B' && ev[1].op == 'F' && ev[2].op == 'B' && ev[3].op == 'C');
    for (int i = 0; i < nev; i++) assert(ev[i].cb == UPLOAD_CB);
    assert(fill_off == 0 && fill_size == VK_WHOLE_SIZE && fill_data == 0 && ev[1].obj == (uint64_t)(uintptr_t)a->tb2d->buf);
    assert(copy_src == a->img && copy_dst == a->tb2d->buf && copy_r.bufferOffset == 0 && copy_r.bufferRowLength == 0 && copy_r.bufferImageHeight == 0);
    assert(copy_r.imageSubresource.aspectMask == VK_IMAGE_ASPECT_COLOR_BIT && copy_r.imageSubresource.mipLevel == 0 && copy_r.imageSubresource.baseArrayLayer == 0 && copy_r.imageSubresource.layerCount == 1);
    assert(!copy_r.imageOffset.x && !copy_r.imageOffset.y && !copy_r.imageOffset.z && copy_r.imageExtent.width == 8 && copy_r.imageExtent.height == 1 && copy_r.imageExtent.depth == 1);
    assert(g_tb2d_made == 1 && g_tb2d_copies == 1 && g_tb2d_binds == 1 && g_tb2d_live == 1);
    assert(logged("shader ae839f0c53f1f54c binding 2 (slot 3) reads texture id 10670 (nvn format 0x25 target 1 8x8) as a texel buffer: it reads a copy of its row 0 of level 0 (8 texels, then zeros; a float view; 1 copies made)", NULL));
    assert(strstr(last_log(), "texel buffer bindings over 1D and 2D textures: 1 reads of their row copies, 1 copies made, 1 copies into them recorded"));
    // 2. bound again, the texture unchanged: the same view, nothing recorded or made (the count line at 2, then at 4)
    submission(); assert(bind(RK_TBUF, 3, 0) == v1 && nev == 0 && nbuf == 1 && nbview == 1 && strstr(last_log(), "2 reads"));
    int nl = nlog; assert(bind(RK_TBUF, 3, 0) == v1 && nlog == nl);   // (3: no line)
    // 3. the texture uploaded again (pkg_upload_: cgen): its row copied again over the same buffer behind a barrier, no fill, the view kept
    a->cgen++; submission(); assert(bind(RK_TBUF, 3, 0) == v1 && nev == 2 && ev[0].op == 'B' && ev[1].op == 'C' && copy_dst == a->tb2d->buf && nbuf == 1 && g_tb2d_copies == 2);
    // 4. a texture the GPU writes (gpu_w, no generation): copied again once a present while it is read so
    a->gpu_w = 1; submission(); bind(RK_TBUF, 3, 0); assert(ops_since(0, 'C') == 0);   // (copied in this present already)
    g_tex_frame++; submission(); bind(RK_TBUF, 3, 0); assert(ops_since(0, 'C') == 1 && g_tb2d_copies == 3);
    submission(); bind(RK_TBUF, 3, 0); assert(ops_since(0, 'C') == 0 && g_tb2d_copies == 3);
    // 5. the texture's image goes (an eviction, its pool's end, the idle trim: img_drop): the copy's view, then its buffer and memory, once the GPU is past the submission
    VkBuffer abuf = a->tb2d->buf; VkDeviceMemory amem = a->tb2d->mem;
    img_drop(a);
    assert(nfreed_bview == 1 && freed_bview[0] == v1 && nfreed_buf == 1 && freed_buf[0] == abuf && freed_mem[0] == amem && g_tb2d_live == 0 && nfreed_img == 1);
    assert(nfree_order == 2 && free_order[0] == 'V' && free_order[1] == 'U');   // (the view before its buffer)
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
    cur_view.format = 0x29; assert(!bind(RK_TBUF, 5, 0) && nred == 2 && strstr(last_log(), "(no row copy of it: its format is not an uncompressed colour format of its image's texel size)")); has_view = 0;
    // 7. a 1D texture: its texels, the same way
    vkimg_t *line = image(0x01, 300, 1, VK_IMAGE_VIEW_TYPE_1D); use(line, NVN_TEXTURE_TARGET_1D); submission();
    assert(bind(RK_TBUF, 3, 0) && last_bview.format == VK_FORMAT_R8_UNORM && last_bview.range == 65536 && copy_src == line->img && copy_r.imageExtent.width == 300 && copy_r.imageExtent.height == 1);
    //    the row's texels from a wider format: the view's range a whole number of them (4096 RGBA32F texels)
    vkimg_t *wide = image(0x2E, 4096, 2, VK_IMAGE_VIEW_TYPE_2D); use(wide, NVN_TEXTURE_TARGET_2D); assert(bind(RK_TBUF, 3, 0) && last_bview.range == 65536 && copy_r.imageExtent.width == 4096);
    // 8. what the copy does not take: the dummy (VK_NULL_HANDLE here) and the [RED] line as before, which names the reason (once a shader and slot, as before)
    nred = 0; int c = nbuf;
    vkimg_t *big = image(0x2E, 4097, 1, VK_IMAGE_VIEW_TYPE_2D); use(big, NVN_TEXTURE_TARGET_2D);
    assert(!bind(RK_TBUF, 6, 0) && big->tb2d_no == 1 && nbuf == c && nred == 1);
    assert(strstr(last_log(), "[RED] [vk] shader ae839f0c53f1f54c reads texture slot 6 as a texel buffer (the answer table says buffer) but a texture of target 1 (nvn format 0x2e, 4097x1) is bound there: it reads zeros (no row copy of it: its row is over 64 KB)"));
    nl = nlog; assert(!bind(RK_TBUF, 6, 0) && nlog == nl && nred == 1);   // (refused once; the line once a shader and slot)
    vkimg_t *bc = image(0x41, 64, 64, VK_IMAGE_VIEW_TYPE_2D); use(bc, NVN_TEXTURE_TARGET_2D); assert(!bind(RK_TBUF, 7, 0) && nred == 2 && strstr(last_log(), "its format is not an uncompressed colour format"));
    vkimg_t *x8 = image(0x6D, 8, 8, VK_IMAGE_VIEW_TYPE_2D); use(x8, NVN_TEXTURE_TARGET_2D); assert(!bind(RK_TBUF, 8, 0) && nred == 3 && strstr(last_log(), "its channels are swizzled"));
    vkimg_t *srgb = image(0x38, 8, 8, VK_IMAGE_VIEW_TYPE_2D); use(srgb, NVN_TEXTURE_TARGET_2D); assert(!bind(RK_TBUF, 9, 0) && !srgb->tb2d && nbuf == c && nred == 4 && strstr(last_log(), "the device has no texel buffer of its format"));
    vkimg_t *dep = image(0x34, 8, 8, VK_IMAGE_VIEW_TYPE_2D); use(dep, NVN_TEXTURE_TARGET_2D); assert(!bind(RK_TBUF, 10, 0) && nred == 5 && strstr(last_log(), "its format is not an uncompressed colour format"));
    //    the registration says so (more layers, multisample, 3D): no image is made or uploaded for the binding (vk_tex); the image says so (two layers behind a 2D-array
    //    registration of depth 1): refused after it
    int nt = ntex;
    vkimg_t *ms = image(0x25, 8, 8, VK_IMAGE_VIEW_TYPE_2D); ms->samples = 4; use(ms, NVN_TEXTURE_TARGET_2D_MULTISAMPLE); cur_tex.d.samples = 4; assert(!bind(RK_TBUF, 12, 0) && nred == 6 && strstr(last_log(), "of one layer and one sample"));
    vkimg_t *vol = image(0x25, 8, 8, VK_IMAGE_VIEW_TYPE_3D); vol->d = 4; use(vol, NVN_TEXTURE_TARGET_3D); assert(!bind(RK_TBUF, 13, 0) && nred == 7 && !vol->tb2d);
    vkimg_t *lay = image(0x25, 8, 8, VK_IMAGE_VIEW_TYPE_2D_ARRAY); lay->layers = 6; use(lay, NVN_TEXTURE_TARGET_2D_ARRAY); cur_tex.d.depth = 6; assert(!bind(RK_TBUF, 25, 0) && nred == 8);
    assert(ntex == nt);   // (and bc, x8, srgb's formats above: none either)
    vkimg_t *arr = image(0x25, 8, 8, VK_IMAGE_VIEW_TYPE_2D_ARRAY); arr->layers = 2; use(arr, NVN_TEXTURE_TARGET_2D_ARRAY); assert(!bind(RK_TBUF, 11, 0) && nred == 9 && strstr(last_log(), "of one layer and one sample") && ntex == nt + 1);
    //    an identity swizzle set on the texture moves no channel: taken
    vkimg_t *sw = image(0x25, 8, 8, VK_IMAGE_VIEW_TYPE_2D); use(sw, NVN_TEXTURE_TARGET_2D); cur_tex.set_swz = 1; cur_tex.swz = 2 | 3 << 3 | 4 << 6 | 5 << 9; assert(bind(RK_TBUF, 14, 0) && sw->tb2d);
    cur_tex.swz = 4 | 3 << 3 | 2 << 6 | 5 << 9; assert(!bind(RK_TBUF, 15, 0) && nred == 10 && strstr(last_log(), "its channels are swizzled"));   // (BGRA: refused)
    //    the buffer cannot be made: refused once, not tried at every read
    buf_refuse = 1; vkimg_t *nob = image(0x25, 8, 8, VK_IMAGE_VIEW_TYPE_2D); use(nob, NVN_TEXTURE_TARGET_2D); assert(!bind(RK_TBUF, 16, 0) && nob->tb2d_no == 2 && strstr(last_log(), "its buffer could not be made"));
    buf_refuse = 0; assert(!bind(RK_TBUF, 16, 0) && nbuf == c + 1);   // (c + 1: sw's copy)
    // 9. at most 64 copies alive: the 65th waits for one to go (not refused for good)
    vkimg_t *many[64]; int live0 = (int)g_tb2d_live, nm = 64 - live0;
    for (int i = 0; i < nm; i++) { many[i] = image(0x25, 4, 4, VK_IMAGE_VIEW_TYPE_2D); use(many[i], NVN_TEXTURE_TARGET_2D); assert(bind(RK_TBUF, 3, 0)); }
    assert(g_tb2d_live == 64);
    vkimg_t *over = image(0x25, 4, 4, VK_IMAGE_VIEW_TYPE_2D); use(over, NVN_TEXTURE_TARGET_2D); assert(!bind(RK_TBUF, 17, 0) && !over->tb2d && !over->tb2d_no && strstr(last_log(), "64 copies are alive already"));
    img_drop(many[0]); use(over, NVN_TEXTURE_TARGET_2D); assert(bind(RK_TBUF, 17, 0) && over->tb2d && g_tb2d_live == 64);
    drop_all(many + 1, nm - 1); assert(g_tb2d_live == (uint64_t)live0 + 1);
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
    vkimg_t *rest[] = {u8, s8, u32, rv, line, wide, big, bc, x8, srgb, dep, arr, ms, vol, lay, sw, nob, over, late, ub, st, off, none};
    drop_all(rest, (int)(sizeof rest / sizeof *rest)); assert(g_tb2d_live == 0);
    puts("row copies of 1D and 2D textures for texel buffer bindings: made, copied, bound, copied again, freed, refused with a reason");
    return 0;
}
'''


@unittest.skipUnless(shutil.which('cc'), 'host C compiler required')
class TexelBuffer2DCopy(unittest.TestCase):
    def test_texel_buffer_binding_over_2d_texture_reads_its_row_copy(self):
        tex = csrc.read('nxnative/dm/android/gfx_vk_tex.c')
        exe = csrc.unit('nxnative/dm/android/gfx_vk_exec.c')
        header = csrc.read('nxnative/dm/android/gfx_vk.h')
        code = STUBS.replace('@FMT@', csrc.between(header, 'typedef struct { VkFormat vk;', 'const vkfmt_t *vk_fmt', 'gfx_vk.h'))
        code = code.replace('@IMG@', csrc.between(header, 'typedef struct vkimg vkimg_t;', 'vkimg_t *vk_tex(', 'gfx_vk.h'))
        code = code.replace('@BIND@', csrc.between(header, 'enum { RK_SUPPORT', '_Static_assert(sizeof(dmsv_bind)', 'gfx_vk.h'))
        code += csrc.function(tex, 'static unsigned layers_of(', 'gfx_vk_tex.c')
        code += csrc.between(tex, 'static VkComponentSwizzle swz_comp', '__thread VkFormat vk_view_fmt', 'gfx_vk_tex.c')
        code += csrc.function(tex, 'static void alias_unlink(', 'gfx_vk_tex.c')
        code += csrc.between(tex, '// an image an image keeps of its own', 'static void img_evict(', 'gfx_vk_tex.c')
        code += csrc.between(tex, 'static int tbuf_float_on(void) {', 'VkBufferView vk_tbuf_view_f(const tex_t *t, int storage, int as_float);', 'gfx_vk_tex.c')
        code += csrc.between(tex, '// ---- texel buffer reads of 1D and 2D textures ----', '// A depth / stencil image read back by the CPU', 'gfx_vk_tex.c')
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
