"""A sampled binding that declares a 3D image over a 2D texture or a 2D array (gfx_vk_tex.c "3D reads of 2D textures"): the production tex_desc_for, view_misfit and
tex_view, compiled with Vulkan stubs that record what is made and recorded. The texture's 3D copy of depth 1 is made at the first read and copied in the upload
command buffer after a full barrier, its 3D view is bound (no typed dummy, no [RED] line); it is copied again after a fill on the CPU's side (cgen) and, for a
texture the GPU writes, once a present; it goes with the texture's image (img_drop). A 2D array (Romance of the Three Kingdoms 8 Remake's 1280x720 RGBA8 render
target of 5 layers under its grading pass's sampler3D) gives the layer its view starts at, copied again for a view of another layer ([RED] when two layers meet in
one upload command buffer). A layer over the 12 MB cap, one the device has no 3D image for, and the kinds the copy does not take (multisampled, cube, storage
bindings) keep the dummy and the [RED] line as before, which names the reason. A depth texture (the same game's 1024x1024 DEPTH16 shadow map under vertex shader
d07ed992f95ff00f's sampler3D) takes a copy in a colour format of its depth (R16_UNORM, R32_SFLOAT; D24 through the GPU conversion), filled image (depth aspect) → buffer →
colour 3D image and bound as such, so a sample reads (d, 0, 0, 1); a stencil read keeps the dummy."""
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
#include "nxnative/dm/gfx/nvn/nvn_hmap.h"
static char logs[64][768]; static int nlog, nred;   // the replay's log lines (VKLOG), the [RED] ones counted
static void capture(const char *fmt, ...) { va_list ap; va_start(ap, fmt); char *l = logs[nlog++ % 64]; vsnprintf(l, sizeof logs[0], fmt, ap); va_end(ap); if (strstr(l, "[RED]")) nred++; }
#define VKLOG(...) capture(__VA_ARGS__)
#define LOG(...) capture(__VA_ARGS__)
#define VKCHK(x) assert((x) == VK_SUCCESS)
static const char *last_log(void) { return nlog ? logs[(nlog - 1) % 64] : ""; }
@RED_ONCE@
@FMT@
@IMG@
@BIND@
@DUMMY@
static struct { VkDevice dev; VkPhysicalDevice pd; VkPhysicalDeviceProperties props; } V;   // (props.limits.maxImageDimension3D: 2048, an Adreno 740's under Turnip)
static uint64_t g_wseq, g_set_epoch = 1, g_x_logfs, g_tex_frame, g_up_gen = 1;
uint64_t g_tex_gen = 1;
static int g_var_now, g_tracing, g_tex3d_copy = 1, g_tex_shape_copy = 1;
static struct { struct { uint64_t key; } *sh[6]; } S;
static struct { uint64_t key; } vs_shader = {0xae839f0c53f1f54cull};
static const vkfmt_t RGBA8 = {.vk = VK_FORMAT_R8G8B8A8_UNORM, .kind = 1, .bpb = 4, .bw = 1, .bh = 1};
static const vkfmt_t D16F = {.vk = VK_FORMAT_D16_UNORM, .kind = 1, .bpb = 2, .bw = 1, .bh = 1, .depth = 1}, D32F = {.vk = VK_FORMAT_D32_SFLOAT, .kind = 1, .bpb = 4, .bw = 1, .bh = 1, .depth = 1};
static const vkfmt_t D24S8F = {.vk = VK_FORMAT_D24_UNORM_S8_UINT, .kind = 1, .bpb = 4, .bw = 1, .bh = 1, .depth = 1, .stencil = 1}, S8F = {.vk = VK_FORMAT_S8_UINT, .kind = 1, .bpb = 1, .bw = 1, .bh = 1, .stencil = 1, .is_int = 1};
static const vkfmt_t R16F_ = {.vk = VK_FORMAT_R16_UNORM, .kind = 1, .bpb = 2, .bw = 1, .bh = 1}, R32F_ = {.vk = VK_FORMAT_R32_SFLOAT, .kind = 1, .bpb = 4, .bw = 1, .bh = 1};
static const vkfmt_t BC7F = {.vk = VK_FORMAT_BC7_UNORM_BLOCK, .kind = 1, .bpb = 16, .bw = 4, .bh = 4, .compressed = 1};
static const vkfmt_t RGBA8UI = {.vk = VK_FORMAT_R8G8B8A8_UINT, .kind = 1, .bpb = 4, .bw = 1, .bh = 1, .is_int = 1};
static const vkfmt_t BC3F = {.vk = VK_FORMAT_BC3_UNORM_BLOCK, .kind = 1, .bpb = 16, .bw = 4, .bh = 4, .compressed = 1};   // (RGBA DXT5: nvn 0x44)
static const vkfmt_t BC1DEC = {.vk = VK_FORMAT_R8G8B8A8_UNORM, .kind = 1, .bpb = 8, .bw = 4, .bh = 4, .dec = 1, .dbpp = 4};   // (BC1 decoded on the CPU at its upload: its image holds texels)
static const vkfmt_t *vk_fmt(int f) {   // (gfx_vk_tex.c's table, for the formats this harness binds)
    switch (f) { case 0x31: return &S8F; case 0x32: return &D16F; case 0x34: return &D32F; case 0x35: return &D24S8F; case 0x06: return &R16F_; case 0x0A: return &R32F_; case 0x4d: return &BC7F; case 0x44: return &BC3F; case 0x27: return &RGBA8UI; case 0x42: return &BC1DEC; default: return &RGBA8; } }
static VkFormat vk_int_fmt(uint32_t bytes, int sint) { (void)bytes; (void)sint; return VK_FORMAT_UNDEFINED; }
// the texture being bound: its registration and the image vk_tex finds for it
static tex_t cur_tex; static vkimg_t *cur_im; static int sub_open = 1; static const view_t *cur_view;   // (cur_view: the registration's texture view, NULL none)
static vkimg_t *vk_tex(const tex_t *t) { (void)t; return cur_im; }
static vkimg_t *vk_tex_by_id(int tid, const view_t **v, const tex_t **t) { (void)tid; *v = cur_view; *t = &cur_tex; return (vkimg_t *)1; }
static vkimg_t *img_new(const tex_t *t, const vkfmt_t *f) { (void)t; (void)f; assert(!"a block-compressed stand-in is no part of this harness"); return NULL; }
static void alias_check(vkimg_t *im) { (void)im; }
static void vk_watch(const vkimg_t *im, const char *s) { (void)im; (void)s; }
void vk_texdump_note(vkimg_t *im) { (void)im; }
static void vk_lrz_forget(vkimg_t *im) { (void)im; }
static void nvn_dirty_release(const void *m, size_t n) { (void)m; (void)n; }
static uint64_t g_img_n = 100, g_img_bytes = 1 << 30;
static uint64_t mtl_last_fence(void) { return 7; }
static VkSampler samp_for(int st, const dmsv_bind *b, uint64_t h, int n) { (void)st; (void)b; (void)h; (void)n; return (VkSampler)(uintptr_t)99; }
static int samp_id(int st, const dmsv_bind *b, uint64_t h, uint64_t *seq) { (void)st; (void)b; *seq = 0; return (int)(h >> 20); }
void vk_samp_describe_at(int sid, uint64_t seq, char *out, size_t n) { (void)seq; snprintf(out, n, "sampler %d: wrap 1 1 4", sid); }
static int vk_sub_open(void) { return sub_open; }
// what is recorded, in order: B a full barrier, P an image prepared, C a copy (cb: which command buffer)
#define UPLOAD_CB ((VkCommandBuffer)(uintptr_t)0x55)
static struct { char op; VkCommandBuffer cb; VkImage img; } ev[256]; static int nev;
static void note(char op, VkCommandBuffer cb, VkImage img) { assert(nev < 256); ev[nev].op = op; ev[nev].cb = cb; ev[nev].img = img; nev++; }
static VkCommandBuffer vk_upload_cmd(void) { assert(sub_open); return UPLOAD_CB; }
static void vk_img_barrier_all(VkCommandBuffer cb) { note('B', cb, VK_NULL_HANDLE); }
static void vk_tex_prepare(VkCommandBuffer cb, vkimg_t *im) { if (im->layout == VK_IMAGE_LAYOUT_GENERAL) return; note('P', cb, im->img); im->layout = VK_IMAGE_LAYOUT_GENERAL; im->cgen++; }
static VkImageCopy copy_r[96]; static uint32_t copy_n; static VkImage copy_src, copy_dst;
static void vkCmdCopyImage(VkCommandBuffer cb, VkImage s, VkImageLayout sl, VkImage d, VkImageLayout dl, uint32_t n, const VkImageCopy *r) {
    assert(sl == VK_IMAGE_LAYOUT_GENERAL && dl == VK_IMAGE_LAYOUT_GENERAL && n <= 96); note('C', cb, d); copy_src = s; copy_dst = d; copy_n = n; memcpy(copy_r, r, n * sizeof *r); }
static int fmt_refuse, nquery; static VkImageType query_type; static VkFormat query_fmt, refuse_fmt;   // (refuse_fmt: one format the device has no image of)
static VkResult vkGetPhysicalDeviceImageFormatProperties(VkPhysicalDevice pd, VkFormat f, VkImageType ty, VkImageTiling ti, VkImageUsageFlags u, VkImageCreateFlags fl, VkImageFormatProperties *o) {
    (void)pd; (void)ti; (void)u; (void)fl; nquery++; query_type = ty; query_fmt = f; if (fmt_refuse || (refuse_fmt && f == refuse_fmt && ty == VK_IMAGE_TYPE_3D)) return VK_ERROR_FORMAT_NOT_SUPPORTED;
    *o = (VkImageFormatProperties){{2048, 2048, 2048}, 12, 2048, VK_SAMPLE_COUNT_1_BIT, 1ull << 31}; return VK_SUCCESS; }
static VkImageCreateInfo made_ci; static VkFormat made_list[4]; static uint32_t made_nlist; static int ncreate, ndestroy; static uintptr_t handles = 1000;
static VkResult vkCreateImage(VkDevice d, const VkImageCreateInfo *ci, const VkAllocationCallbacks *a, VkImage *out) {
    (void)d; (void)a; made_ci = *ci; made_nlist = 0; ncreate++;
    if (ci->pNext) { const VkImageFormatListCreateInfo *l = ci->pNext; assert(l->sType == VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO); made_nlist = l->viewFormatCount; memcpy(made_list, l->pViewFormats, l->viewFormatCount * sizeof *made_list); }
    *out = (VkImage)++handles; return VK_SUCCESS; }
static void vkDestroyImage(VkDevice d, VkImage i, const VkAllocationCallbacks *a) { (void)d; (void)i; (void)a; ndestroy++; }
static void vkGetImageMemoryRequirements(VkDevice d, VkImage i, VkMemoryRequirements *r) { (void)d; (void)i; *r = (VkMemoryRequirements){(VkDeviceSize)made_ci.extent.width * made_ci.extent.height * 4, 256, 1}; }
static uint32_t vk_mem_type(uint32_t bits, VkMemoryPropertyFlags w, VkMemoryPropertyFlags av) { (void)bits; (void)w; (void)av; return 0; }
static VkDeviceMemory vk_image_memory(const VkMemoryRequirements *r, uint32_t ty, VkDeviceSize *off, void **sub) { (void)r; (void)ty; *off = 0; *sub = NULL; return (VkDeviceMemory)(uintptr_t)7; }
static VkResult vkBindImageMemory(VkDevice d, VkImage i, VkDeviceMemory m, VkDeviceSize o) { (void)d; (void)i; (void)m; (void)o; return VK_SUCCESS; }
static VkImage freed_img[64]; static int nfreed_img; static VkImageView freed_view[64]; static int nfreed_view;
static void vk_defer_free_image(VkImage i, VkDeviceMemory m) { (void)m; freed_img[nfreed_img++] = i; }
static void vk_defer_free_image_sub(VkImage i, void *sub) { (void)sub; freed_img[nfreed_img++] = i; }
static void vk_defer_free_view(VkImageView v) { freed_view[nfreed_view++] = v; }
static void vk_defer_free_bview(VkBufferView v) { (void)v; assert(!"no texel buffer row copy in this harness (img_drop: tb2d_drop)"); }
static void vk_defer_free_buffer(VkBuffer b, VkDeviceMemory m) { (void)b; (void)m; assert(!"no texel buffer row copy in this harness (img_drop: tb2d_drop)"); }
static void vk_defer_free_buffer_sub(VkBuffer b, void *sub) { (void)b; (void)sub; assert(!"no texel buffer row copy in this harness (img_drop: tb2d_drop)"); }
static void vkGetPhysicalDeviceFormatProperties(VkPhysicalDevice p, VkFormat f, VkFormatProperties *o) { (void)p; (void)f; *o = (VkFormatProperties){.optimalTilingFeatures = VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT}; }
static VkImageViewCreateInfo last_view; static int nview;
static VkResult vkCreateImageView(VkDevice d, const VkImageViewCreateInfo *ci, const VkAllocationCallbacks *a, VkImageView *out) {
    (void)d; (void)a; last_view = *ci; nview++;
    if (ci->pNext) { const VkImageViewUsageCreateInfo *u = ci->pNext; assert(!(u->usage & VK_IMAGE_USAGE_STORAGE_BIT) || ci->viewType != VK_IMAGE_VIEW_TYPE_3D); }   // (a 3D copy has no storage usage)
    *out = (VkImageView)++handles; return VK_SUCCESS; }
static VkImageView dummy_last; static int ndummy, dummy_dim, dummy_storage;
static VkImageView vk_dummy_view(int dim, int arr, int ms, int storage, int kind) { (void)arr; (void)ms; (void)kind; ndummy++; dummy_dim = dim; dummy_storage = storage; return dummy_last = (VkImageView)(uintptr_t)(50 + dim + 10 * storage); }
VkImageView vk_tex_view_as(const tex_t *t, const view_t *vw, int dim, int arrayed, int as_attachment, vkimg_t **img_out, VkFormat vfmt);
// image regions staged through the scratch buffer, a depth texture's levels made floats there (gfx_vk_tex.c "depth texels as floats": dzf_init, stage_image, its GPU pass): Z, what it
// was given; its buffer, or none (dz_refuse)
#define DZ_BUF ((VkBuffer)(uintptr_t)0x5c)
static int dzf_bad, dz_refuse, dz_conv; static uint32_t dz_n; static VkDeviceSize dz_bytes; static VkBufferImageCopy dz_r[32]; static VkImage dz_img;
static int dzf_init(void) { return !dzf_bad; }
// a level read and halved on the CPU from guest storage (gfx_vk_tex.c vk_tex_down_level, with its own tests in tests/test_vk_small_tex.py): what it was asked, a level of the size it
// gives (0x3c bytes), or none (down_refuse)
static int ndown, down_refuse; static unsigned down_level, down_layer, down_steps, down_fmt; static VkFormat down_vk;
int vk_tex_down_kind(VkFormat vk, unsigned *n, unsigned *cb);
static int vk_tex_down_level(const nvn_texdesc *d, const void *mem, uint64_t size, unsigned level, unsigned layer, VkFormat vk, uint32_t steps, uint8_t **out, uint32_t *ow, uint32_t *oh, const char **why) {
    (void)size; (void)why; ndown++; down_level = level; down_layer = layer; down_steps = steps; down_vk = vk; down_fmt = (unsigned)d->format; assert(mem);
    if (down_refuse) return 0;
    unsigned n, cb; assert(vk_tex_down_kind(vk, &n, &cb));
    uint32_t w = d->width >> level ? d->width >> level : 1, h = d->target == 0 || d->target == 3 ? 1 : d->height >> level ? d->height >> level : 1;
    for (uint32_t i = 0; i < steps; i++) { w = w > 1 ? w / 2 : 1; h = h > 1 ? h / 2 : 1; }
    *out = malloc((size_t)w * h * n * cb); assert(*out); memset(*out, 0x3c, (size_t)w * h * n * cb); *ow = w; *oh = h; return 1; }
static VkBuffer stage_image(VkCommandBuffer cb, const vkimg_t *im, const VkBufferImageCopy *r, uint32_t n, VkDeviceSize bytes, int conv) {
    assert(n <= 32); note('Z', cb, im->img); dz_img = im->img; dz_n = n; memcpy(dz_r, r, n * sizeof *r); dz_bytes = bytes; dz_conv = conv; return dz_refuse ? VK_NULL_HANDLE : DZ_BUF; }
// U: a copy from a buffer into an image
static VkBufferImageCopy up_r[32]; static uint32_t up_n; static VkBuffer up_src; static VkImage up_dst;
// blocks decoded on the CPU into a decoded 3D copy (gfx_vk_tex.c bc_target, bc_decode, nvn_deswizzle: the real ones are tests/test_vk_small_tex.py's and test_bc_decode.py's subject):
// what they were given. The scratch memory of the submission (vk_scratch), and textures of a sparse pool (sparse_tex)
static int ndes, ndec, des_fail, sparse_flag; static size_t des_pitch[16]; static unsigned des_level[16]; static uint32_t dec_w[16], dec_h[16];
static void bc_target(vkfmt_t *o) { o->vk = VK_FORMAT_R8G8B8A8_UNORM; o->dbpp = 4; o->dec = 11; o->compressed = 0; }
static void bc_decode(const vkfmt_t *f, const uint8_t *src, size_t pitch, uint32_t w, uint32_t h, uint32_t z, uint8_t *dst) {
    (void)src; (void)pitch; assert(z == 1 && f->dec == 11); if (ndec < 16) { dec_w[ndec] = w; dec_h[ndec] = h; } ndec++; memset(dst, 0x5a, (size_t)w * h * 4); }
static int nvn_deswizzle(const nvn_texdesc *d, unsigned level, unsigned layer, const void *src, void *dst, size_t pitch) { (void)d; (void)layer; (void)src; (void)dst; if (ndes < 16) { des_pitch[ndes] = pitch; des_level[ndes] = level; } ndes++; return des_fail; }
static int sparse_tex(const tex_t *t) { (void)t; return sparse_flag; }
#define SCRATCH_BUF ((VkBuffer)(uintptr_t)0x5d)
static uint8_t scratch_mem[1 << 24];   // (a decoded 2048x1024 level: 8 MB)
static void *vk_scratch(VkDeviceSize n, VkDeviceSize al, VkBuffer *b, VkDeviceSize *o) { (void)al; assert(n <= sizeof scratch_mem); *b = SCRATCH_BUF; *o = 0; return scratch_mem; }
static void vkCmdCopyBufferToImage(VkCommandBuffer cb, VkBuffer s, VkImage d, VkImageLayout l, uint32_t n, const VkBufferImageCopy *r) {
    assert(l == VK_IMAGE_LAYOUT_GENERAL && n <= 32); note('U', cb, d); up_src = s; up_dst = d; up_n = n; memcpy(up_r, r, n * sizeof *r); }
// a colour texture of one value under a depth comparison (tex_desc_for's substitute): not this harness's subject, tests/test_vk_small_tex.py
static int vk_tex_one_value(const tex_t *t, const vkimg_t *im, float *out) { (void)t; (void)im; (void)out; return 0; }
static VkImageView vk_depth_value_view(int dim, int arrayed, float v) { (void)dim; (void)arrayed; (void)v; return VK_NULL_HANDLE; }
'''

MAIN = r'''
static unsigned nsrc;
// a texture's image as img_new makes an 8x8 RGBA8 one (format-listed with its sRGB twin, DM_VK_UBWC), looked up and filled in this submission
static vkimg_t *image2d(uint32_t w, uint32_t h, uint32_t levels, uint64_t bytes) {
    vkimg_t *im = calloc(1, sizeof *im); assert(im);
    im->img = (VkImage)(uintptr_t)(100 + ++nsrc); im->w = w; im->h = h; im->d = 1; im->layers = 1; im->levels = levels; im->samples = 1; im->target = NVN_TEXTURE_TARGET_2D;
    im->nvn_format = 0x25; im->fmt = VK_FORMAT_R8G8B8A8_UNORM; im->fmt2 = VK_FORMAT_R8G8B8A8_SRGB; im->fixed_fmt = 1; im->vtype = VK_IMAGE_VIEW_TYPE_2D; im->aspect = VK_IMAGE_ASPECT_COLOR_BIT;
    im->usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT; im->cflags = VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
    im->vk_bytes = bytes; im->layout = VK_IMAGE_LAYOUT_GENERAL; im->cgen = 1;   // (its upload)
    return im;
}
// a depth texture's image as img_new makes it (DM_VK_UBWC: format-listed with itself alone, no MUTABLE_FORMAT), a render target the GPU draws
static vkimg_t *depthimg(int nvn, VkFormat vk, uint32_t w, uint32_t h, uint32_t levels, uint64_t bytes) {
    vkimg_t *im = image2d(w, h, levels, bytes); im->nvn_format = nvn; im->fmt = vk; im->fmt2 = VK_FORMAT_UNDEFINED; im->cflags = 0;
    im->aspect = vk == VK_FORMAT_D24_UNORM_S8_UINT || vk == VK_FORMAT_D32_SFLOAT_S8_UINT ? VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT : VK_IMAGE_ASPECT_DEPTH_BIT;
    im->usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
    return im;
}
static void use(vkimg_t *im, int target) {
    cur_im = im; memset(&cur_tex, 0, sizeof cur_tex); cur_tex.magic = MAGIC('T', 'E', 'X', 0); cur_tex.serial = nsrc;
    cur_tex.d = (nvn_texdesc){.target = target, .format = 0x25, .width = im->w, .height = im->h, .depth = im->layers > 1 ? im->layers : im->d, .levels = im->levels, .samples = im->samples};
    cur_view = NULL;
}
static VkDescriptorImageInfo bind3d_id(int storage, uint64_t h) {   // the wind volume: binding 3 (slot 9) of the vertex shader, a sampler3D, texture handle h
    dmsv_bind b; memset(&b, 0, sizeof b); b.dim = 2; b.binding = 3; b.reg = 9; VkDescriptorImageInfo ii; memset(&ii, 0, sizeof ii);
    tex_desc_for(0, &b, h, &ii, storage, 0); return ii;
}
static VkDescriptorImageInfo bind3d(int storage) { return bind3d_id(storage, 10670); }
static VkDescriptorImageInfo bindd(int dim, int arr, int storage, int dref) {   // a sampled binding 4 (slot 5) of the vertex shader: dim 0 1D, 1 2D, 3 cube; arr an array of them
    dmsv_bind b; memset(&b, 0, sizeof b); b.dim = (uint8_t)dim; b.flags = (uint8_t)arr; b.binding = 4; b.reg = 5; VkDescriptorImageInfo ii; memset(&ii, 0, sizeof ii);
    tex_desc_for(0, &b, 10670, &ii, storage, dref); return ii;
}
// a block-compressed texture's image (BC7) as img_new makes it: no format list, block-texel-view compatible
static vkimg_t *image2d(uint32_t w, uint32_t h, uint32_t levels, uint64_t bytes);
static vkimg_t *bcimg(uint32_t w, uint32_t h, uint32_t levels) {
    vkimg_t *im = image2d(w, h, levels, (uint64_t)w * h); im->nvn_format = 0x4d; im->fmt = VK_FORMAT_BC7_UNORM_BLOCK; im->fmt2 = VK_FORMAT_UNDEFINED; im->fixed_fmt = 0;
    im->cflags = VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT | VK_IMAGE_CREATE_EXTENDED_USAGE_BIT | VK_IMAGE_CREATE_BLOCK_TEXEL_VIEW_COMPATIBLE_BIT; im->usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    return im;
}
static void submission(void) { g_set_epoch++; nev = 0; g_up_gen++; }   // (the view cache holds within one; each has an upload command buffer of its own)
static int logged(const char *a, const char *b) { for (int i = 0; i < nlog && i < 64; i++) if (strstr(logs[i], a) && (!b || strstr(logs[i], b))) return 1; return 0; }
static int copies_since(int from) { int n = 0; for (int i = from; i < nev; i++) n += ev[i].op == 'C'; return n; }
int main(void) {
    S.sh[0] = (void *)&vs_shader; V.props.limits.maxImageDimension3D = 2048;
    // 1. the neutral 8x8 RGBA8 texture under a sampler3D: a 3D copy of depth 1 is made, filled in the upload command buffer and its 3D view bound
    vkimg_t *a = image2d(8, 8, 1, 256); use(a, NVN_TEXTURE_TARGET_2D);
    VkDescriptorImageInfo ii = bind3d(0);
    vkimg_t *sh = a->as3d; assert(sh && ncreate == 1 && nquery == 1 && query_type == VK_IMAGE_TYPE_3D);
    assert(made_ci.imageType == VK_IMAGE_TYPE_3D && made_ci.format == VK_FORMAT_R8G8B8A8_UNORM && made_ci.extent.width == 8 && made_ci.extent.height == 8 && made_ci.extent.depth == 1);
    assert(made_ci.mipLevels == 1 && made_ci.arrayLayers == 1 && made_ci.samples == VK_SAMPLE_COUNT_1_BIT && made_ci.tiling == VK_IMAGE_TILING_OPTIMAL);
    assert(made_ci.usage == (VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT) && made_ci.flags == VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT);
    assert(made_nlist == 2 && made_list[0] == VK_FORMAT_R8G8B8A8_UNORM && made_list[1] == VK_FORMAT_R8G8B8A8_SRGB);   // the formats the texture's views may take
    // recorded in order in the upload command buffer: a full barrier, the copy's first use (UNDEFINED to GENERAL), then the copy of the texture into slice 0
    assert(nev == 3 && ev[0].op == 'B' && ev[1].op == 'P' && ev[1].img == sh->img && ev[2].op == 'C');
    for (int i = 0; i < nev; i++) assert(ev[i].cb == UPLOAD_CB);
    assert(copy_src == a->img && copy_dst == sh->img && copy_n == 1);
    assert(copy_r[0].srcSubresource.aspectMask == VK_IMAGE_ASPECT_COLOR_BIT && copy_r[0].srcSubresource.mipLevel == 0 && copy_r[0].srcSubresource.baseArrayLayer == 0 && copy_r[0].srcSubresource.layerCount == 1);
    assert(copy_r[0].dstSubresource.mipLevel == 0 && copy_r[0].dstSubresource.baseArrayLayer == 0 && copy_r[0].dstSubresource.layerCount == 1);
    assert(copy_r[0].extent.width == 8 && copy_r[0].extent.height == 8 && copy_r[0].extent.depth == 1 && !copy_r[0].dstOffset.z);
    assert(last_view.image == sh->img && last_view.viewType == VK_IMAGE_VIEW_TYPE_3D && last_view.format == VK_FORMAT_R8G8B8A8_UNORM && last_view.subresourceRange.layerCount == 1);
    VkImageView v3 = ii.imageView; assert(v3 && !ndummy && !g_desc_misfit && !nred && ii.sampler == (VkSampler)(uintptr_t)99);
    assert(g_as3d_made == 1 && g_as3d_copies == 1 && g_as3d_binds == 1);
    assert(a->cp_bytes == sh->vk_bytes && sh->vk_bytes == 256);   // (its memory in its image's count of copies, which the [mem] line reads: cp_bytes)
    assert(logged("shader ae839f0c53f1f54c binding 3 (slot 9) declares a 3D image over texture id 10670 (nvn format 0x25 target 1 8x8x1, 1 levels)", "3D copy of depth 1 of its layer 0 (256 bytes; 1 copies made); sampler 0: wrap 1 1 4"));
    assert(strstr(last_log(), "3D bindings over 2D textures: 1 reads") && strstr(last_log(), "1 copies into them recorded (0.0 MB)") && g_as3d_bytes == 256);
    // 2. bound again in the same submission: the view cache answers, nothing is recorded or made
    ii = bind3d(0); assert(ii.imageView == v3 && nev == 3 && ncreate == 1 && g_as3d_binds == 1);
    // 3. the next submission, the texture unchanged: the same copy, not copied again
    submission(); ii = bind3d(0); assert(ii.imageView == v3 && copies_since(0) == 0 && nev == 0 && ncreate == 1 && g_as3d_binds == 2 && strstr(last_log(), "2 reads"));
    // 4. the texture uploaded again (pkg_upload_: cgen): copied again into the same image, behind a barrier, the view kept
    a->cgen++; submission(); ii = bind3d(0);
    assert(ii.imageView == v3 && nev == 2 && ev[0].op == 'B' && ev[1].op == 'C' && copy_dst == sh->img && ncreate == 1 && g_as3d_copies == 2);
    // 5. a texture the GPU writes (gpu_w, no generation): copied again once a present while it is read so
    a->gpu_w = 1; submission(); ii = bind3d(0); assert(copies_since(0) == 0 && g_as3d_copies == 2);   // (copied in this present already)
    g_tex_frame++; submission(); ii = bind3d(0); assert(copies_since(0) == 1 && g_as3d_copies == 3 && ii.imageView == v3);
    submission(); ii = bind3d(0); assert(copies_since(0) == 0 && g_as3d_copies == 3);
    // 6. the texture's image goes (an eviction, its pool's end, the idle trim: img_drop): its copy's view and image go with it, the view cache and memo are told
    VkImage shimg = sh->img, aimg = a->img; uint64_t gen = g_tex_gen; uintptr_t shkey = (uintptr_t)sh;
    img_drop(a);
    int img_gone = 0, src_gone = 0, view_gone = 0; for (int i = 0; i < nfreed_img; i++) { img_gone |= freed_img[i] == shimg; src_gone |= freed_img[i] == aimg; }
    for (int i = 0; i < nfreed_view; i++) view_gone |= freed_view[i] == v3;
    assert(img_gone && src_gone && view_gone && g_tex_gen > gen && !nvn_hm_get(&g_views, &shkey));
    // 7. over the cap: the dummy and the [RED] line, as before, which names the reason; refused once (no query at each read)
    nred = 0; int q = nquery, c = ncreate; uint64_t mis = g_desc_misfit;
    vkimg_t *big = image2d(2048, 1537, 1, (12u << 20) + 4096); use(big, NVN_TEXTURE_TARGET_2D); submission(); ii = bind3d(0);
    assert(!big->as3d && big->as3d_no == 6 && nquery == q + 1 && ncreate == c && ii.imageView == dummy_last && dummy_dim == 2 && !dummy_storage && g_desc_misfit == mis + 1);
    assert(nred == 1 && strstr(last_log(), "[RED] shader ae839f0c53f1f54c binding 3: texture id 10670") && strstr(last_log(), "view type (no 3D copy of it: larger than the device's 3D images or the 12 MB cap at each of its levels, and its content is only the GPU's (the CPU downscales from guest storage only)); a typed dummy instead"));
    submission(); ii = bind3d(0); assert(ii.imageView == dummy_last && nquery == q + 1 && ncreate == c && nred == 2);   // (over the cap at its one level, no guest storage to halve: refused once)
    //    at the cap (a 2048x1536 RGBA8 texture, 12 MB): a copy
    vkimg_t *cap = image2d(2048, 1536, 1, 12u << 20); use(cap, NVN_TEXTURE_TARGET_2D); submission(); ii = bind3d(0); assert(cap->as3d && ii.imageView != dummy_last && ncreate == c + 1);
    // 8. a device with no 3D image of the format: the dummy and the reason, asked once
    fmt_refuse = 1; nred = 0; q = nquery; c = ncreate;
    vkimg_t *no = image2d(16, 16, 1, 1024); use(no, NVN_TEXTURE_TARGET_2D); submission(); ii = bind3d(0);
    assert(!no->as3d && ii.imageView == dummy_last && nquery == q + 1 && ncreate == c && nred == 1 && strstr(last_log(), "no 3D copy of it: the device has no 3D image of its format and size"));
    submission(); ii = bind3d(0); assert(nquery == q + 1 && ncreate == c); fmt_refuse = 0;
    // 9. a mip chain: every level copied into the copy's own (64x32, 7 levels)
    vkimg_t *mip = image2d(64, 32, 7, 16384); use(mip, NVN_TEXTURE_TARGET_2D); submission(); ii = bind3d(0);
    assert(mip->as3d && made_ci.mipLevels == 7 && copy_n == 7 && last_view.subresourceRange.levelCount == 7);
    for (uint32_t l = 0; l < 7; l++) { uint32_t w = 64 >> l, h = 32 >> l ? 32 >> l : 1;
        assert(copy_r[l].srcSubresource.mipLevel == l && copy_r[l].dstSubresource.mipLevel == l && copy_r[l].extent.width == w && copy_r[l].extent.height == h && copy_r[l].extent.depth == 1); }
    // 10. a 2D array: the grading pass's render target, 1280x720 RGBA8 of 5 layers the GPU draws (18 MB, 3.5 MB a layer). Its first layer is copied into a 3D copy of
    //     depth 1 of one layer, which is bound, and copied again once a present
    c = ncreate; nred = 0; uint64_t copies = g_as3d_copies;
    vkimg_t *arr = image2d(1280, 720, 1, 5ull * 3686400); arr->layers = 5; arr->vtype = VK_IMAGE_VIEW_TYPE_2D_ARRAY; arr->target = NVN_TEXTURE_TARGET_2D_ARRAY; arr->gpu_w = 1;
    use(arr, NVN_TEXTURE_TARGET_2D_ARRAY); submission(); ii = bind3d(0);
    vkimg_t *ash = arr->as3d; assert(ash && ncreate == c + 1 && ii.imageView != dummy_last && !nred && ash->as3d_layer == 0 && g_as3d_copies == copies + 1);
    assert(made_ci.imageType == VK_IMAGE_TYPE_3D && made_ci.extent.width == 1280 && made_ci.extent.height == 720 && made_ci.extent.depth == 1 && made_ci.arrayLayers == 1 && made_ci.mipLevels == 1);
    assert(copy_src == arr->img && copy_dst == ash->img && copy_n == 1 && copy_r[0].srcSubresource.baseArrayLayer == 0 && copy_r[0].srcSubresource.layerCount == 1);
    assert(copy_r[0].dstSubresource.baseArrayLayer == 0 && copy_r[0].dstSubresource.layerCount == 1 && copy_r[0].extent.width == 1280 && copy_r[0].extent.height == 720 && copy_r[0].extent.depth == 1);
    assert(last_view.image == ash->img && last_view.viewType == VK_IMAGE_VIEW_TYPE_3D && last_view.subresourceRange.baseArrayLayer == 0 && last_view.subresourceRange.layerCount == 1);
    assert(logged("declares a 3D image over texture id 10670 (nvn format 0x25 target 4 1280x720x5, 1 levels): it reads a 3D copy of depth 1 of its layer 0 (3686400 bytes;", NULL));
    submission(); ii = bind3d(0); assert(copies_since(0) == 0);   // (this present's copy)
    g_tex_frame++; submission(); ii = bind3d(0); assert(copies_since(0) == 1 && copy_r[0].srcSubresource.baseArrayLayer == 0 && ncreate == c + 1);
    //     through a view of layers 2-3 (another registration of it): layer 2, into the same copy, whose view is again of its one layer
    static view_t v2; v2.set_layers = 1; v2.min_layer = 2; v2.nlayers = 2; cur_view = &v2; submission(); ii = bind3d_id(0, 10671);
    assert(copies_since(0) == 1 && copy_r[0].srcSubresource.baseArrayLayer == 2 && copy_r[0].srcSubresource.layerCount == 1 && ash->as3d_layer == 2 && ncreate == c + 1 && !nred);
    assert(last_view.image == ash->img && last_view.viewType == VK_IMAGE_VIEW_TYPE_3D && last_view.subresourceRange.baseArrayLayer == 0 && last_view.subresourceRange.layerCount == 1);
    //     and in the same submission a view of layer 4: copied again, but both reads see the last copy, so a [RED] line (once)
    static view_t v4; v4.set_layers = 1; v4.min_layer = 4; v4.nlayers = 1; cur_view = &v4; ii = bind3d_id(0, 10672);
    assert(copy_r[0].srcSubresource.baseArrayLayer == 4 && ash->as3d_layer == 4 && nred == 1 && strstr(last_log(), "views of layers 2 and 4 in one upload command buffer"));
    cur_view = &v2; submission(); ii = bind3d_id(0, 10671); assert(copy_r[0].srcSubresource.baseArrayLayer == 2 && nred == 1);   // (another upload buffer: no line)
    cur_view = NULL;
    //     a layer over the cap (2048x2048 RGBA16F, 4 layers: 32 MB a layer): the dummy and the reason
    vkimg_t *barr = image2d(2048, 2048, 1, 4ull * (32u << 20)); barr->layers = 4; barr->vtype = VK_IMAGE_VIEW_TYPE_2D_ARRAY; use(barr, NVN_TEXTURE_TARGET_2D_ARRAY); submission(); ii = bind3d(0);
    assert(!barr->as3d && ii.imageView == dummy_last && ncreate == c + 1 && nred == 2 && strstr(last_log(), "target 4 2048x2048x4") && strstr(last_log(), "(no 3D copy of it: larger than the device's 3D images or the 12 MB cap at each of its levels, and its content is only the GPU's"));
    // 11. kinds the copy does not take keep the dummy and the line, which says why: multisampled; a storage binding (no copy tried). A cube texture and a cube view of a 2D array give
    //     their layer 0 (face +X of the first cube), image to image
    c = ncreate; nred = 0;
    vkimg_t *ms = image2d(8, 8, 1, 1024); ms->samples = 4; use(ms, NVN_TEXTURE_TARGET_2D_MULTISAMPLE); submission(); ii = bind3d(0);
    assert(!ms->as3d && ii.imageView == dummy_last && ncreate == c && nred == 1 && strstr(last_log(), "(no 3D copy of it: multisampled)"));
    vkimg_t *cube = image2d(8, 8, 1, 1536); cube->layers = 6; cube->vtype = VK_IMAGE_VIEW_TYPE_CUBE; cube->target = NVN_TEXTURE_TARGET_CUBEMAP; use(cube, NVN_TEXTURE_TARGET_CUBEMAP); submission(); ii = bind3d(0);
    assert(cube->as3d && ii.imageView != dummy_last && ncreate == c + 1 && nred == 1 && copy_src == cube->img && copy_r[0].srcSubresource.baseArrayLayer == 0 && copy_r[0].srcSubresource.layerCount == 1);
    vkimg_t *carr = image2d(8, 8, 1, 1536); carr->layers = 6; carr->vtype = VK_IMAGE_VIEW_TYPE_2D_ARRAY; use(carr, NVN_TEXTURE_TARGET_2D_ARRAY);
    static view_t vc; vc.set_target = 1; vc.target = NVN_TEXTURE_TARGET_CUBEMAP; cur_view = &vc; submission(); ii = bind3d(0); cur_view = NULL;
    assert(carr->as3d && ii.imageView != dummy_last && ncreate == c + 2 && nred == 1 && last_view.viewType == VK_IMAGE_VIEW_TYPE_3D && copy_r[0].srcSubresource.baseArrayLayer == 0);
    vkimg_t *st = image2d(8, 8, 1, 256); use(st, NVN_TEXTURE_TARGET_2D); submission(); ii = bind3d(1);
    assert(!st->as3d && ii.imageView == dummy_last && dummy_storage && ncreate == c + 2 && nred == 2 && !strstr(last_log(), "no 3D copy"));   // (its writes would go to the copy)
    // 12. a real 3D texture: its own 3D view, no copy
    vkimg_t *vol = image2d(8, 8, 1, 1024); vol->d = 4; vol->vtype = VK_IMAGE_VIEW_TYPE_3D; vol->target = NVN_TEXTURE_TARGET_3D; use(vol, NVN_TEXTURE_TARGET_3D); submission(); ii = bind3d(0);
    assert(!vol->as3d && ncreate == c + 2 && last_view.image == vol->img && last_view.viewType == VK_IMAGE_VIEW_TYPE_3D && ii.imageView != dummy_last && nred == 2);
    // 13. a texture with no content yet (never prepared): the copy is prepared and bound as zeros, and filled at the next read once the texture is
    vkimg_t *late = image2d(8, 8, 1, 256); late->layout = VK_IMAGE_LAYOUT_UNDEFINED; use(late, NVN_TEXTURE_TARGET_2D); submission(); ii = bind3d(0);
    assert(late->as3d && copies_since(0) == 0 && late->as3d->layout == VK_IMAGE_LAYOUT_GENERAL && ii.imageView != dummy_last);
    late->layout = VK_IMAGE_LAYOUT_GENERAL; late->cgen++; submission(); ii = bind3d(0); assert(copies_since(0) == 1 && copy_src == late->img);
    // 14. DM_VK_TEX3D_COPY=0: the dummy as before, nothing made; outside a submission nothing can be recorded, so no copy is made either
    g_tex3d_copy = 0; c = ncreate; vkimg_t *off = image2d(8, 8, 1, 256); use(off, NVN_TEXTURE_TARGET_2D); submission(); ii = bind3d(0);
    assert(!off->as3d && ii.imageView == dummy_last && ncreate == c); g_tex3d_copy = 1;
    sub_open = 0; submission(); ii = bind3d(0); assert(!off->as3d && ii.imageView == dummy_last && ncreate == c && strstr(last_log(), "(no 3D copy of it: no submission is open)")); sub_open = 1;
    // 15. a depth texture: the 1024x1024 DEPTH16 shadow map RotK8 Remake leaves under d07ed992f95ff00f's sampler3D (its binding 3; slot 9 in this harness). Its copy is an R16_UNORM 3D image (one format, no list),
    //     filled from its depth aspect through a buffer (no conversion for D16), bound through a 3D colour view, so a sample reads (d, 0, 0, 1); no dummy, no [RED]
    nred = 0; c = ncreate; mis = g_desc_misfit; int nd = ndummy;
    vkimg_t *sm = depthimg(0x32, VK_FORMAT_D16_UNORM, 1024, 1024, 1, 2u << 20); sm->gpu_w = 1; use(sm, NVN_TEXTURE_TARGET_2D); cur_tex.d.format = 0x32; submission(); ii = bind3d(0);
    vkimg_t *ssh = sm->as3d; assert(ssh && ncreate == c + 1 && query_fmt == VK_FORMAT_R16_UNORM && query_type == VK_IMAGE_TYPE_3D && ii.imageView != dummy_last && ndummy == nd && !nred && g_desc_misfit == mis);
    assert(made_ci.imageType == VK_IMAGE_TYPE_3D && made_ci.format == VK_FORMAT_R16_UNORM && !made_nlist && !made_ci.flags && made_ci.extent.width == 1024 && made_ci.extent.height == 1024 && made_ci.extent.depth == 1);
    assert(made_ci.usage == (VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT) && ssh->aspect == VK_IMAGE_ASPECT_COLOR_BIT && ssh->nvn_format == 0x06 && ssh->fmt == VK_FORMAT_R16_UNORM);
    //     recorded in order: a barrier, the copy's first use, the depth aspect into the buffer (stage_image), then the buffer into the copy's colour level
    assert(nev == 4 && ev[0].op == 'B' && ev[1].op == 'P' && ev[1].img == ssh->img && ev[2].op == 'Z' && ev[2].img == sm->img && ev[3].op == 'U' && ev[3].img == ssh->img);
    for (int i = 0; i < nev; i++) assert(ev[i].cb == UPLOAD_CB);
    assert(dz_img == sm->img && dz_n == 1 && !dz_conv && dz_bytes == 1024u * 1024 * 2 && dz_r[0].bufferOffset == 0 && dz_r[0].imageSubresource.aspectMask == VK_IMAGE_ASPECT_DEPTH_BIT);
    assert(dz_r[0].imageSubresource.mipLevel == 0 && dz_r[0].imageSubresource.baseArrayLayer == 0 && dz_r[0].imageSubresource.layerCount == 1 && dz_r[0].imageExtent.width == 1024 && dz_r[0].imageExtent.height == 1024 && dz_r[0].imageExtent.depth == 1);
    assert(up_src == DZ_BUF && up_dst == ssh->img && up_n == 1 && up_r[0].imageSubresource.aspectMask == VK_IMAGE_ASPECT_COLOR_BIT && up_r[0].imageSubresource.baseArrayLayer == 0 && up_r[0].bufferOffset == 0);
    assert(last_view.image == ssh->img && last_view.viewType == VK_IMAGE_VIEW_TYPE_3D && last_view.format == VK_FORMAT_R16_UNORM && last_view.subresourceRange.aspectMask == VK_IMAGE_ASPECT_COLOR_BIT);
    assert(logged("shader ae839f0c53f1f54c binding 3 (slot 9) declares a 3D image over texture id 10670 (nvn format 0x32 target 1 1024x1024x1, 1 levels, a depth texture): it reads a 3D copy of depth 1 of its layer 0 in a colour format of its depth (vk format 70: (d, 0, 0, 1), as a depth texture sampled without a comparison reads; refreshed while the GPU writes it)", NULL));
    //     drawn every frame: copied again once a present while it is read so
    VkImageView sv = ii.imageView; submission(); ii = bind3d(0); assert(ii.imageView == sv && nev == 0);
    g_tex_frame++; submission(); ii = bind3d(0); assert(ii.imageView == sv && nev == 3 && ev[0].op == 'B' && ev[1].op == 'Z' && ev[2].op == 'U');
    //     D24S8 (and X8_D24): an R32_SFLOAT copy, its words made floats on the way (conv)
    c = ncreate; vkimg_t *d24 = depthimg(0x35, VK_FORMAT_D24_UNORM_S8_UINT, 1280, 720, 1, 4u << 20); use(d24, NVN_TEXTURE_TARGET_2D); cur_tex.d.format = 0x35; submission(); ii = bind3d(0);
    assert(d24->as3d && made_ci.format == VK_FORMAT_R32_SFLOAT && d24->as3d->nvn_format == 0x0A && dz_conv == 1 && dz_bytes == 1280u * 720 * 4 && last_view.format == VK_FORMAT_R32_SFLOAT && !nred);
    //     D32F, a 2D array of cascades read through a view of layer 2, three levels: each level's region at a 16-byte aligned offset, from layer 2 into the copy's layer 0
    vkimg_t *casc = depthimg(0x34, VK_FORMAT_D32_SFLOAT, 100, 60, 3, 4ull * 100 * 60 * 4); casc->layers = 4; casc->vtype = VK_IMAGE_VIEW_TYPE_2D_ARRAY; casc->target = NVN_TEXTURE_TARGET_2D_ARRAY;
    use(casc, NVN_TEXTURE_TARGET_2D_ARRAY); cur_tex.d.format = 0x34; static view_t vl2; vl2.set_layers = 1; vl2.min_layer = 2; vl2.nlayers = 1; cur_view = &vl2; submission(); ii = bind3d(0); cur_view = NULL;
    assert(casc->as3d && made_ci.format == VK_FORMAT_R32_SFLOAT && made_ci.mipLevels == 3 && !dz_conv && dz_n == 3 && up_n == 3 && casc->as3d->as3d_layer == 2);
    assert(dz_r[0].bufferOffset == 0 && dz_r[1].bufferOffset == 24000 && dz_r[2].bufferOffset == 24000 + 6000 && dz_bytes == 24000 + 6000 + 1504);   // (100x60, 50x30, 25x15 floats; 1500 → 1504)
    for (int l = 0; l < 3; l++) { assert(dz_r[l].imageSubresource.baseArrayLayer == 2 && dz_r[l].imageSubresource.mipLevel == (uint32_t)l && dz_r[l].imageSubresource.aspectMask == VK_IMAGE_ASPECT_DEPTH_BIT);
        assert(up_r[l].imageSubresource.baseArrayLayer == 0 && up_r[l].imageSubresource.mipLevel == (uint32_t)l && up_r[l].imageSubresource.aspectMask == VK_IMAGE_ASPECT_COLOR_BIT && up_r[l].bufferOffset == dz_r[l].bufferOffset);
        assert(up_r[l].imageExtent.width == (100u >> l) && up_r[l].imageExtent.height == (60u >> l)); }
    //     the buffer cannot be had: the dummy and the reason, tried again at the next read
    dz_refuse = 1; vkimg_t *dzr = depthimg(0x32, VK_FORMAT_D16_UNORM, 64, 64, 1, 8192); use(dzr, NVN_TEXTURE_TARGET_2D); cur_tex.d.format = 0x32; submission(); ii = bind3d(0);
    assert(ii.imageView == dummy_last && nred == 1 && strstr(last_log(), "(no 3D copy of it: its depth could not be copied as floats (no scratch buffer for it, or its levels are over 16 MB))") && dzr->as3d && !dzr->as3d_no);
    dz_refuse = 0; submission(); ii = bind3d(0); assert(ii.imageView != dummy_last && ii.imageView && nred == 1);
    //     the D24 conversion's pipeline cannot be made: refused once, the reason named
    dzf_bad = 1; vkimg_t *d24b = depthimg(0x35, VK_FORMAT_D24_UNORM_S8_UINT, 64, 64, 1, 16384); use(d24b, NVN_TEXTURE_TARGET_2D); cur_tex.d.format = 0x35; submission(); ii = bind3d(0);
    assert(!d24b->as3d && d24b->as3d_no == 5 && nred == 2 && strstr(last_log(), "(no 3D copy of it: the D24 depth-to-float compute pipeline could not be made)")); dzf_bad = 0;
    //     a stencil texture, and a combined one read through its stencil (its registration's mode, its view's): the dummy and the reason, no copy made
    c = ncreate;
    vkimg_t *s8 = depthimg(0x31, VK_FORMAT_S8_UINT, 64, 64, 1, 4096); s8->aspect = VK_IMAGE_ASPECT_STENCIL_BIT; use(s8, NVN_TEXTURE_TARGET_2D); cur_tex.d.format = 0x31; submission(); ii = bind3d(0);
    assert(ii.imageView == dummy_last && !s8->as3d && nred == 3 && strstr(last_log(), "(no 3D copy of it: a stencil image, or a view of its stencil (a 3D copy holds colour or depth))"));
    vkimg_t *dst = depthimg(0x35, VK_FORMAT_D24_UNORM_S8_UINT, 64, 64, 1, 16384); use(dst, NVN_TEXTURE_TARGET_2D); cur_tex.d.format = 0x35; cur_tex.stencil = 1; submission(); ii = bind3d(0);
    assert(ii.imageView == dummy_last && !dst->as3d && nred == 4 && strstr(last_log(), "a stencil image, or a view of its stencil"));
    static view_t vds; vds.set_dsmode = 1; vds.dsmode = 1; use(dst, NVN_TEXTURE_TARGET_2D); cur_tex.d.format = 0x35; cur_view = &vds; submission(); ii = bind3d_id(0, 10673); cur_view = NULL;
    assert(ii.imageView == dummy_last && !dst->as3d && ncreate == c);
    // 16. a sampled 3D binding over the other kinds. A cube array (the white 1x1x6 one RotK8 Remake leaves under d07ed992f95ff00f's 3D bindings 1 and 3) gives its layer 0, image to image
    nred = 0; c = ncreate;
    vkimg_t *ca = image2d(1, 1, 1, 256); ca->layers = 6; ca->vtype = VK_IMAGE_VIEW_TYPE_CUBE_ARRAY; ca->target = NVN_TEXTURE_TARGET_CUBEMAP_ARRAY; ca->cflags |= VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT;
    use(ca, NVN_TEXTURE_TARGET_CUBEMAP_ARRAY); submission(); ii = bind3d(0);
    assert(ca->as3d && ii.imageView != dummy_last && !nred && ncreate == c + 1 && made_ci.imageType == VK_IMAGE_TYPE_3D && made_ci.extent.width == 1 && made_ci.extent.height == 1 && made_ci.extent.depth == 1);
    assert(nev == 3 && ev[2].op == 'C' && copy_src == ca->img && copy_r[0].srcSubresource.baseArrayLayer == 0 && copy_r[0].srcSubresource.layerCount == 1 && last_view.viewType == VK_IMAGE_VIEW_TYPE_3D);
    assert(logged("declares a 3D image over texture id 10670 (nvn format 0x25 target 9 1x1x6, 1 levels): it reads a 3D copy of depth 1 of its layer 0", NULL));
    //     a 1D texture: its row through the scratch buffer (no copy from a 1D image into a 3D one), a 3D image of 64 x 1 x 1
    vkimg_t *l1 = image2d(64, 1, 1, 256); l1->vtype = VK_IMAGE_VIEW_TYPE_1D; l1->target = NVN_TEXTURE_TARGET_1D; use(l1, NVN_TEXTURE_TARGET_1D); submission(); ii = bind3d(0);
    assert(l1->as3d && ii.imageView != dummy_last && !nred && made_ci.imageType == VK_IMAGE_TYPE_3D && made_ci.extent.width == 64 && made_ci.extent.height == 1 && made_ci.format == VK_FORMAT_R8G8B8A8_UNORM);
    assert(nev == 4 && ev[0].op == 'B' && ev[1].op == 'P' && ev[2].op == 'Z' && ev[2].img == l1->img && ev[3].op == 'U' && ev[3].img == l1->as3d->img);
    assert(!dz_conv && dz_n == 1 && dz_bytes == 256 && dz_r[0].imageSubresource.aspectMask == VK_IMAGE_ASPECT_COLOR_BIT && dz_r[0].imageExtent.width == 64 && dz_r[0].imageExtent.height == 1);
    assert(up_src == DZ_BUF && up_dst == l1->as3d->img && up_r[0].imageSubresource.aspectMask == VK_IMAGE_ASPECT_COLOR_BIT && up_r[0].imageSubresource.baseArrayLayer == 0 && last_view.viewType == VK_IMAGE_VIEW_TYPE_3D);
    //     a 1D array through a view of layer 2: that layer's row
    vkimg_t *la = image2d(32, 1, 1, 512); la->layers = 4; la->vtype = VK_IMAGE_VIEW_TYPE_1D_ARRAY; la->target = NVN_TEXTURE_TARGET_1D_ARRAY; use(la, NVN_TEXTURE_TARGET_1D_ARRAY);
    static view_t vla; vla.set_layers = 1; vla.min_layer = 2; vla.nlayers = 1; cur_view = &vla; submission(); ii = bind3d(0); cur_view = NULL;
    assert(la->as3d && la->as3d->as3d_layer == 2 && dz_r[0].imageSubresource.baseArrayLayer == 2 && up_r[0].imageSubresource.baseArrayLayer == 0 && ii.imageView != dummy_last && !nred);
    //     a rectangle as a 2D texture
    vkimg_t *rc = image2d(24, 10, 1, 1024); rc->target = NVN_TEXTURE_TARGET_RECTANGLE; use(rc, NVN_TEXTURE_TARGET_RECTANGLE); submission(); ii = bind3d(0);
    assert(rc->as3d && ev[2].op == 'C' && copy_r[0].extent.width == 24 && copy_r[0].extent.height == 10 && !nred);
    //     a block-compressed texture where the device has 3D images of its format: its blocks, image to image, viewed in its format
    vkimg_t *bc = bcimg(16, 16, 1); use(bc, NVN_TEXTURE_TARGET_2D); cur_tex.d.format = 0x4d; submission(); ii = bind3d(0);
    assert(bc->as3d && made_ci.format == VK_FORMAT_BC7_UNORM_BLOCK && nev == 3 && ev[2].op == 'C' && last_view.format == VK_FORMAT_BC7_UNORM_BLOCK && !nred && !ndec);
    //     where it has none: a copy in the decoded format (bc_target's), each level of the layer deswizzled from guest storage, decoded on the CPU and uploaded; viewed in that format
    refuse_fmt = VK_FORMAT_BC7_UNORM_BLOCK; static uint8_t guest[8192];
    vkimg_t *bd = bcimg(16, 8, 2); use(bd, NVN_TEXTURE_TARGET_2D); cur_tex.d.format = 0x4d; cur_tex.mem = guest; cur_tex.L.size = sizeof guest; submission(); ii = bind3d(0);
    assert(bd->as3d && made_ci.format == VK_FORMAT_R8G8B8A8_UNORM && bd->as3d->nvn_format == 0x25 && bd->as3d->fmt == VK_FORMAT_R8G8B8A8_UNORM && made_ci.mipLevels == 2 && !made_nlist && !made_ci.flags);
    assert(ndes == 2 && ndec == 2 && dec_w[0] == 16 && dec_h[0] == 8 && dec_w[1] == 8 && dec_h[1] == 4 && des_pitch[0] == 64 && des_pitch[1] == 32);   // (BC7: 16 bytes a 4x4 block)
    assert(nev == 4 && ev[0].op == 'B' && ev[1].op == 'P' && ev[2].op == 'U' && ev[3].op == 'U' && up_dst == bd->as3d->img && up_src == SCRATCH_BUF && up_r[0].imageExtent.width == 8 && up_r[0].imageSubresource.mipLevel == 1);
    assert(last_view.image == bd->as3d->img && last_view.format == VK_FORMAT_R8G8B8A8_UNORM && ii.imageView != dummy_last && !nred);
    submission(); ii = bind3d(0); assert(nev == 0 && ndec == 2);   // (unchanged: nothing)
    bd->cgen++; submission(); ii = bind3d(0); assert(ndec == 4 && nev == 3);   // (its storage filled again: decoded again)
    //     not decoded while the GPU writes it (its guest storage is not its content), or with no storage the CPU reads: the dummy and the reason, tried again at the next read
    bd->gpu_w = 1; bd->cgen++; submission(); ii = bind3d(0);
    assert(ii.imageView == dummy_last && nred == 1 && strstr(last_log(), "(no 3D copy of it: its blocks could not be decoded from guest storage (none the CPU reads, or the GPU wrote it))") && ndec == 4);
    bd->gpu_w = 0; use(bd, NVN_TEXTURE_TARGET_2D); cur_tex.d.format = 0x4d; sparse_flag = 1; submission(); ii = bind3d(0); assert(ii.imageView == dummy_last && ndec == 4); sparse_flag = 0;
    use(bd, NVN_TEXTURE_TARGET_2D); cur_tex.d.format = 0x4d; cur_tex.mem = guest; cur_tex.L.size = sizeof guest; submission(); ii = bind3d(0); assert(ii.imageView != dummy_last && ndec == 6);
    refuse_fmt = 0;
    // 17. sampled 1D, 2D and cube bindings over a texture of another kind ("reads in another shape"). A 2D binding over a 3D texture: a 2D copy of its slice 0 (each level's), image
    //     to image, its 2D view bound, no [RED]
    nred = 0; c = ncreate; mis = g_desc_misfit;
    vkimg_t *t3d = image2d(8, 8, 2, 2048); t3d->d = 4; t3d->vtype = VK_IMAGE_VIEW_TYPE_3D; t3d->target = NVN_TEXTURE_TARGET_3D; use(t3d, NVN_TEXTURE_TARGET_3D); cur_tex.d.depth = 4; submission();
    ii = bindd(1, 0, 0, 0);
    vkimg_t *s2 = t3d->shp[1]; assert(s2 && ncreate == c + 1 && ii.imageView != dummy_last && g_desc_misfit == mis && !nred);
    assert(made_ci.imageType == VK_IMAGE_TYPE_2D && made_ci.extent.width == 8 && made_ci.extent.height == 8 && made_ci.extent.depth == 1 && made_ci.arrayLayers == 1 && made_ci.mipLevels == 2 && made_nlist == 2);
    assert(nev == 3 && ev[0].op == 'B' && ev[1].op == 'P' && ev[1].img == s2->img && ev[2].op == 'C' && copy_src == t3d->img && copy_dst == s2->img && copy_n == 2);
    assert(copy_r[1].srcSubresource.mipLevel == 1 && copy_r[1].srcOffset.z == 0 && copy_r[1].extent.width == 4 && copy_r[1].extent.depth == 1 && copy_r[1].dstSubresource.baseArrayLayer == 0);
    assert(last_view.image == s2->img && last_view.viewType == VK_IMAGE_VIEW_TYPE_2D && last_view.subresourceRange.levelCount == 2);
    assert(logged("binding 4 (slot 5) declares a 2D image over texture id 10670 (nvn format 0x25 target 2 8x8x4, 2 levels): it reads its copy as a 2D image of its slice 0 (8x8, 1 layers, 2 levels;", NULL));
    //     a 2D-array binding over it: the same copy through a 2D-array view
    ii = bindd(1, 1, 0, 0); assert(ii.imageView != dummy_last && last_view.image == s2->img && last_view.viewType == VK_IMAGE_VIEW_TYPE_2D_ARRAY && ncreate == c + 1 && !nred);
    //     the GPU writes the 3D texture: copied again once a present, and the copy says so (gpu_w: vk_tex_one_value then refuses it)
    t3d->gpu_w = 1; g_tex_frame++; submission(); ii = bindd(1, 0, 0, 0); assert(copies_since(0) == 1 && s2->gpu_w == 1 && t3d->shp[1] == s2);
    //     a 1D binding over it: row 0 of slice 0 as a 1D copy through the scratch buffer, beside the 2D one (one copy a shape: nothing freed, no view dropped)
    int fi = nfreed_img; uint64_t tg = g_tex_gen; submission(); ii = bindd(0, 0, 0, 0);
    vkimg_t *s1 = t3d->shp[3]; assert(s1 && s1 != s2 && t3d->shp[1] == s2 && nfreed_img == fi && g_tex_gen == tg && ii.imageView != dummy_last && !nred);
    assert(t3d->cp_bytes == s1->vk_bytes + s2->vk_bytes);
    assert(made_ci.imageType == VK_IMAGE_TYPE_1D && made_ci.extent.width == 8 && made_ci.extent.height == 1 && made_ci.arrayLayers == 1 && made_ci.mipLevels == 2);
    assert(nev == 4 && ev[2].op == 'Z' && ev[2].img == t3d->img && ev[3].op == 'U' && ev[3].img == s1->img && dz_n == 2 && !dz_conv && dz_r[0].imageExtent.width == 8 && dz_r[0].imageExtent.height == 1);
    assert(dz_r[1].bufferOffset == 32 && dz_r[1].imageExtent.width == 4 && dz_r[1].imageSubresource.mipLevel == 1 && dz_r[0].imageOffset.z == 0 && last_view.viewType == VK_IMAGE_VIEW_TYPE_1D);
    //     a 2D binding over a 1D texture: its row as 2D rows one texel high; a 2D-array binding over a 1D array: a 2D array of them (layer by layer)
    vkimg_t *r1 = image2d(64, 1, 1, 256); r1->vtype = VK_IMAGE_VIEW_TYPE_1D; r1->target = NVN_TEXTURE_TARGET_1D; use(r1, NVN_TEXTURE_TARGET_1D); submission(); ii = bindd(1, 0, 0, 0);
    assert(r1->shp[2] && made_ci.imageType == VK_IMAGE_TYPE_2D && made_ci.extent.width == 64 && made_ci.extent.height == 1 && last_view.viewType == VK_IMAGE_VIEW_TYPE_2D && ev[2].op == 'Z' && ev[3].op == 'U');
    vkimg_t *ra = image2d(16, 1, 1, 256); ra->layers = 3; ra->vtype = VK_IMAGE_VIEW_TYPE_1D_ARRAY; ra->target = NVN_TEXTURE_TARGET_1D_ARRAY; use(ra, NVN_TEXTURE_TARGET_1D_ARRAY); submission(); ii = bindd(1, 1, 0, 0);
    assert(ra->shp[2] && made_ci.arrayLayers == 3 && dz_n == 3 && dz_r[2].imageSubresource.baseArrayLayer == 2 && dz_r[2].bufferOffset == 128 && up_r[2].imageSubresource.baseArrayLayer == 2);
    assert(last_view.viewType == VK_IMAGE_VIEW_TYPE_2D_ARRAY && last_view.subresourceRange.layerCount == 3 && !nred);
    //     a 1D binding over a 2D texture: row 0; a 1D-array binding over a 2D array: row 0 of each layer; a 1D binding over a cube: row 0 of face 0 (a 1D array of the six faces' rows)
    vkimg_t *p2 = image2d(16, 8, 1, 512); use(p2, NVN_TEXTURE_TARGET_2D); submission(); ii = bindd(0, 0, 0, 0);
    assert(p2->shp[3] && made_ci.imageType == VK_IMAGE_TYPE_1D && made_ci.extent.width == 16 && dz_r[0].imageExtent.width == 16 && dz_r[0].imageExtent.height == 1 && !dz_r[0].imageOffset.y);
    assert(last_view.viewType == VK_IMAGE_VIEW_TYPE_1D && ii.imageView != dummy_last);
    vkimg_t *pa = image2d(8, 8, 1, 1024); pa->layers = 4; pa->vtype = VK_IMAGE_VIEW_TYPE_2D_ARRAY; pa->target = NVN_TEXTURE_TARGET_2D_ARRAY; use(pa, NVN_TEXTURE_TARGET_2D_ARRAY); submission(); ii = bindd(0, 1, 0, 0);
    assert(pa->shp[3] && made_ci.arrayLayers == 4 && dz_n == 4 && last_view.viewType == VK_IMAGE_VIEW_TYPE_1D_ARRAY && last_view.subresourceRange.layerCount == 4);
    vkimg_t *pc = image2d(8, 8, 1, 1536); pc->layers = 6; pc->vtype = VK_IMAGE_VIEW_TYPE_CUBE; pc->target = NVN_TEXTURE_TARGET_CUBEMAP; pc->cflags |= VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT;
    use(pc, NVN_TEXTURE_TARGET_CUBEMAP); submission(); ii = bindd(0, 0, 0, 0);
    assert(pc->shp[3] && made_ci.arrayLayers == 6 && last_view.viewType == VK_IMAGE_VIEW_TYPE_1D && last_view.subresourceRange.baseArrayLayer == 0 && last_view.subresourceRange.layerCount == 1 && !nred);
    //     plain views where Vulkan has them, no copy: a 2D binding over a 2D array (a layer) and over a cube (a face), a 2D-array binding over a 2D texture
    int c2 = ncreate; use(pa, NVN_TEXTURE_TARGET_2D_ARRAY); submission(); ii = bindd(1, 0, 0, 0); assert(last_view.image == pa->img && last_view.viewType == VK_IMAGE_VIEW_TYPE_2D && ncreate == c2);
    use(pc, NVN_TEXTURE_TARGET_CUBEMAP); submission(); ii = bindd(1, 0, 0, 0); assert(last_view.image == pc->img && last_view.viewType == VK_IMAGE_VIEW_TYPE_2D && ncreate == c2);
    use(p2, NVN_TEXTURE_TARGET_2D); submission(); ii = bindd(1, 1, 0, 0); assert(last_view.image == p2->img && last_view.viewType == VK_IMAGE_VIEW_TYPE_2D_ARRAY && ncreate == c2 && !nred);
    //     a cube binding over a square 2D texture of one layer: six copies of it, one a face, in a cube-compatible image; a cube-array binding reads the same copy through a cube-array view
    vkimg_t *sq2d = image2d(8, 8, 2, 512); use(sq2d, NVN_TEXTURE_TARGET_2D); submission(); ii = bindd(3, 0, 0, 0);
    assert(sq2d->shp[4] && (made_ci.flags & VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT) && made_ci.arrayLayers == 6 && made_ci.mipLevels == 2 && copy_n == 12 && copy_r[5].dstSubresource.baseArrayLayer == 5);
    assert(copy_r[5].srcSubresource.baseArrayLayer == 0 && copy_r[6].srcSubresource.mipLevel == 1 && copy_r[6].extent.width == 4 && last_view.viewType == VK_IMAGE_VIEW_TYPE_CUBE && last_view.subresourceRange.layerCount == 6);
    assert(ii.imageView != dummy_last && !nred);
    submission(); ii = bindd(3, 1, 0, 0); assert(last_view.image == sq2d->shp[4]->img && last_view.viewType == VK_IMAGE_VIEW_TYPE_CUBE_ARRAY && last_view.subresourceRange.layerCount == 6 && ii.imageView != dummy_last);
    //     a depth texture's cube copy keeps its depth format (image to image, its depth aspect), so a depth comparison over the cube binding reads its depth
    vkimg_t *dq = depthimg(0x32, VK_FORMAT_D16_UNORM, 64, 64, 1, 8192); use(dq, NVN_TEXTURE_TARGET_2D); cur_tex.d.format = 0x32; submission(); ii = bindd(3, 0, 0, 1);
    assert(dq->shp[4] && made_ci.format == VK_FORMAT_D16_UNORM && made_ci.arrayLayers == 6 && copy_r[0].srcSubresource.aspectMask == VK_IMAGE_ASPECT_DEPTH_BIT && copy_r[0].dstSubresource.aspectMask == VK_IMAGE_ASPECT_DEPTH_BIT);
    assert(last_view.subresourceRange.aspectMask == VK_IMAGE_ASPECT_DEPTH_BIT && last_view.viewType == VK_IMAGE_VIEW_TYPE_CUBE && last_view.format == VK_FORMAT_D16_UNORM && ii.imageView != dummy_last && !nred);
    //     what a cube copy does not take (a non-square 2D texture, a 3D one): the dummy, the reason in the one cube [RED] line; a stencil texture keeps the dummy
    vkimg_t *nsq = image2d(16, 8, 1, 512); use(nsq, NVN_TEXTURE_TARGET_2D); submission(); int nd2 = ndummy; ii = bindd(3, 0, 0, 0);
    assert(!nsq->shp[4] && ii.imageView == dummy_last && ndummy == nd2 + 1 && logged("[RED] [vk] cube view refused", "no cube copy of it: a cube is made of one square 2D layer only"));
    use(t3d, NVN_TEXTURE_TARGET_3D); cur_tex.d.depth = 4; submission(); ii = bindd(3, 0, 0, 0); assert(ii.imageView == dummy_last && !t3d->shp[4] && t3d->shp[1] == s2 && t3d->shp[3] == s1);
    vkimg_t *sq = depthimg(0x31, VK_FORMAT_S8_UINT, 8, 8, 1, 64); sq->aspect = VK_IMAGE_ASPECT_STENCIL_BIT; use(sq, NVN_TEXTURE_TARGET_2D); cur_tex.d.format = 0x31; submission(); ii = bindd(3, 0, 0, 0);
    assert(ii.imageView == dummy_last && !sq->shp[4]);
    //     the device has no image of its format in that shape: the view of its own type, the misfit [RED] line naming the shape and the reason; refused once
    fmt_refuse = 1; vkimg_t *fr = image2d(16, 8, 1, 512); use(fr, NVN_TEXTURE_TARGET_2D); submission(); nred = 0; ii = bindd(0, 0, 0, 0); fmt_refuse = 0;
    assert(!fr->shp[3] && fr->shp_no[3] == 2 && ii.imageView == dummy_last && nred == 1 && strstr(last_log(), "view type (no copy of it as a 1D image of its row 0: the device has no image of its format in that shape); a typed dummy instead"));
    int q2 = nquery; submission(); ii = bindd(0, 0, 0, 0); assert(nquery == q2 && !fr->shp[3]);
    //     a storage binding takes no copy (its writes would go to it); DM_VK_TEX_SHAPE_COPY=0: the misfit as before
    vkimg_t *st3d = image2d(8, 8, 1, 256); st3d->d = 4; st3d->vtype = VK_IMAGE_VIEW_TYPE_3D; st3d->target = NVN_TEXTURE_TARGET_3D; use(st3d, NVN_TEXTURE_TARGET_3D); submission(); ii = bindd(1, 0, 1, 0);
    assert(!st3d->shp[1] && ii.imageView == dummy_last && dummy_storage);
    g_tex_shape_copy = 0; use(st3d, NVN_TEXTURE_TARGET_3D); submission(); nred = 0; ii = bindd(1, 0, 0, 0);
    assert(!st3d->shp[1] && ii.imageView == dummy_last && nred == 1 && strstr(last_log(), "a 2D view of a 3D image") && !strstr(last_log(), "no copy of it")); g_tex_shape_copy = 1;
    //     a texture read in two shapes in turn (a default 1x1 2D one under one shader's sampler1D and another's samplerCube): each copy made once and kept, so neither is made again,
    //     nothing is freed and no view dropped (g_tex_gen still: the view cache and the descriptor set memos hold) as the shaders take turns, submission after submission
    nred = 0; vkimg_t *dflt = image2d(1, 1, 1, 256); use(dflt, NVN_TEXTURE_TARGET_2D); submission(); ii = bindd(0, 0, 0, 0); VkImageView w1 = ii.imageView;
    assert(dflt->shp[3] && w1 != dummy_last && last_view.image == dflt->shp[3]->img);
    submission(); ii = bindd(3, 0, 0, 0); VkImageView wc = ii.imageView; assert(dflt->shp[4] && dflt->shp[3] && wc != dummy_last && last_view.image == dflt->shp[4]->img);
    int c3 = ncreate, nv3 = nview, fi3 = nfreed_img; uint64_t tg3 = g_tex_gen, sm3 = g_shp_made; vkimg_t *d1 = dflt->shp[3], *dc = dflt->shp[4];
    for (int i = 0; i < 8; i++) { submission(); ii = bindd(i & 1 ? 3 : 0, 0, 0, 0); assert(ii.imageView == (i & 1 ? wc : w1)); }
    assert(ncreate == c3 && nview == nv3 && nfreed_img == fi3 && g_tex_gen == tg3 && g_shp_made == sm3 && dflt->shp[3] == d1 && dflt->shp[4] == dc && !nred);
    assert(dflt->cp_bytes == d1->vk_bytes + dc->vk_bytes);
    //     a block-compressed texture under the 1D <-> 2D shapes: its rows are of blocks, which a row copy through the buffer (in texels) cannot take: the dummy and the reason, nothing
    //     made. Under a 3D binding a block-compressed 1D one likewise; one decoded on the CPU at its upload holds texels, and is taken
    nred = 0; c = ncreate; int nz0 = ndummy;
    vkimg_t *b2 = bcimg(16, 16, 1); use(b2, NVN_TEXTURE_TARGET_2D); cur_tex.d.format = 0x4d; submission(); ii = bindd(0, 0, 0, 0);
    assert(!b2->shp[3] && ii.imageView == dummy_last && ndummy == nz0 + 1 && ncreate == c && nred == 1 && strstr(last_log(), "(no copy of it as a 1D image of its row 0: block-compressed (its rows are of blocks, and a row copy holds texels))"));
    vkimg_t *b1 = bcimg(16, 1, 1); b1->vtype = VK_IMAGE_VIEW_TYPE_1D; b1->target = NVN_TEXTURE_TARGET_1D; use(b1, NVN_TEXTURE_TARGET_1D); cur_tex.d.format = 0x4d; submission(); ii = bindd(1, 0, 0, 0);
    assert(!b1->shp[2] && ii.imageView == dummy_last && ncreate == c && nred == 2 && strstr(last_log(), "(no copy of it as 2D rows one texel high: block-compressed"));
    use(b1, NVN_TEXTURE_TARGET_1D); cur_tex.d.format = 0x4d; submission(); ii = bind3d(0);
    assert(!b1->as3d && ii.imageView == dummy_last && ncreate == c && nred == 3 && strstr(last_log(), "(no 3D copy of it: a block-compressed 1D texture (its row of blocks is no row of texels to copy))"));
    use(b2, NVN_TEXTURE_TARGET_2D); cur_tex.d.format = 0x4d; submission(); ii = bindd(3, 0, 0, 0); assert(b2->shp[4] && ii.imageView != dummy_last && copy_r[0].extent.width == 16);   // (a cube of its blocks, image to image: whole levels)
    vkimg_t *bd1 = image2d(16, 8, 1, 512); bd1->nvn_format = 0x42; use(bd1, NVN_TEXTURE_TARGET_2D); cur_tex.d.format = 0x42; submission(); ii = bindd(0, 0, 0, 0);
    assert(bd1->shp[3] && ii.imageView != dummy_last && nred == 3 && dz_r[0].imageExtent.width == 16 && dz_bytes == 64 && last_view.format == VK_FORMAT_R8G8B8A8_UNORM);   // (16 texels of 4 bytes: dbpp)
    // 18. a texture larger than the device's 3D images (2048 here): its 3D copy holds its levels from the first one they hold, so the binding reads it at a lower resolution, not
    //     zeros (RotK8 Remake's BC3 64x4096 and 4096x2048 under d07ed992f95ff00f's sampler3D, build 1.0.1-19). A 4096x2048 RGBA8 one of 3 levels (over the cap whole): its levels 1
    //     and 2 (2048x1024, 1024x512), image to image into the copy's 0 and 1, which its view covers; no [RED], the line names the level
    nred = 0; c = ncreate; mis = g_desc_misfit; int nd8 = ndummy;
    vkimg_t *wide = image2d(4096, 2048, 3, 4096ull * 2048 * 4 * 4 / 3); use(wide, NVN_TEXTURE_TARGET_2D); submission(); ii = bind3d(0);
    vkimg_t *wsh = wide->as3d;
    assert(wsh && wsh->as3d_base == 1 && wsh->w == 2048 && wsh->h == 1024 && wsh->levels == 2 && ii.imageView != dummy_last && ndummy == nd8 && g_desc_misfit == mis && !nred && ncreate == c + 1);
    assert(made_ci.imageType == VK_IMAGE_TYPE_3D && made_ci.format == VK_FORMAT_R8G8B8A8_UNORM && made_ci.extent.width == 2048 && made_ci.extent.height == 1024 && made_ci.extent.depth == 1 && made_ci.mipLevels == 2);
    assert(nev == 3 && ev[2].op == 'C' && copy_src == wide->img && copy_dst == wsh->img && copy_n == 2);
    assert(copy_r[0].srcSubresource.mipLevel == 1 && copy_r[0].dstSubresource.mipLevel == 0 && copy_r[0].extent.width == 2048 && copy_r[0].extent.height == 1024 && copy_r[0].extent.depth == 1);
    assert(copy_r[1].srcSubresource.mipLevel == 2 && copy_r[1].dstSubresource.mipLevel == 1 && copy_r[1].extent.width == 1024 && copy_r[1].extent.height == 512);
    assert(last_view.image == wsh->img && last_view.viewType == VK_IMAGE_VIEW_TYPE_3D && last_view.subresourceRange.baseMipLevel == 0 && last_view.subresourceRange.levelCount == 2);
    assert(logged("texture 4096x2048 (3 levels, nvn format 0x25) read as a 3D image: its 3D copy holds its levels from 1 (2048x1024, 2 levels), the first the device's 3D images of its format hold (up to 2048x2048) within the 12 MB cap", NULL));
    assert(wide->cp_bytes == wsh->vk_bytes);
    //     through a view of its level 2 alone: the copy's level 1; of its level 0 alone: the copy's 0, the nearest it has
    static view_t vl2b; vl2b.set_levels = 1; vl2b.base_level = 2; vl2b.nlevels = 1; cur_view = &vl2b; submission(); ii = bind3d_id(0, 10675);
    assert(last_view.image == wsh->img && last_view.subresourceRange.baseMipLevel == 1 && last_view.subresourceRange.levelCount == 1 && nev == 0);
    static view_t vl0b; vl0b.set_levels = 1; vl0b.base_level = 0; vl0b.nlevels = 1; cur_view = &vl0b; submission(); ii = bind3d_id(0, 10676);
    assert(last_view.image == wsh->img && last_view.subresourceRange.baseMipLevel == 0 && last_view.subresourceRange.levelCount == 1); cur_view = NULL;
    //     the GPU writes it: copied again once a present from the same levels
    wide->gpu_w = 1; g_tex_frame++; submission(); ii = bind3d(0); assert(copies_since(0) == 1 && copy_r[0].srcSubresource.mipLevel == 1 && copy_n == 2);
    //     a 64x4096 one of 13 levels: its levels 1 to 12 (32x2048 down to 1x1)
    vkimg_t *tall = image2d(64, 4096, 13, 64ull * 4096 * 4 * 4 / 3); use(tall, NVN_TEXTURE_TARGET_2D); submission(); ii = bind3d(0);
    assert(tall->as3d && tall->as3d->as3d_base == 1 && made_ci.extent.width == 32 && made_ci.extent.height == 2048 && made_ci.mipLevels == 12 && copy_n == 12 && ii.imageView != dummy_last && !nred);
    assert(copy_r[0].srcSubresource.mipLevel == 1 && copy_r[0].extent.width == 32 && copy_r[0].extent.height == 2048 && copy_r[11].srcSubresource.mipLevel == 12 && copy_r[11].dstSubresource.mipLevel == 11);
    assert(copy_r[11].extent.width == 1 && copy_r[11].extent.height == 1 && last_view.subresourceRange.levelCount == 12);
    //     a block-compressed one the device has 3D images of: its blocks from that level, image to image (BC7 4096x2048, 2 levels: its level 1, 2048x1024)
    vkimg_t *w7 = bcimg(4096, 2048, 2); use(w7, NVN_TEXTURE_TARGET_2D); cur_tex.d.format = 0x4d; submission(); ii = bind3d(0);
    assert(w7->as3d && w7->as3d->as3d_base == 1 && made_ci.format == VK_FORMAT_BC7_UNORM_BLOCK && made_ci.extent.width == 2048 && made_ci.extent.height == 1024 && made_ci.mipLevels == 1);
    assert(ev[2].op == 'C' && copy_r[0].srcSubresource.mipLevel == 1 && copy_r[0].extent.width == 2048 && last_view.format == VK_FORMAT_BC7_UNORM_BLOCK && !nred);
    //     the game's: BC3 (nvn format 0x44) on a device with no 3D image of BC formats: decoded on the CPU into RGBA8 from the first level an RGBA8 3D image holds. 4096x2048 of 2
    //     levels: its level 1 deswizzled and decoded (2048x1024, 8 MB of texels, within the cap); 64x4096 of 2 levels: its level 1, 32x2048
    refuse_fmt = VK_FORMAT_BC3_UNORM_BLOCK; int des0 = ndes, dec0 = ndec;
    vkimg_t *b3 = bcimg(4096, 2048, 2); b3->nvn_format = 0x44; b3->fmt = VK_FORMAT_BC3_UNORM_BLOCK; use(b3, NVN_TEXTURE_TARGET_2D); cur_tex.d.format = 0x44; cur_tex.mem = guest; cur_tex.L.size = sizeof guest;
    submission(); ii = bind3d(0);
    assert(b3->as3d && b3->as3d->as3d_base == 1 && b3->as3d->nvn_format == 0x25 && made_ci.format == VK_FORMAT_R8G8B8A8_UNORM && made_ci.extent.width == 2048 && made_ci.extent.height == 1024 && made_ci.mipLevels == 1);
    assert(ndes == des0 + 1 && ndec == dec0 + 1 && des_level[des0] == 1 && des_pitch[des0] == 512 * 16 && dec_w[dec0] == 2048 && dec_h[dec0] == 1024);
    assert(nev == 3 && ev[2].op == 'U' && up_dst == b3->as3d->img && up_r[0].imageSubresource.mipLevel == 0 && up_r[0].imageExtent.width == 2048 && up_r[0].imageExtent.height == 1024);
    assert(ii.imageView != dummy_last && last_view.format == VK_FORMAT_R8G8B8A8_UNORM && !nred);
    assert(logged("texture 4096x2048 (2 levels, nvn format 0x44) read as a 3D image: its 3D copy holds its levels from 1 (2048x1024, 1 levels, decoded on the CPU), the first the device's 3D images of the decoded format hold (up to 2048x2048) within the 12 MB cap", NULL));
    vkimg_t *b4 = bcimg(64, 4096, 2); b4->nvn_format = 0x44; b4->fmt = VK_FORMAT_BC3_UNORM_BLOCK; use(b4, NVN_TEXTURE_TARGET_2D); cur_tex.d.format = 0x44; cur_tex.mem = guest; cur_tex.L.size = sizeof guest;
    submission(); ii = bind3d(0);
    assert(b4->as3d && b4->as3d->as3d_base == 1 && made_ci.extent.width == 32 && made_ci.extent.height == 2048 && des_level[des0 + 1] == 1 && dec_w[dec0 + 1] == 32 && dec_h[dec0 + 1] == 2048 && ii.imageView != dummy_last && !nred);
    refuse_fmt = 0;
    //     the copies through the scratch buffer take the same levels: a 4096x4096 DEPTH16 one of 2 levels (its level 1's depth into the copy's level 0), a 4096-wide 1D one
    vkimg_t *dw = depthimg(0x32, VK_FORMAT_D16_UNORM, 4096, 4096, 2, 40u << 20); use(dw, NVN_TEXTURE_TARGET_2D); cur_tex.d.format = 0x32; submission(); ii = bind3d(0);
    assert(dw->as3d && dw->as3d->as3d_base == 1 && made_ci.format == VK_FORMAT_R16_UNORM && made_ci.extent.width == 2048 && made_ci.mipLevels == 1 && dz_n == 1 && up_n == 1 && !nred);
    assert(dz_r[0].imageSubresource.mipLevel == 1 && dz_r[0].imageSubresource.aspectMask == VK_IMAGE_ASPECT_DEPTH_BIT && dz_r[0].imageExtent.width == 2048 && dz_bytes == 2048u * 2048 * 2);
    assert(up_r[0].imageSubresource.mipLevel == 0 && up_r[0].imageExtent.width == 2048 && up_r[0].imageExtent.height == 2048 && ii.imageView != dummy_last);
    vkimg_t *l4 = image2d(4096, 1, 2, 4096 * 4 * 2); l4->vtype = VK_IMAGE_VIEW_TYPE_1D; l4->target = NVN_TEXTURE_TARGET_1D; use(l4, NVN_TEXTURE_TARGET_1D); submission(); ii = bind3d(0);
    assert(l4->as3d && l4->as3d->as3d_base == 1 && made_ci.extent.width == 2048 && made_ci.extent.height == 1 && dz_r[0].imageSubresource.mipLevel == 1 && up_r[0].imageSubresource.mipLevel == 0 && !nred);
    // 19. the cap moves the first level down too: a 2048x2048 RGBA8 texture of 3 levels (21 MB from level 0) the device's 3D images hold whole gives its levels from 1 (5 MB)
    c = ncreate;
    vkimg_t *cap2 = image2d(2048, 2048, 3, 2048ull * 2048 * 4 * 4 / 3); use(cap2, NVN_TEXTURE_TARGET_2D); submission(); ii = bind3d(0);
    assert(cap2->as3d && cap2->as3d->as3d_base == 1 && !cap2->as3d->as3d_down && made_ci.extent.width == 1024 && made_ci.mipLevels == 2 && copy_r[0].srcSubresource.mipLevel == 1 && ii.imageView != dummy_last && !nred);
    assert(logged("texture 2048x2048 (3 levels, nvn format 0x25) read as a 3D image: its 3D copy holds its levels from 1 (1024x1024, 2 levels), the first the device's 3D images of its format hold (up to 2048x2048) within the 12 MB cap", NULL));
    //     none of its levels fits, its guest storage its content: its smallest level halved on the CPU until a 3D image holds it within the cap, one level, uploaded. 4096x4096 RGBA8 of
    //     one level: halved twice (2048x2048 would be 16 MB), 1024x1024; refreshed after a CPU-side fill, not at a present; refused, the reason named, once the GPU writes it
    c = ncreate; int nd9 = ndown;
    vkimg_t *one = image2d(4096, 4096, 1, 4096ull * 4096 * 4); use(one, NVN_TEXTURE_TARGET_2D); cur_tex.mem = guest; cur_tex.L.size = sizeof guest; submission(); ii = bind3d(0);
    vkimg_t *osh = one->as3d;
    assert(osh && osh->as3d_down == 2 && osh->as3d_base == 0 && osh->w == 1024 && osh->h == 1024 && osh->levels == 1 && made_ci.extent.width == 1024 && made_ci.extent.height == 1024 && made_ci.mipLevels == 1);
    assert(made_ci.format == VK_FORMAT_R8G8B8A8_UNORM && made_nlist == 2 && ncreate == c + 1 && ndown == nd9 + 1 && down_level == 0 && down_layer == 0 && down_steps == 2 && down_vk == VK_FORMAT_R8G8B8A8_UNORM && down_fmt == 0x25);
    assert(nev == 3 && ev[0].op == 'B' && ev[1].op == 'P' && ev[2].op == 'U' && up_src == SCRATCH_BUF && up_dst == osh->img && up_n == 1 && up_r[0].imageExtent.width == 1024 && up_r[0].imageExtent.height == 1024 && up_r[0].imageSubresource.mipLevel == 0);
    assert(ii.imageView != dummy_last && last_view.image == osh->img && last_view.subresourceRange.levelCount == 1 && !nred);
    assert(logged("texture 4096x4096 (1 levels, nvn format 0x25) read as a 3D image: none of its levels fits the device's 3D images of its format (up to 2048x2048) within the 12 MB cap: its 3D copy is its level 0 (4096x4096) halved 2 times on the CPU from guest storage (1024x1024)", NULL));
    submission(); use(one, NVN_TEXTURE_TARGET_2D); cur_tex.mem = guest; ii = bind3d(0); assert(nev == 0 && ndown == nd9 + 1);
    g_tex_frame++; submission(); use(one, NVN_TEXTURE_TARGET_2D); cur_tex.mem = guest; ii = bind3d(0); assert(nev == 0 && ndown == nd9 + 1);   // (not the GPU's: nothing at a present)
    one->cgen++; submission(); use(one, NVN_TEXTURE_TARGET_2D); cur_tex.mem = guest; ii = bind3d(0); assert(ndown == nd9 + 2 && copies_since(0) == 0 && ev[nev - 1].op == 'U');
    one->gpu_w = 1; one->cgen++; submission(); use(one, NVN_TEXTURE_TARGET_2D); cur_tex.mem = guest; ii = bind3d(0);
    assert(ii.imageView == dummy_last && ndown == nd9 + 2 && nred == 1 && strstr(last_log(), "(no 3D copy of it: it could not be downscaled on the CPU from guest storage (none the CPU reads, or the GPU wrote it))"));
    //     4096x4096 of 2 levels (its level 1 over the cap): its level 1 halved once, 1024x1024
    vkimg_t *big2 = image2d(4096, 4096, 2, 4096ull * 4096 * 4 * 5 / 4); use(big2, NVN_TEXTURE_TARGET_2D); cur_tex.mem = guest; cur_tex.L.size = sizeof guest; submission(); ii = bind3d(0);
    assert(big2->as3d && big2->as3d->as3d_base == 1 && big2->as3d->as3d_down == 1 && made_ci.extent.width == 1024 && down_level == 1 && down_steps == 1 && ii.imageView != dummy_last && nred == 1);
    //     the game's: a 4096x2048 BC3 one of one level on a device with no 3D image of BC formats: decoded and halved once, 2048x1024 RGBA8 (8 MB)
    refuse_fmt = VK_FORMAT_BC3_UNORM_BLOCK;
    vkimg_t *b5 = bcimg(4096, 2048, 1); b5->nvn_format = 0x44; b5->fmt = VK_FORMAT_BC3_UNORM_BLOCK; use(b5, NVN_TEXTURE_TARGET_2D); cur_tex.d.format = 0x44; cur_tex.mem = guest; cur_tex.L.size = sizeof guest;
    submission(); ii = bind3d(0);
    assert(b5->as3d && b5->as3d->as3d_down == 1 && b5->as3d->nvn_format == 0x25 && made_ci.format == VK_FORMAT_R8G8B8A8_UNORM && made_ci.extent.width == 2048 && made_ci.extent.height == 1024 && !made_nlist);
    assert(down_fmt == 0x44 && down_vk == VK_FORMAT_R8G8B8A8_UNORM && down_steps == 1 && down_level == 0 && ev[2].op == 'U' && up_r[0].imageExtent.width == 2048 && ii.imageView != dummy_last && nred == 1);
    assert(logged("texture 4096x2048 (1 levels, nvn format 0x44) read as a 3D image: none of its levels fits the device's 3D images of the decoded format (up to 2048x2048) within the 12 MB cap: its 3D copy is its level 0 (4096x2048) halved 1 times on the CPU from guest storage, decoded (2048x1024)", NULL));
    refuse_fmt = 0;
    //     the layer its view starts at: a 2D array's layer 1
    vkimg_t *arr9 = image2d(4096, 4096, 1, 2ull * 4096 * 4096 * 4); arr9->layers = 2; arr9->vtype = VK_IMAGE_VIEW_TYPE_2D_ARRAY; arr9->target = NVN_TEXTURE_TARGET_2D_ARRAY;
    use(arr9, NVN_TEXTURE_TARGET_2D_ARRAY); cur_tex.mem = guest; cur_tex.L.size = sizeof guest; static view_t v9; v9.set_layers = 1; v9.min_layer = 1; v9.nlayers = 1; cur_view = &v9; submission(); ii = bind3d_id(0, 10677); cur_view = NULL;
    assert(arr9->as3d && down_layer == 1 && arr9->as3d->as3d_layer == 1 && ii.imageView != dummy_last);
    //     what still has no copy, with the reason: no guest storage (case 7), the GPU's content, an integer format (no average a sampler reads), a depth texture
    vkimg_t *gw9 = image2d(4096, 4096, 1, 4096ull * 4096 * 4); gw9->gpu_w = 1; use(gw9, NVN_TEXTURE_TARGET_2D); cur_tex.mem = guest; submission(); ii = bind3d(0);
    assert(!gw9->as3d && gw9->as3d_no == 6 && ii.imageView == dummy_last && nred == 2);
    vkimg_t *ui9 = image2d(4096, 4096, 1, 4096ull * 4096 * 4); ui9->nvn_format = 0x27; ui9->fmt = VK_FORMAT_R8G8B8A8_UINT; ui9->fmt2 = VK_FORMAT_UNDEFINED; use(ui9, NVN_TEXTURE_TARGET_2D); cur_tex.d.format = 0x27; cur_tex.mem = guest; submission(); ii = bind3d(0);
    assert(!ui9->as3d && ui9->as3d_no == 7 && nred == 3 && strstr(last_log(), "(no 3D copy of it: larger than the device's 3D images or the 12 MB cap at each of its levels, and the CPU has no box filter for its format (integer, packed, or another host format))"));
    vkimg_t *dp9 = depthimg(0x32, VK_FORMAT_D16_UNORM, 4096, 4096, 1, 32u << 20); use(dp9, NVN_TEXTURE_TARGET_2D); cur_tex.d.format = 0x32; cur_tex.mem = guest; submission(); ii = bind3d(0);
    assert(!dp9->as3d && dp9->as3d_no == 1 && nred == 4 && strstr(last_log(), "and a depth texture (none is downscaled)"));
    //     the CPU's read refused (its storage refused by the deswizzle): the dummy, tried again at the next read
    down_refuse = 1; vkimg_t *rf9 = image2d(4096, 4096, 1, 4096ull * 4096 * 4); use(rf9, NVN_TEXTURE_TARGET_2D); cur_tex.mem = guest; submission(); ii = bind3d(0);
    assert(rf9->as3d && ii.imageView == dummy_last && nred == 5 && strstr(last_log(), "it could not be downscaled on the CPU"));
    down_refuse = 0; use(rf9, NVN_TEXTURE_TARGET_2D); cur_tex.mem = guest; submission(); ii = bind3d(0); assert(ii.imageView != dummy_last);
    int q8 = nquery; vkimg_t *big3 = image2d(2048, 1537, 1, (12u << 20) + 4096); use(big3, NVN_TEXTURE_TARGET_2D); submission(); ii = bind3d(0);
    assert(!big3->as3d && big3->as3d_no == 6 && nquery == q8 + 1);   // (case 7's: no guest storage)
    //     an image that goes takes its shape copy with it
    VkImage qimg = sq2d->shp[4]->img; fi = nfreed_img; img_drop(sq2d); int gone = 0; for (int i = fi; i < nfreed_img; i++) gone |= freed_img[i] == qimg; assert(gone);
    //     and every shape's: the 3D texture's 2D and 1D copies both
    VkImage t3a = s2->img, t3b = s1->img; fi = nfreed_img; img_drop(t3d); int ga = 0, gb = 0; for (int i = fi; i < nfreed_img; i++) { ga |= freed_img[i] == t3a; gb |= freed_img[i] == t3b; } assert(ga && gb);
    img_drop(big); img_drop(cap); img_drop(no); img_drop(mip); img_drop(arr); img_drop(barr); img_drop(ms); img_drop(cube); img_drop(carr); img_drop(st); img_drop(vol); img_drop(late); img_drop(off);
    img_drop(sm); img_drop(d24); img_drop(casc); img_drop(dzr); img_drop(d24b); img_drop(s8); img_drop(dst);
    img_drop(ca); img_drop(l1); img_drop(la); img_drop(rc); img_drop(bc); img_drop(bd); img_drop(r1); img_drop(ra); img_drop(p2); img_drop(pa); img_drop(pc); img_drop(dq); img_drop(nsq); img_drop(sq); img_drop(fr); img_drop(st3d);
    img_drop(dflt); img_drop(b2); img_drop(b1); img_drop(bd1);
    img_drop(wide); img_drop(tall); img_drop(w7); img_drop(b3); img_drop(b4); img_drop(one); img_drop(big2); img_drop(big3); img_drop(dw); img_drop(l4);
    img_drop(cap2); img_drop(b5); img_drop(arr9); img_drop(gw9); img_drop(ui9); img_drop(dp9); img_drop(rf9);
    assert(!g_views.n); free(g_views.keys); free(g_views.vals);
    puts("3D copies of 1D, 2D and cube textures and arrays (from the first level the device's 3D images hold), and copies in another shape for 1D, 2D and cube bindings: made, copied, bound, copied again, freed, refused with the reason");
    return 0;
}
'''


@unittest.skipUnless(shutil.which('cc'), 'host C compiler required')
class Tex3DCopy(unittest.TestCase):
    def test_3d_binding_over_2d_texture_reads_its_3d_copy(self):
        tex = csrc.read('nxnative/dm/android/gfx_vk_tex.c')
        exe = csrc.unit('nxnative/dm/android/gfx_vk_exec.c')
        header = csrc.read('nxnative/dm/android/gfx_vk.h')
        code = STUBS.replace('@RED_ONCE@', next(line for line in header.splitlines() if line.startswith('#define VKRED_ONCE(')).replace('LOG(', 'capture('))
        code = code.replace('@FMT@', csrc.between(header, 'typedef struct { VkFormat vk;', 'const vkfmt_t *vk_fmt', 'gfx_vk.h'))
        code = code.replace('@IMG@', csrc.between(header, 'typedef struct vkimg vkimg_t;', 'vkimg_t *vk_tex(', 'gfx_vk.h'))
        code = code.replace('@BIND@', csrc.between(header, 'typedef struct __attribute__((packed)) { uint8_t kind, desc, dim, flags;', '_Static_assert(sizeof(dmsv_bind)', 'gfx_vk.h'))
        code = code.replace('@DUMMY@', next(line for line in header.splitlines() if line.startswith('enum { VK_DUMMY_FLOAT')))
        code += csrc.between(tex, 'static unsigned layers_of(', '// storage key:', 'gfx_vk_tex.c')
        code += csrc.function(tex, 'static VkFormat srgb_twin(', 'gfx_vk_tex.c')
        code += 'static void vk_tex_view_drop_all(vkimg_t *im);\n'
        code += csrc.function(tex, 'static void alias_unlink(', 'gfx_vk_tex.c')
        code += csrc.between(tex, '// an image an image keeps of its own', 'static void img_evict(', 'gfx_vk_tex.c')
        code += csrc.between(tex, '// -- texel buffer rows: kinds and formats', '// -- end of the texel buffer row kinds and formats --', 'gfx_vk_tex.c')   # (vk_depth_float_fmt)
        code += csrc.between(tex, 'typedef struct vview', '// ---------------- texture / sampler ID tables', 'gfx_vk_tex.c')
        code += csrc.between(exe, 'enum { TVC =', '// Reuse within a submission', 'gfx_vk_exec.c')
        code += MAIN
        with tempfile.TemporaryDirectory(prefix='nx2a_tex3d_') as d:
            src = Path(d) / 'tex3d.c'; src.write_text(code, encoding='utf-8'); binary = Path(d) / 'tex3d'
            build = subprocess.run(['cc', '-std=gnu11', '-O1', '-g', '-Wall', '-Wextra', '-Werror', '-Wno-missing-field-initializers', '-Wno-unused-function', '-Wno-unused-variable',
                                    '-Wno-unused-but-set-variable', '-Wno-misleading-indentation', '-I', str(ROOT), '-I', str(ROOT / 'nxnative/dm/gfx/nvn/include'),
                                    '-I', str(ROOT / 'nxnative/dm/third_party/vulkan-headers/include'), str(src), '-o', str(binary), '-pthread'], capture_output=True, text=True)
            self.assertEqual(build.returncode, 0, build.stdout + build.stderr)
            r = subprocess.run([str(binary)], capture_output=True, text=True, timeout=60)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)

    def test_every_cpu_side_fill_moves_the_content_generation(self):
        # the copy is taken again when cgen moved: each fill recorded on the CPU's side bumps it (the harness above stands in for them with cgen++)
        tex = csrc.read('nxnative/dm/android/gfx_vk_tex.c')
        for head in ('void vk_tex_prepare(VkCommandBuffer cb, vkimg_t *im) {', 'static void pkg_upload_(vkimg_t *im, const tex_t *t, const vkfmt_t *f, int track_writes) {',
                     'static void hf_copy(vkimg_t *im, const hbuf *b) {', 'static int lin_copy(vkimg_t *im, const tex_t *t, const vkfmt_t *f) {'):
            with self.subTest(fill=head):
                self.assertIn('im->cgen++', csrc.function(tex, head, 'gfx_vk_tex.c'))
        # the switch is read once a submission (x_read) and gates the 3D path in tex_desc_for
        exe = csrc.unit('nxnative/dm/android/gfx_vk_exec.c')
        self.assertIn('getenv("DM_VK_TEX3D_COPY")', csrc.function(exe, 'static void x_read(void) {', 'gfx_vk_exec.c'))
        self.assertIn('int as3d = !storage && b->dim == 2 && g_tex3d_copy;', csrc.function(exe, 'static int tex_desc_for(', 'gfx_vk_exec.c'))


if __name__ == '__main__':
    unittest.main()
