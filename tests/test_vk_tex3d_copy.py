"""A sampled binding that declares a 3D image over a 2D texture or a 2D array (gfx_vk_tex.c "3D reads of 2D textures"): the production tex_desc_for, view_misfit and
tex_view, compiled with Vulkan stubs that record what is made and recorded. The texture's 3D copy of depth 1 is made at the first read and copied in the upload
command buffer after a full barrier, its 3D view is bound (no typed dummy, no [RED] line); it is copied again after a fill on the CPU's side (cgen) and, for a
texture the GPU writes, once a present; it goes with the texture's image (img_drop). A 2D array (Romance of the Three Kingdoms 8 Remake's 1280x720 RGBA8 render
target of 5 layers under its grading pass's sampler3D) gives the layer its view starts at, copied again for a view of another layer ([RED] when two layers meet in
one upload command buffer). A layer over the 12 MB cap, one the device has no 3D image for, and the kinds the copy does not take (multisampled, cube, storage
bindings) keep the dummy and the [RED] line as before, which names the reason."""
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
static struct { VkDevice dev; VkPhysicalDevice pd; } V;
static uint64_t g_wseq, g_set_epoch = 1, g_x_logfs, g_tex_frame, g_up_gen = 1;
uint64_t g_tex_gen = 1;
static int g_var_now, g_tracing, g_tex3d_copy = 1;
static struct { struct { uint64_t key; } *sh[6]; } S;
static struct { uint64_t key; } vs_shader = {0xae839f0c53f1f54cull};
static const vkfmt_t RGBA8 = {.vk = VK_FORMAT_R8G8B8A8_UNORM, .kind = 1, .bpb = 4, .bw = 1, .bh = 1};
static const vkfmt_t *vk_fmt(int f) { (void)f; return &RGBA8; }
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
static VkImageCopy copy_r[32]; static uint32_t copy_n; static VkImage copy_src, copy_dst;
static void vkCmdCopyImage(VkCommandBuffer cb, VkImage s, VkImageLayout sl, VkImage d, VkImageLayout dl, uint32_t n, const VkImageCopy *r) {
    assert(sl == VK_IMAGE_LAYOUT_GENERAL && dl == VK_IMAGE_LAYOUT_GENERAL && n <= 32); note('C', cb, d); copy_src = s; copy_dst = d; copy_n = n; memcpy(copy_r, r, n * sizeof *r); }
static int fmt_refuse, nquery; static VkImageType query_type;
static VkResult vkGetPhysicalDeviceImageFormatProperties(VkPhysicalDevice pd, VkFormat f, VkImageType ty, VkImageTiling ti, VkImageUsageFlags u, VkImageCreateFlags fl, VkImageFormatProperties *o) {
    (void)pd; (void)f; (void)ti; (void)u; (void)fl; nquery++; query_type = ty; if (fmt_refuse) return VK_ERROR_FORMAT_NOT_SUPPORTED;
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
static void vkGetPhysicalDeviceFormatProperties(VkPhysicalDevice p, VkFormat f, VkFormatProperties *o) { (void)p; (void)f; *o = (VkFormatProperties){.optimalTilingFeatures = VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT}; }
static VkImageViewCreateInfo last_view; static int nview;
static VkResult vkCreateImageView(VkDevice d, const VkImageViewCreateInfo *ci, const VkAllocationCallbacks *a, VkImageView *out) {
    (void)d; (void)a; last_view = *ci; nview++;
    if (ci->pNext) { const VkImageViewUsageCreateInfo *u = ci->pNext; assert(!(u->usage & VK_IMAGE_USAGE_STORAGE_BIT) || ci->viewType != VK_IMAGE_VIEW_TYPE_3D); }   // (a 3D copy has no storage usage)
    *out = (VkImageView)++handles; return VK_SUCCESS; }
static VkImageView dummy_last; static int ndummy, dummy_dim, dummy_storage;
static VkImageView vk_dummy_view(int dim, int arr, int ms, int storage, int kind) { (void)arr; (void)ms; (void)kind; ndummy++; dummy_dim = dim; dummy_storage = storage; return dummy_last = (VkImageView)(uintptr_t)(50 + dim + 10 * storage); }
VkImageView vk_tex_view_as(const tex_t *t, const view_t *vw, int dim, int arrayed, int as_attachment, vkimg_t **img_out, VkFormat vfmt);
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
static void submission(void) { g_set_epoch++; nev = 0; g_up_gen++; }   // (the view cache holds within one; each has an upload command buffer of its own)
static int logged(const char *a, const char *b) { for (int i = 0; i < nlog && i < 64; i++) if (strstr(logs[i], a) && (!b || strstr(logs[i], b))) return 1; return 0; }
static int copies_since(int from) { int n = 0; for (int i = from; i < nev; i++) n += ev[i].op == 'C'; return n; }
int main(void) {
    S.sh[0] = (void *)&vs_shader;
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
    assert(!big->as3d && big->as3d_no && nquery == q && ncreate == c && ii.imageView == dummy_last && dummy_dim == 2 && !dummy_storage && g_desc_misfit == mis + 1);
    assert(nred == 1 && strstr(last_log(), "[RED] shader ae839f0c53f1f54c binding 3: texture id 10670") && strstr(last_log(), "view type (no 3D copy of it: its layer is over the 12 MB cap); a typed dummy instead"));
    submission(); ii = bind3d(0); assert(ii.imageView == dummy_last && nquery == q && ncreate == c && nred == 2);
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
    assert(!barr->as3d && ii.imageView == dummy_last && ncreate == c + 1 && nred == 2 && strstr(last_log(), "target 4 2048x2048x4") && strstr(last_log(), "(no 3D copy of it: its layer is over the 12 MB cap)"));
    // 11. kinds the copy does not take keep the dummy and the line, which says why: multisampled, a cube texture, a cube view of a 2D array; a storage binding (no copy tried)
    c = ncreate; nred = 0;
    vkimg_t *ms = image2d(8, 8, 1, 1024); ms->samples = 4; use(ms, NVN_TEXTURE_TARGET_2D_MULTISAMPLE); submission(); ii = bind3d(0);
    assert(!ms->as3d && ii.imageView == dummy_last && ncreate == c && nred == 1 && strstr(last_log(), "(no 3D copy of it: multisampled)"));
    vkimg_t *cube = image2d(8, 8, 1, 1536); cube->layers = 6; cube->vtype = VK_IMAGE_VIEW_TYPE_CUBE; cube->target = NVN_TEXTURE_TARGET_CUBEMAP; use(cube, NVN_TEXTURE_TARGET_CUBEMAP); submission(); ii = bind3d(0);
    assert(!cube->as3d && ii.imageView == dummy_last && ncreate == c && nred == 2 && strstr(last_log(), "(no 3D copy of it: a cube texture or view)"));
    vkimg_t *carr = image2d(8, 8, 1, 1536); carr->layers = 6; carr->vtype = VK_IMAGE_VIEW_TYPE_2D_ARRAY; use(carr, NVN_TEXTURE_TARGET_2D_ARRAY);
    static view_t vc; vc.set_target = 1; vc.target = NVN_TEXTURE_TARGET_CUBEMAP; cur_view = &vc; submission(); ii = bind3d(0); cur_view = NULL;
    assert(!carr->as3d && ii.imageView == dummy_last && ncreate == c && nred == 3 && strstr(last_log(), "(no 3D copy of it: a cube texture or view)"));
    vkimg_t *st = image2d(8, 8, 1, 256); use(st, NVN_TEXTURE_TARGET_2D); submission(); ii = bind3d(1);
    assert(!st->as3d && ii.imageView == dummy_last && dummy_storage && ncreate == c && nred == 4 && !strstr(last_log(), "no 3D copy"));   // (its writes would go to the copy)
    // 12. a real 3D texture: its own 3D view, no copy
    vkimg_t *vol = image2d(8, 8, 1, 1024); vol->d = 4; vol->vtype = VK_IMAGE_VIEW_TYPE_3D; vol->target = NVN_TEXTURE_TARGET_3D; use(vol, NVN_TEXTURE_TARGET_3D); submission(); ii = bind3d(0);
    assert(!vol->as3d && ncreate == c && last_view.image == vol->img && last_view.viewType == VK_IMAGE_VIEW_TYPE_3D && ii.imageView != dummy_last && nred == 4);
    // 13. a texture with no content yet (never prepared): the copy is prepared and bound as zeros, and filled at the next read once the texture is
    vkimg_t *late = image2d(8, 8, 1, 256); late->layout = VK_IMAGE_LAYOUT_UNDEFINED; use(late, NVN_TEXTURE_TARGET_2D); submission(); ii = bind3d(0);
    assert(late->as3d && copies_since(0) == 0 && late->as3d->layout == VK_IMAGE_LAYOUT_GENERAL && ii.imageView != dummy_last);
    late->layout = VK_IMAGE_LAYOUT_GENERAL; late->cgen++; submission(); ii = bind3d(0); assert(copies_since(0) == 1 && copy_src == late->img);
    // 14. DM_VK_TEX3D_COPY=0: the dummy as before, nothing made; outside a submission nothing can be recorded, so no copy is made either
    g_tex3d_copy = 0; c = ncreate; vkimg_t *off = image2d(8, 8, 1, 256); use(off, NVN_TEXTURE_TARGET_2D); submission(); ii = bind3d(0);
    assert(!off->as3d && ii.imageView == dummy_last && ncreate == c); g_tex3d_copy = 1;
    sub_open = 0; submission(); ii = bind3d(0); assert(!off->as3d && ii.imageView == dummy_last && ncreate == c && strstr(last_log(), "(no 3D copy of it: no submission is open)")); sub_open = 1;
    img_drop(big); img_drop(cap); img_drop(no); img_drop(mip); img_drop(arr); img_drop(barr); img_drop(ms); img_drop(cube); img_drop(carr); img_drop(st); img_drop(vol); img_drop(late); img_drop(off);
    assert(!g_views.n); free(g_views.keys); free(g_views.vals);
    puts("3D copies of 2D textures and 2D array layers: made, copied, bound, copied again, freed, refused with the reason");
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
