// Android port, Vulkan backend: formats, textures, views, samplers and the texture / sampler ID tables (see gfx_vk.h).
//   A texture object's image is found by its storage: textures over the same pool, offset and description share one image (as nvn_mtl.m's storage-sharing
//   table), which is how a render target and the texture a later pass samples it through meet. A packaged texture (packaged layout, CPU-written) is filled
//   from the guest's block-linear bytes (nvn_deswizzle on the CPU into scratch memory, copied in by the upload command buffer) and filled again when the
//   dirty-page tracker saw a write to its pages; any other texture is the GPU's (render targets, images), filled only by GPU work.
//   Version 1 keeps every image in VK_IMAGE_LAYOUT_GENERAL after its first use, ordered by whole-pipeline barriers.
#include "gfx_vk.h"
#include "nvn_tex.h"
#include "../gfx/tex/nvn_deswizzle.h"
#include "nvn_hmap.h"
#include <string.h>
#include <math.h>
#include "../gfx/tex/nvn_bc.h"

int nvn_dirty_since_span(const void *span, const void *addr, size_t len, uint64_t stamp);
const void *nvn_dirty_span(const void *addr, size_t len);
void nvn_dirty_protect(const void *addr, size_t len); void nvn_dirty_release(const void *addr, size_t len); uint64_t nvn_dirty_released(void); int nvn_dirty_runs(void);
uint64_t nvn_dirty_now(void);

// ---------------- formats ----------------
enum { K_NONE, K_FLOAT, K_INT, K_SINT };
typedef struct { uint16_t vk; uint8_t noalpha, rb, kind; } fent;   // vk: VkFormat (16 bits suffice for the core formats; ASTC / packed extras computed)
#define F(v) {v, 0, 0, K_FLOAT}
#define FX(v) {v, 1, 0, K_FLOAT}
#define U(v) {v, 0, 0, K_INT}
#define UX(v) {v, 1, 0, K_INT}
#define I(v) {v, 0, 0, K_SINT}
#define IX(v) {v, 1, 0, K_SINT}
static const fent FT[0x9D] = {
    [0x01] = F(VK_FORMAT_R8_UNORM), F(VK_FORMAT_R8_SNORM), U(VK_FORMAT_R8_UINT), I(VK_FORMAT_R8_SINT),
    [0x05] = F(VK_FORMAT_R16_SFLOAT), F(VK_FORMAT_R16_UNORM), F(VK_FORMAT_R16_SNORM), U(VK_FORMAT_R16_UINT), I(VK_FORMAT_R16_SINT),
    [0x0A] = F(VK_FORMAT_R32_SFLOAT), U(VK_FORMAT_R32_UINT), I(VK_FORMAT_R32_SINT),
    [0x0D] = F(VK_FORMAT_R8G8_UNORM), F(VK_FORMAT_R8G8_SNORM), U(VK_FORMAT_R8G8_UINT), I(VK_FORMAT_R8G8_SINT),
    [0x11] = F(VK_FORMAT_R16G16_SFLOAT), F(VK_FORMAT_R16G16_UNORM), F(VK_FORMAT_R16G16_SNORM), U(VK_FORMAT_R16G16_UINT), I(VK_FORMAT_R16G16_SINT),
    [0x16] = F(VK_FORMAT_R32G32_SFLOAT), U(VK_FORMAT_R32G32_UINT), I(VK_FORMAT_R32G32_SINT),
    // 0x19-0x24 three-component formats: not sampleable on mobile GPUs (vertex input only, see vk_vertex_format)
    [0x25] = F(VK_FORMAT_R8G8B8A8_UNORM), F(VK_FORMAT_R8G8B8A8_SNORM), U(VK_FORMAT_R8G8B8A8_UINT), I(VK_FORMAT_R8G8B8A8_SINT),
    [0x29] = F(VK_FORMAT_R16G16B16A16_SFLOAT), F(VK_FORMAT_R16G16B16A16_UNORM), F(VK_FORMAT_R16G16B16A16_SNORM), U(VK_FORMAT_R16G16B16A16_UINT), I(VK_FORMAT_R16G16B16A16_SINT),
    [0x2E] = F(VK_FORMAT_R32G32B32A32_SFLOAT), U(VK_FORMAT_R32G32B32A32_UINT), I(VK_FORMAT_R32G32B32A32_SINT),
    [0x31] = U(VK_FORMAT_S8_UINT), F(VK_FORMAT_D16_UNORM), F(VK_FORMAT_X8_D24_UNORM_PACK32), F(VK_FORMAT_D32_SFLOAT), F(VK_FORMAT_D24_UNORM_S8_UINT), F(VK_FORMAT_D32_SFLOAT_S8_UINT),
    [0x37] = FX(VK_FORMAT_R8G8B8A8_SRGB), F(VK_FORMAT_R8G8B8A8_SRGB),
    // NVN packed names run from low bits to high bits; Vulkan PACK16 names
    // run from high bits to low bits. RGB565 has R in bits 0..4, B in 11..15.
    [0x39] = F(VK_FORMAT_A4B4G4R4_UNORM_PACK16), FX(VK_FORMAT_A1B5G5R5_UNORM_PACK16_KHR), F(VK_FORMAT_A1B5G5R5_UNORM_PACK16_KHR), F(VK_FORMAT_B5G6R5_UNORM_PACK16),
    [0x3D] = F(VK_FORMAT_A2B10G10R10_UNORM_PACK32), U(VK_FORMAT_A2B10G10R10_UINT_PACK32), F(VK_FORMAT_B10G11R11_UFLOAT_PACK32), F(VK_FORMAT_E5B9G9R9_UFLOAT_PACK32),
    [0x41] = F(VK_FORMAT_BC1_RGB_UNORM_BLOCK), F(VK_FORMAT_BC1_RGBA_UNORM_BLOCK), F(VK_FORMAT_BC2_UNORM_BLOCK), F(VK_FORMAT_BC3_UNORM_BLOCK),
             F(VK_FORMAT_BC1_RGB_SRGB_BLOCK), F(VK_FORMAT_BC1_RGBA_SRGB_BLOCK), F(VK_FORMAT_BC2_SRGB_BLOCK), F(VK_FORMAT_BC3_SRGB_BLOCK),
    [0x49] = F(VK_FORMAT_BC4_UNORM_BLOCK), F(VK_FORMAT_BC4_SNORM_BLOCK), F(VK_FORMAT_BC5_UNORM_BLOCK), F(VK_FORMAT_BC5_SNORM_BLOCK),
             F(VK_FORMAT_BC7_UNORM_BLOCK), F(VK_FORMAT_BC7_SRGB_BLOCK), F(VK_FORMAT_BC6H_SFLOAT_BLOCK), F(VK_FORMAT_BC6H_UFLOAT_BLOCK),
    // *_UI2F / *_I2F: integer storage read as float without normalization = Vulkan's scaled formats
    [0x51] = F(VK_FORMAT_R8_USCALED), F(VK_FORMAT_R8_SSCALED), F(VK_FORMAT_R16_USCALED), F(VK_FORMAT_R16_SSCALED), U(VK_FORMAT_R32_UINT), I(VK_FORMAT_R32_SINT),
    [0x57] = F(VK_FORMAT_R8G8_USCALED), F(VK_FORMAT_R8G8_SSCALED), F(VK_FORMAT_R16G16_USCALED), F(VK_FORMAT_R16G16_SSCALED), U(VK_FORMAT_R32G32_UINT), I(VK_FORMAT_R32G32_SINT),
    [0x63] = F(VK_FORMAT_R8G8B8A8_USCALED), F(VK_FORMAT_R8G8B8A8_SSCALED), F(VK_FORMAT_R16G16B16A16_USCALED), F(VK_FORMAT_R16G16B16A16_SSCALED), U(VK_FORMAT_R32G32B32A32_UINT), I(VK_FORMAT_R32G32B32A32_SINT),
    [0x69] = F(VK_FORMAT_A2B10G10R10_SNORM_PACK32), I(VK_FORMAT_A2B10G10R10_SINT_PACK32), F(VK_FORMAT_A2B10G10R10_USCALED_PACK32), F(VK_FORMAT_A2B10G10R10_SSCALED_PACK32),
    [0x6D] = FX(VK_FORMAT_R8G8B8A8_UNORM), FX(VK_FORMAT_R8G8B8A8_SNORM), UX(VK_FORMAT_R8G8B8A8_UINT), IX(VK_FORMAT_R8G8B8A8_SINT),
    [0x71] = FX(VK_FORMAT_R16G16B16A16_SFLOAT), FX(VK_FORMAT_R16G16B16A16_UNORM), FX(VK_FORMAT_R16G16B16A16_SNORM), UX(VK_FORMAT_R16G16B16A16_UINT), IX(VK_FORMAT_R16G16B16A16_SINT),
    [0x76] = FX(VK_FORMAT_R32G32B32A32_SFLOAT), UX(VK_FORMAT_R32G32B32A32_UINT), IX(VK_FORMAT_R32G32B32A32_SINT),
    [0x95] = F(VK_FORMAT_R5G6B5_UNORM_PACK16), FX(VK_FORMAT_A1R5G5B5_UNORM_PACK16), F(VK_FORMAT_A1R5G5B5_UNORM_PACK16), F(VK_FORMAT_R5G5B5A1_UNORM_PACK16),
    [0x99] = FX(VK_FORMAT_B8G8R8A8_UNORM), F(VK_FORMAT_B8G8R8A8_UNORM), FX(VK_FORMAT_B8G8R8A8_SRGB), F(VK_FORMAT_B8G8R8A8_SRGB),
};
static vkfmt_t g_fmt[0x9D]; static uint8_t g_fmt_done[0x9D];
// BC decoded on the CPU: what each BC format decodes into (dec 1 BC1 RGB, 2 BC1, 3 BC2, 4 BC3, 5 / 6 BC4 unsigned / signed, 7 / 8 BC5, 9 / 10 BC6H unsigned / signed, 11 BC7)
static void bc_target(vkfmt_t *o) {
    int srgb = o->vk == VK_FORMAT_BC1_RGB_SRGB_BLOCK || o->vk == VK_FORMAT_BC1_RGBA_SRGB_BLOCK || o->vk == VK_FORMAT_BC2_SRGB_BLOCK || o->vk == VK_FORMAT_BC3_SRGB_BLOCK || o->vk == VK_FORMAT_BC7_SRGB_BLOCK;
    VkFormat rgba = srgb ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_R8G8B8A8_UNORM;
    switch (o->vk) {
    case VK_FORMAT_BC1_RGB_UNORM_BLOCK: case VK_FORMAT_BC1_RGB_SRGB_BLOCK: o->dec = 1; o->vk = rgba; o->dbpp = 4; break;
    case VK_FORMAT_BC1_RGBA_UNORM_BLOCK: case VK_FORMAT_BC1_RGBA_SRGB_BLOCK: o->dec = 2; o->vk = rgba; o->dbpp = 4; break;
    case VK_FORMAT_BC2_UNORM_BLOCK: case VK_FORMAT_BC2_SRGB_BLOCK: o->dec = 3; o->vk = rgba; o->dbpp = 4; break;
    case VK_FORMAT_BC3_UNORM_BLOCK: case VK_FORMAT_BC3_SRGB_BLOCK: o->dec = 4; o->vk = rgba; o->dbpp = 4; break;
    case VK_FORMAT_BC4_UNORM_BLOCK: o->dec = 5; o->vk = VK_FORMAT_R8_UNORM; o->dbpp = 1; break;
    case VK_FORMAT_BC4_SNORM_BLOCK: o->dec = 6; o->vk = VK_FORMAT_R8_SNORM; o->dbpp = 1; break;
    case VK_FORMAT_BC5_UNORM_BLOCK: o->dec = 7; o->vk = VK_FORMAT_R8G8_UNORM; o->dbpp = 2; break;
    case VK_FORMAT_BC5_SNORM_BLOCK: o->dec = 8; o->vk = VK_FORMAT_R8G8_SNORM; o->dbpp = 2; break;
    case VK_FORMAT_BC6H_UFLOAT_BLOCK: o->dec = 9; o->vk = VK_FORMAT_R16G16B16A16_SFLOAT; o->dbpp = 8; break;
    case VK_FORMAT_BC6H_SFLOAT_BLOCK: o->dec = 10; o->vk = VK_FORMAT_R16G16B16A16_SFLOAT; o->dbpp = 8; break;
    default: o->dec = 11; o->vk = rgba; o->dbpp = 4; break;   // BC7
    }
}
// Decodes BC blocks (rows of whole blocks pitch bytes apart, (h + 3) / 4 rows a slice, z slices) into w x h x z texels of f->vk, rows of w * f->dbpp bytes
static void bc_decode(const vkfmt_t *f, const uint8_t *src, size_t pitch, uint32_t w, uint32_t h, uint32_t z, uint8_t *dst) {
    // Retain the renderer's tight-output interface; the shared decoder also
    // accepts explicit row/slice pitches and buffer bounds for copy paths.
    static const uint8_t formats[] = {0, 0x41, 0x42, 0x43, 0x44, 0x49, 0x4a, 0x4b, 0x4c, 0x50, 0x4f, 0x4d};
    if (!w || !h || !z || !f->dbpp || h > UINT32_MAX - 3 || f->dec >= sizeof formats || !formats[f->dec])
        die("[vk] invalid CPU BC decode dimensions or format");
    size_t rows = (h + 3) / 4;
    if (pitch > SIZE_MAX / rows || pitch * rows > SIZE_MAX / z ||
        (size_t)w > SIZE_MAX / f->dbpp || (size_t)w * f->dbpp > SIZE_MAX / h ||
        (size_t)w * f->dbpp * h > SIZE_MAX / z) die("[vk] CPU BC decode size overflow");
    size_t row = (size_t)w * f->dbpp, slice = pitch * rows;
    if (nvn_bc_decode(formats[f->dec], w, h, z, src, slice * z, pitch, slice,
                      dst, row * h * z, row, row * h)) die("[vk] invalid CPU BC decode layout");
}
void vk_bc_decode(const vkfmt_t *f, const uint8_t *src, size_t pitch, uint32_t w, uint32_t h, uint32_t z, uint8_t *dst) { bc_decode(f, src, pitch, w, h, z, dst); }
static pthread_mutex_t g_fmt_mu = PTHREAD_MUTEX_INITIALIZER;
const vkfmt_t *vk_fmt(int f) {
    if (f <= 0 || f >= 0x9D) return NULL;
    if (__atomic_load_n(&g_fmt_done[f], __ATOMIC_ACQUIRE)) return g_fmt[f].kind ? &g_fmt[f] : NULL;   // made already: no lock (the replay looks formats up for every texture it binds)
    pthread_mutex_lock(&g_fmt_mu);
    if (!g_fmt_done[f]) {
        vkfmt_t *o = &g_fmt[f]; memset(o, 0, sizeof *o);
        fent e = FT[f];
        if (f >= 0x79 && f <= 0x94) { int k = (f - 0x79) % 14; e = (fent){(uint16_t)(VK_FORMAT_ASTC_4x4_UNORM_BLOCK + 2 * k + (f >= 0x87)), 0, 0, K_FLOAT}; }
        if (e.vk) {
            int bw, bh; o->bpb = (uint8_t)nvn_fmt_bpb(f, &bw, &bh); o->bw = (uint8_t)bw; o->bh = (uint8_t)bh;
            o->vk = (VkFormat)(e.vk == (uint16_t)VK_FORMAT_A1B5G5R5_UNORM_PACK16_KHR ? VK_FORMAT_A1B5G5R5_UNORM_PACK16_KHR : e.vk);
            // RGBA4 (0x39): its VkFormat (1000340001) does not fit the table's 16 bits either, and the truncated 64033 is no format at all. Star Ocean First Departure R
            // rasterizes all its UI text on the CPU into a 1024x512 RGBA4 linear render target: the image made in the invalid format sampled as flat half-transparent black,
            // so every string was a dark box. Upstream restores the full value where the profile sets DM_VK_FMT_4444=1; this fork has restored it for every game since
            // 3c3a0d45, so here it is on unless DM_VK_FMT_4444=0, and only where the device samples it (Vulkan 1.3 or VK_EXT_4444_formats)
            if (f == 0x39) {
                static int fix = -1; if (fix < 0) { const char *x = getenv("DM_VK_FMT_4444"); fix = !x || atoi(x) != 0; }
                VkFormatProperties fp; vkGetPhysicalDeviceFormatProperties(V.pd, VK_FORMAT_A4B4G4R4_UNORM_PACK16, &fp);
                if (fix && (fp.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT)) o->vk = VK_FORMAT_A4B4G4R4_UNORM_PACK16;
                else if (fix) VKLOG("[RED] texture format 0x39 (RGBA4): the device cannot sample VK_FORMAT_A4B4G4R4_UNORM_PACK16 (optimal features %#x)", (unsigned)fp.optimalTilingFeatures);
            }
            if (f == 0x33) {   // DEPTH24: X8_D24 where the device renders to it, else D32
                VkFormatProperties fp; vkGetPhysicalDeviceFormatProperties(V.pd, VK_FORMAT_X8_D24_UNORM_PACK32, &fp);
                if (!(fp.optimalTilingFeatures & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT)) o->vk = VK_FORMAT_D32_SFLOAT;
            }
            if (f == 0x31) {   // STENCIL8 alone: a combined format where the device has no S8 attachments
                VkFormatProperties fp; vkGetPhysicalDeviceFormatProperties(V.pd, VK_FORMAT_S8_UINT, &fp);
                if (!(fp.optimalTilingFeatures & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT)) o->vk = VK_FORMAT_D24_UNORM_S8_UINT;
            }
            o->depth = f >= 0x32 && f <= 0x36; o->stencil = f == 0x31 || f == 0x35 || f == 0x36 || (f == 0x31);
            o->compressed = o->bw > 1 || o->bh > 1;
            o->is_int = e.kind == K_INT || e.kind == K_SINT; o->is_sint = e.kind == K_SINT; o->kind = 1;
            o->swz = (VkComponentMapping){VK_COMPONENT_SWIZZLE_IDENTITY, VK_COMPONENT_SWIZZLE_IDENTITY, VK_COMPONENT_SWIZZLE_IDENTITY, e.noalpha ? VK_COMPONENT_SWIZZLE_ONE : VK_COMPONENT_SWIZZLE_IDENTITY};
            if (o->compressed && o->vk >= VK_FORMAT_BC1_RGB_UNORM_BLOCK && o->vk <= VK_FORMAT_BC7_SRGB_BLOCK && !V.has_bc) {
                // no BC on the device (the Adreno 618 / 619 drivers of 2021, 512.530): an uncompressed image the CPU decodes into (bc_decode), 4 to 8 times the memory
                VkFormat bc = o->vk; bc_target(o); o->compressed = 0;
                VKLOG("texture format %#x (VkFormat %d): the device has no BC textures, decoded on the CPU into VkFormat %d", f, bc, o->vk);
            }
            if (o->vk >= VK_FORMAT_ASTC_4x4_UNORM_BLOCK && o->vk <= VK_FORMAT_ASTC_12x12_SRGB_BLOCK && !V.has_astc) {
                o->kind = 0;   // said once per format: these textures went missing with nothing in the log
                VKLOG("[RED] texture format %#x (VkFormat %d) needs ASTC (textureCompressionASTC_LDR), which the device lacks: textures in it are not drawn", f, o->vk);
            }
        }
        __atomic_store_n(&g_fmt_done[f], 1, __ATOMIC_RELEASE);   // published once complete
    }
    pthread_mutex_unlock(&g_fmt_mu);
    return g_fmt[f].kind ? &g_fmt[f] : NULL;
}
static VkImageAspectFlags aspect_of(const vkfmt_t *f) {
    if (f->vk == VK_FORMAT_S8_UINT) return VK_IMAGE_ASPECT_STENCIL_BIT;
    if (f->depth || f->stencil) return VK_IMAGE_ASPECT_DEPTH_BIT | (f->vk == VK_FORMAT_D24_UNORM_S8_UINT || f->vk == VK_FORMAT_D32_SFLOAT_S8_UINT ? VK_IMAGE_ASPECT_STENCIL_BIT : 0);
    return VK_IMAGE_ASPECT_COLOR_BIT;
}

// ---------------- images ----------------
static unsigned layers_of(const nvn_texdesc *d) { return d->target == 4 || d->target == 9 ? (d->depth ? d->depth : 1) : d->target == 8 ? 6 : d->target == 3 ? (d->height ? d->height : 1) : 1; }
static VkImageViewType vtype_of(int target) {
    switch (target) {
    case 0: return VK_IMAGE_VIEW_TYPE_1D; case 3: return VK_IMAGE_VIEW_TYPE_1D_ARRAY; case 2: return VK_IMAGE_VIEW_TYPE_3D;
    case 4: case 6: return VK_IMAGE_VIEW_TYPE_2D_ARRAY; case 8: return VK_IMAGE_VIEW_TYPE_CUBE; case 9: return VK_IMAGE_VIEW_TYPE_CUBE_ARRAY;
    default: return VK_IMAGE_VIEW_TYPE_2D;
    }
}
// storage key: textures with the same pool, offset and description share one image
// Keep a storage-capable linear allocation for each mutable-format family.
// X and A formats have identical storage; each descriptor retains its own
// sampled alpha mapping and linear/sRGB conversion in its image view.
static NVNformat texture_backing_format(NVNformat format) {
    switch (format) {
        case NVN_FORMAT_RGBX8: case NVN_FORMAT_RGBX8_SRGB: case NVN_FORMAT_RGBA8_SRGB:
            return NVN_FORMAT_RGBA8;
        case NVN_FORMAT_BGRX8: case NVN_FORMAT_BGRX8_SRGB: case NVN_FORMAT_BGRA8_SRGB:
            return NVN_FORMAT_BGRA8;
        default: return format;
    }
}
typedef struct { uint64_t pool; int64_t off; nvn_texdesc d; uint8_t family; } akey;
_Static_assert(sizeof(akey) <= sizeof ((vkimg_t *)0)->key, "vkimg_t.key holds an akey");   // (an image's own key: evict_rt_variants)
static nvn_hmap g_by_key = {.klen = sizeof(akey)};     // akey → vkimg_t*
static nvn_hmap g_by_serial = {.klen = sizeof(uint64_t)};  // serial → vkimg_t* (images with no storage key: no pool memory)
static pthread_mutex_t g_img_mu = PTHREAD_MUTEX_INITIALIZER;
// Each owning key remains unique. Exact descriptions win, including packaged/plain
// peers. A family admits a metadata peer only after that exact format has joined;
// metadata then closes membership, while existing aliases keep their shared data.
static unsigned texture_family_bit(NVNformat format) {
    switch (format) {
    case NVN_FORMAT_RGBA8: case NVN_FORMAT_BGRA8: return 1;
    case NVN_FORMAT_RGBA8_SRGB: case NVN_FORMAT_BGRA8_SRGB: return 2;
    case NVN_FORMAT_RGBX8: case NVN_FORMAT_BGRX8: return 4;
    case NVN_FORMAT_RGBX8_SRGB: case NVN_FORMAT_BGRX8_SRGB: return 8;
    default: return 0;
    }
}
// g_img_mu held. On a miss, k selects the sole owning key of the new image.
static vkimg_t *texture_storage_lookup(akey *k, const tex_t *t) {
    vkimg_t *im = nvn_hm_get(&g_by_key, k); if (im) return im;
    unsigned bit = texture_family_bit(t->d.format);
    if (!bit || !t->mem || (t->pool->flags & NVN_MEMORY_POOL_FLAGS_VIRTUAL) || t->d.samples > 1 ||
        (t->d.target != NVN_TEXTURE_TARGET_2D && t->d.target != NVN_TEXTURE_TARGET_2D_ARRAY) ||
        (t->d.flags & (NVN_TEXTURE_FLAGS_LINEAR | NVN_TEXTURE_FLAGS_LINEAR_RENDER_TARGET))) return NULL;
    akey family = *k; family.family = 1; family.d.format = texture_backing_format(t->d.format);
    int metadata = t->has_layout || t->has_pkg_data;
    im = nvn_hm_get(&g_by_key, &family);
    if (im && ((im->family_formats & bit) || (!metadata && !im->family_closed))) {
        im->family_formats |= bit; if (metadata) im->family_closed = 1;
        return im;
    }
    if (!im && !metadata) *k = family;
    return NULL;
}
// The sRGB / UNORM twin of a format (the one reinterpretation games make of uncompressed colour targets), VK_FORMAT_UNDEFINED when it has none
static VkFormat srgb_twin(VkFormat f) {
    switch (f) {
    case VK_FORMAT_R8G8B8A8_UNORM: return VK_FORMAT_R8G8B8A8_SRGB; case VK_FORMAT_R8G8B8A8_SRGB: return VK_FORMAT_R8G8B8A8_UNORM;
    case VK_FORMAT_B8G8R8A8_UNORM: return VK_FORMAT_B8G8R8A8_SRGB; case VK_FORMAT_B8G8R8A8_SRGB: return VK_FORMAT_B8G8R8A8_UNORM;
    case VK_FORMAT_A8B8G8R8_UNORM_PACK32: return VK_FORMAT_A8B8G8R8_SRGB_PACK32; case VK_FORMAT_A8B8G8R8_SRGB_PACK32: return VK_FORMAT_A8B8G8R8_UNORM_PACK32;
    default: return VK_FORMAT_UNDEFINED;
    }
}
// the uint (sint) format of a texel size, for a storage view that reads or writes the raw bits of a float or unorm texture (gfx_vk_exec.c tex_desc_for). VK_FORMAT_UNDEFINED
// when the size has none, or the device cannot store into that format
VkFormat vk_int_fmt(uint32_t bytes, int sint) {
    VkFormat f;
    switch (bytes) {
    case 1: f = sint ? VK_FORMAT_R8_SINT : VK_FORMAT_R8_UINT; break;
    case 2: f = sint ? VK_FORMAT_R16_SINT : VK_FORMAT_R16_UINT; break;
    case 4: f = sint ? VK_FORMAT_R32_SINT : VK_FORMAT_R32_UINT; break;
    case 8: f = sint ? VK_FORMAT_R32G32_SINT : VK_FORMAT_R32G32_UINT; break;
    case 16: f = sint ? VK_FORMAT_R32G32B32A32_SINT : VK_FORMAT_R32G32B32A32_UINT; break;
    default: return VK_FORMAT_UNDEFINED;
    }
    VkFormatProperties fp; vkGetPhysicalDeviceFormatProperties(V.pd, f, &fp);
    return fp.optimalTilingFeatures & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT ? f : VK_FORMAT_UNDEFINED;
}
// DM_VK_UBWC (start-up, bits): 1, uncompressed colour images get a format list (their format and its sRGB twin) instead of a free MUTABLE_FORMAT, which Adreno
// needs to keep UBWC framebuffer compression; views in another format then use the image's own (vk_tex_view). 2, depth / stencil images are made without
// MUTABLE_FORMAT and EXTENDED_USAGE (their views always take the image's own format). Unicorn Overlord on an Adreno 730: 1 cut GPU time by 35-40%. Both are the
// default (3): Super Mario Bros. Wonder's world map on the Adreno 830 took 8.7-8.9 ms of GPU a frame instead of 11.8, the same picture (1 alone: 9.5-10.0 ms).
// Xenoblade Chronicles 3's field took 22.9-23.0 ms against 23.0-23.6 (its own shading dominates), with clouds in every frame of a sky turn and no idle flicker;
// Graveyard Keeper 2, Advance Wars and DKCR drew the same pictures. A colour view in another format than the image's and its twin is logged [RED] (vk_tex_view):
// such a game wants DM_VK_UBWC=2 in its profile. 4 (off by default): with 1, colour images flagged as images also list the uint and the sint format of their texel
// size, for storage views that read or write their raw bits (tex_desc_for). A cross-class list may make Adreno / Turnip drop UBWC on those images, which was not
// measured, so only a profile that needs it turns it on (DM_VK_UBWC=7); without it such a view falls back to the image's own format (vk_tex_view_as)
static int ubwc_mode(void) { static int v = -1; if (v < 0) { const char *e = getenv("DM_VK_UBWC"); v = e ? atoi(e) : 3; } return v; }
static vkimg_t *img_new(const tex_t *t, const vkfmt_t *f) {
    vkimg_t *im = calloc(1, sizeof *im);
    const nvn_texdesc *d = &t->d;
    im->w = d->width ? d->width : 1; im->h = d->target == 0 || d->target == 3 ? 1 : (d->height ? d->height : 1);
    im->d = d->target == 2 ? (d->depth ? d->depth : 1) : 1; im->layers = layers_of(d);
    im->levels = d->levels ? d->levels : 1; im->samples = d->samples > 1 ? d->samples : 1; im->target = d->target; im->nvn_format = d->format;
    im->fmt = f->vk; im->vtype = vtype_of(d->target); im->aspect = aspect_of(f);
    VkFormatProperties fp; vkGetPhysicalDeviceFormatProperties(V.pd, f->vk, &fp);
    VkImageUsageFlags u = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    if (fp.optimalTilingFeatures & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT) u |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    if (fp.optimalTilingFeatures & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT) u |= VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
    if ((d->flags & NVN_TEXTURE_FLAGS_IMAGE) && (fp.optimalTilingFeatures & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT)) u |= VK_IMAGE_USAGE_STORAGE_BIT;
    // a block-compressed texture can be drawn into through a view in the uncompressed format of its block size (Mario Kart 8 Deluxe writes BC3 blocks into its
    // reflection cubemaps through RGBA32UI views): with EXTENDED_USAGE the image may carry a usage its own format lacks, and an attachment view needs it on the image
    if (f->compressed && !f->dec && (f->bpb == 16 || f->bpb == 8)) { VkFormatProperties up; vkGetPhysicalDeviceFormatProperties(V.pd, f->bpb == 16 ? VK_FORMAT_R32G32B32A32_UINT : VK_FORMAT_R32G32_UINT, &up);
        if (up.optimalTilingFeatures & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT) u |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT; }
    VkImageCreateInfo ci = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, NULL,
        // a square single-sample 2D array with at least six layers too: shaders read one as a cube (Pokémon Legends: Arceus's reflection probes; the view was refused by the validation layer without the flag)
        VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT | VK_IMAGE_CREATE_EXTENDED_USAGE_BIT | (d->target == 8 || d->target == 9 || (d->target == 4 && im->layers >= 6 && im->w == im->h && im->samples <= 1) ? VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT : 0) |
        (d->target == 2 ? VK_IMAGE_CREATE_2D_ARRAY_COMPATIBLE_BIT : 0) | (f->compressed ? VK_IMAGE_CREATE_BLOCK_TEXEL_VIEW_COMPATIBLE_BIT : 0),
        d->target == 2 ? VK_IMAGE_TYPE_3D : d->target == 0 || d->target == 3 ? VK_IMAGE_TYPE_1D : VK_IMAGE_TYPE_2D, f->vk,
        {im->w, im->h, im->d}, im->levels, im->layers, (VkSampleCountFlagBits)im->samples, VK_IMAGE_TILING_OPTIMAL, u, VK_SHARING_MODE_EXCLUSIVE, 0, NULL, VK_IMAGE_LAYOUT_UNDEFINED};
    if (im->samples > 1) ci.flags &= ~(VkImageCreateFlags)VK_IMAGE_CREATE_2D_ARRAY_COMPATIBLE_BIT;
    VkFormat fl[4] = {f->vk, srgb_twin(f->vk), 0, 0}; uint32_t nfl = fl[1] ? 2 : 1;
    VkImageFormatListCreateInfo fli = {VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO, NULL, nfl, fl};
    if (!f->compressed && (ubwc_mode() & (im->aspect == VK_IMAGE_ASPECT_COLOR_BIT ? 1 : 2))) {   // (a depth format has no twin: a list of itself, no MUTABLE_FORMAT)
        im->fixed_fmt = 1; im->fmt2 = fl[1]; ci.pNext = &fli;
        // a colour image flagged as an image may be stored into as integers (a shader declares r32ui over an RGBA8 texture, FINAL FANTASY TACTICS' UI composite:
        // tex_desc_for): with DM_VK_UBWC bit 4, its list takes the uint and the sint format of its texel size, which a storage view in them then may use
        if ((ubwc_mode() & 4) && (d->flags & NVN_TEXTURE_FLAGS_IMAGE) && im->aspect == VK_IMAGE_ASPECT_COLOR_BIT) {   // (DM_VK_UBWC bit 4)
            im->fmt_cls[0] = vk_int_fmt(f->bpb, 0); im->fmt_cls[1] = vk_int_fmt(f->bpb, 1);
            if (im->fmt_cls[0]) fl[nfl++] = im->fmt_cls[0];
            if (im->fmt_cls[1]) fl[nfl++] = im->fmt_cls[1];
            fli.viewFormatCount = nfl; }
        ci.flags &= ~(VkImageCreateFlags)VK_IMAGE_CREATE_EXTENDED_USAGE_BIT; if (nfl == 1) ci.flags &= ~(VkImageCreateFlags)VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
    }
    im->usage = ci.usage; im->cflags = ci.flags;
    VkResult r = vkCreateImage(V.dev, &ci, NULL, &im->img);
    if (r && f->compressed && (ci.usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT)) {   // the driver refused the attachment usage on a compressed image: as before, without it
        VKRED_ONCE(96, "compressed image format %#x refused colour-attachment usage (%d): created without it", d->format, r);
        ci.usage &= ~(VkImageUsageFlags)VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT; im->usage = ci.usage; r = vkCreateImage(V.dev, &ci, NULL, &im->img); }
    if (r) { VKRED_ONCE(10, "vkCreateImage failed (%d): %ux%ux%u format %#x (vk %d) target %d levels %u layers %u samples %u", r, im->w, im->h, im->d, d->format, f->vk, d->target, im->levels, im->layers, im->samples); free(im); return NULL; }
    VkMemoryRequirements req; vkGetImageMemoryRequirements(V.dev, im->img, &req);
    im->vk_bytes = req.size;
    if ((ci.usage & (VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT)) && im->w >= 256) { static int n; if (n++ < 16)   // UBWC check: a compressed target takes room for its metadata
        VKLOG("target %ux%u format %d%s: %llu bytes", im->w, im->h, f->vk, im->fixed_fmt ? " (format-listed)" : "", (unsigned long long)req.size); }
    VkDeviceSize moff;
    if (!(im->mem = vk_image_memory(&req, vk_mem_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT), &moff, &im->sub))) {
        VKRED_ONCE(11, "image memory allocation failed (%llu bytes)", (unsigned long long)req.size); vkDestroyImage(V.dev, im->img, NULL); free(im); return NULL; }
    VKCHK(vkBindImageMemory(V.dev, im->img, im->mem, moff));
    im->layout = VK_IMAGE_LAYOUT_UNDEFINED;
    return im;
}
void vk_tex_prepare(VkCommandBuffer cb, vkimg_t *im) {
    if (im->layout == VK_IMAGE_LAYOUT_GENERAL) return;
    VkImageMemoryBarrier b = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, NULL, 0, VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL,
        VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, im->img, {im->aspect, 0, VK_REMAINING_MIP_LEVELS, 0, VK_REMAINING_ARRAY_LAYERS}};
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0, NULL, 1, &b);
    im->layout = VK_IMAGE_LAYOUT_GENERAL; im->cgen++;   // (its first content: a 3D copy of it is taken again, as3d_get)
    // A new image's contents are undefined in Vulkan, where new Switch memory reads 0 (nxnative's Metal backend zeroes new textures too). Xenoblade Chronicles 3's water keeps
    // a texture that builds on its previous frame: made again by the switch to docked mode, it started from leftover memory, and blocks of it stayed on the water from then on.
    // So an image starts as zeros, before an upload or a draw replaces them. Block-compressed images can't be cleared; they are always uploaded
    const vkfmt_t *f = vk_fmt(im->nvn_format);
    if (!(im->usage & VK_IMAGE_USAGE_TRANSFER_DST_BIT) || (f && f->compressed)) return;
    VkImageSubresourceRange r = {im->aspect, 0, VK_REMAINING_MIP_LEVELS, 0, VK_REMAINING_ARRAY_LAYERS};
    if (im->aspect & (VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT)) { VkClearDepthStencilValue z = {0, 0}; vkCmdClearDepthStencilImage(cb, im->img, VK_IMAGE_LAYOUT_GENERAL, &z, 1, &r); }
    else { VkClearColorValue z = {{0, 0, 0, 0}}; vkCmdClearColorImage(cb, im->img, VK_IMAGE_LAYOUT_GENERAL, &z, 1, &r); }
    VkMemoryBarrier mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, NULL, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT};
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &mb, 0, NULL, 0, NULL);
}
// Upload a packaged texture from guest memory: each level and layer deswizzled into scratch memory, copied in by the upload command buffer.
// A texture of a sparse virtual pool (hle_nvn.c: OCTOPATH TRAVELER streams each texture into a virtual pool of its own and maps its tiles from physical pools) has no memory at its
// address on Android: private memory cannot be aliased on Linux (darwin_compat.c vm_remap), so its bytes are read through the pool's page table (nvn_sparse_copy, unmapped pages as 0)
// and uploaded again when a mapping in its range changes or the CPU writes a physical page behind it (nvn_sparse_since), as the Mac's replay does
int nvn_sparse_pool(const void *pool); uint64_t nvn_sparse_gen(void); uint64_t nvn_sparse_copy(const void *pool, void *dst, uint64_t a, uint64_t n);
int nvn_sparse_since(const void *pool, uint64_t a, uint64_t n, uint64_t gen, uint64_t stamp); void nvn_sparse_protect(const void *pool, uint64_t a, uint64_t n);
static int sparse_tex(const tex_t *t) { return t->pool && nvn_sparse_pool(t->pool); }
uint64_t g_pkg_n, g_pkg_bytes, g_pkg_ns;   // packaged texture uploads: count, bytes, CPU time (the replay's per-frame line)
uint64_t g_pkg_part_ns[5];   // of g_pkg_ns: write protection, hash, scratch memory, deswizzle (or linear copy), BC decode (DM_VK_PROF_SLOW's slow replay line)
static uint64_t pkg_now(void) { struct timespec a; clock_gettime(CLOCK_MONOTONIC, &a); return (uint64_t)a.tv_sec * 1000000000ull + (uint64_t)a.tv_nsec; }
static void pkg_upload_(vkimg_t *im, const tex_t *t, const vkfmt_t *f, int track_writes);
// FNV-1a over 8-byte words in four interleaved lanes (differently seeded), folded at the end: one multiply chain hashed 7 GB/s on the Retroid Pocket Nova's
// big cores, four 18 GB/s (Super Mario Bros. Wonder's course start hashes ~80 MB of new textures in one frame). Only compared with itself within a run (vk_tex)
static uint64_t pkg_hash(const uint8_t *m, size_t n) {
    const uint64_t P = 1099511628211ull; uint64_t a = 1469598103934665603ull, b = a ^ 1, c = a ^ 2, d = a ^ 3; size_t i = 0;
    for (; i + 32 <= n; i += 32) { uint64_t w[4]; memcpy(w, m + i, 32); a = (a ^ w[0]) * P; b = (b ^ w[1]) * P; c = (c ^ w[2]) * P; d = (d ^ w[3]) * P; }
    for (; i + 8 <= n; i += 8) { uint64_t w; memcpy(&w, m + i, 8); a = (a ^ w) * P; }
    for (; i < n; i++) b = (b ^ m[i]) * P;
    return (((a ^ b) * P ^ c) * P ^ d) * P;
}
static void pkg_upload(vkimg_t *im, const tex_t *t, const vkfmt_t *f, int track_writes) {
    struct timespec a, b; clock_gettime(CLOCK_MONOTONIC, &a);
    pkg_upload_(im, t, f, track_writes);
    clock_gettime(CLOCK_MONOTONIC, &b); g_pkg_ns += (uint64_t)((b.tv_sec - a.tv_sec) * 1000000000ll + (b.tv_nsec - a.tv_nsec)); g_pkg_n++; g_pkg_bytes += t->L.size;
}
static void pkg_upload_(vkimg_t *im, const tex_t *t, const vkfmt_t *f, int track_writes) {
    { static int n; const char *e = getenv("DM_VK_LOG_UPLOADS"); if (e && atoi(e) && n < 60) { n++;   // which packaged textures are (re-)uploaded
        VKLOG("upload: serial %llu %ux%ux%u nvn format %#x (vk %d) target %d levels %u layers %u flags %#x stride %u size %llu mem %p, tileH*100+pkg_block_h %d%s",
              (unsigned long long)t->serial, t->d.width, t->d.height, t->d.depth, t->d.format, f->vk, t->d.target, im->levels, im->layers, t->d.flags, t->d.stride, (unsigned long long)t->L.size,
              (const void *)t->mem, (int)t->L.tileH * 100 + t->d.pkg_block_h, im->packaged > 1 ? " (again)" : ""); } }
    if (track_writes && im->packaged < 100) im->packaged++;
    VkCommandBuffer cb = vk_upload_cmd(); im->cgen++;
    if (im->layout != VK_IMAGE_LAYOUT_GENERAL) vk_tex_prepare(cb, im);
    const uint8_t *mem = t->mem; uint8_t *copy = NULL;
    if ((im->pkg_sparse = sparse_tex(t))) {   // through the page table (see above); its physical pages stay protected, so no sweep releases them (pkg_mem NULL)
        im->pkg_vgen = nvn_sparse_gen(); nvn_sparse_protect(t->pool, (uint64_t)(uintptr_t)t->mem, t->L.size); im->pkg_stamp = nvn_dirty_now(); im->pkg_seen = im->pkg_stamp;
        im->pkg_span = NULL; im->pkg_mem = NULL; im->pkg_len = 0; im->pkg_released = 0;
        if (!(copy = malloc(t->L.size))) return;
        uint64_t miss = nvn_sparse_copy(t->pool, copy, (uint64_t)(uintptr_t)t->mem, t->L.size); mem = copy;
        { static int n; const char *e = getenv("DM_VK_LOG_SPARSE"); if (e && atoi(e) && n < 400) { n++;   // which sparse textures are read, and how much of them was not mapped yet
            VKLOG("sparse upload: serial %llu %ux%ux%u format %#x levels %u flags %#x size %#llx mem %p pool %p tileH %u: %#llx bytes not mapped%s", (unsigned long long)t->serial, t->d.width, t->d.height,
                  t->d.depth, t->d.format, im->levels, t->d.flags, (unsigned long long)t->L.size, (const void *)t->mem, t->pool, t->L.tileH, (unsigned long long)miss, im->packaged > 1 ? " (again)" : ""); } }
    } else if (track_writes) {
        uint64_t t0 = pkg_now();
        nvn_dirty_protect(t->mem, t->L.size);
        im->pkg_stamp = nvn_dirty_now(); im->pkg_span = nvn_dirty_span(t->mem, t->L.size); im->pkg_seen = im->pkg_stamp;
        uint64_t t1 = pkg_now(); g_pkg_part_ns[0] += t1 - t0;
        im->pkg_mem = t->mem; im->pkg_len = t->L.size; im->pkg_released = 0; im->pkg_hash = pkg_hash(t->mem, t->L.size);
        g_pkg_part_ns[1] += pkg_now() - t1;
    }
    int linear = (t->d.flags & (NVN_TEXTURE_FLAGS_LINEAR | NVN_TEXTURE_FLAGS_LINEAR_RENDER_TARGET)) != 0;
    unsigned bw = f->bw ? f->bw : 1, bh = f->bh ? f->bh : 1, bpb = f->bpb;
    if (!bpb) { free(copy); VKRED_ONCE(12, "packaged texture format %#x has no block size", t->d.format); return; }
    for (unsigned lv = 0; lv < im->levels; lv++) {
        uint32_t w = im->w >> lv ? im->w >> lv : 1, h = im->h >> lv ? im->h >> lv : 1, z = im->d >> lv ? im->d >> lv : 1;
        uint32_t bx = (w + bw - 1) / bw, by = (h + bh - 1) / bh; size_t pitch = (size_t)bx * bpb, slab = pitch * by * z;
        for (unsigned ly = 0; ly < im->layers; ly++) {
            uint64_t t0 = pkg_now();
            VkBuffer sb; VkDeviceSize so; uint8_t *blocks = f->dec ? malloc(slab) : NULL, *dst = blocks ? blocks : vk_scratch(slab, 16, &sb, &so);
            if (f->dec && !blocks) { free(copy); return; }
            uint64_t t1 = pkg_now(); g_pkg_part_ns[2] += t1 - t0;
            if (linear) {   // linear storage: rows of the texture's stride, one level, one layer
                size_t stride = t->d.stride ? t->d.stride : pitch;
                for (uint32_t y = 0; y < by * z; y++) memcpy(dst + y * pitch, mem + (size_t)y * stride, pitch);
            } else if (nvn_deswizzle(&t->d, lv, ly, mem, dst, pitch)) { free(blocks); free(copy); VKRED_ONCE(13, "deswizzle refused texture format %#x target %d", t->d.format, t->d.target); return; }
            uint64_t t2 = pkg_now(); g_pkg_part_ns[3] += t2 - t1;
            if (blocks) { dst = vk_scratch((size_t)w * h * z * f->dbpp, 16, &sb, &so); bc_decode(f, blocks, pitch, w, h, z, dst); free(blocks); g_pkg_part_ns[4] += pkg_now() - t2; }   // (BC the device lacks)
            VkBufferImageCopy r = {so, 0, 0, {im->aspect & VK_IMAGE_ASPECT_COLOR_BIT ? VK_IMAGE_ASPECT_COLOR_BIT : VK_IMAGE_ASPECT_DEPTH_BIT, lv, ly, 1}, {0, 0, 0}, {w, h, z}};
            vkCmdCopyBufferToImage(cb, sb, im->img, VK_IMAGE_LAYOUT_GENERAL, 1, &r);
        }
    }
    free(copy);
}
// ---- small textures read on the CPU (pure helpers: no Vulkan object, tests/test_vk_small_tex.py compiles this block) ----
static float vkt_half(uint16_t h) {   // IEEE half to float
    int e = (h >> 10) & 31; uint32_t m = h & 1023;
    float f = e == 0 ? ldexpf((float)m, -24) : e == 31 ? (m ? NAN : INFINITY) : ldexpf((float)(m | 1024), e - 25);
    return h & 0x8000 ? -f : f;
}
// A colour texture whose every texel has the same FIRST component, as a float in [0, 1] (1: yes, *out set; 0: no or not decidable). Romance of the Three Kingdoms 8 Remake binds
// its small default colour textures (white 8x8 / 1x1 cube / 1x1) to shadow-map slots that a depth comparison reads; on the Switch the sampler takes a texel's first component as
// the depth, so a white default is depth 1.0 (lit), where Vulkan cannot compare against a colour view at all (tex_desc_for binds a depth image of that value instead).
// Level 0 of every layer is deswizzled from the guest's block-linear storage (nvn_deswizzle: the padding bytes inside it are never looked at) and the first component's raw bits
// compared, so the other channels (alpha 0 or 255, say) do not matter. Only uncompressed UNORM / float formats of 1 to 4 components, single-sample, block-linear, at most 64 KB
int vk_tex_value_bits(const nvn_texdesc *d, const void *mem, uint64_t size, VkFormat vk, unsigned bpb, float *out) {
    unsigned cb, kind, want;   // bytes of a component, how to read it (0 unorm, 1 half, 2 float), the texel's bytes
    switch (vk) {
    case VK_FORMAT_R8_UNORM: cb = 1; kind = 0; want = 1; break;
    case VK_FORMAT_R8G8_UNORM: cb = 1; kind = 0; want = 2; break;
    case VK_FORMAT_R8G8B8A8_UNORM: cb = 1; kind = 0; want = 4; break;
    case VK_FORMAT_R16_UNORM: cb = 2; kind = 0; want = 2; break;
    case VK_FORMAT_R16_SFLOAT: cb = 2; kind = 1; want = 2; break;
    case VK_FORMAT_R16G16_SFLOAT: cb = 2; kind = 1; want = 4; break;
    case VK_FORMAT_R16G16B16A16_SFLOAT: cb = 2; kind = 1; want = 8; break;
    case VK_FORMAT_R32_SFLOAT: cb = 4; kind = 2; want = 4; break;
    case VK_FORMAT_R32G32_SFLOAT: cb = 4; kind = 2; want = 8; break;
    case VK_FORMAT_R32G32B32A32_SFLOAT: cb = 4; kind = 2; want = 16; break;
    default: return 0;
    }
    if (!d || !mem || !out || bpb != want || size == 0 || size > 65536) return 0;
    if ((d->flags & (NVN_TEXTURE_FLAGS_LINEAR | NVN_TEXTURE_FLAGS_LINEAR_RENDER_TARGET | NVN_TEXTURE_FLAGS_SPARSE)) || d->samples > 1) return 0;
    switch (d->target) { case 0: case 1: case 3: case 4: case 7: case 8: case 9: break; default: return 0; }   // (not 3D, multisampled or a buffer)
    nvn_texlayout L; nvn_tex_layout(d, &L);
    if (L.bpb != bpb || L.size > size) return 0;   // (the storage must hold what the layout says)
    uint64_t layers = layers_of(d), w = d->width ? d->width : 1, h = d->target == 0 || d->target == 3 ? 1 : (d->height ? d->height : 1);
    uint64_t pitch = w * bpb, per = pitch * h;
    if (!layers || per * layers > size) return 0;   // (texels cannot outnumber the storage)
    uint8_t *lin = malloc((size_t)(per * layers)); if (!lin) return 0;
    int ok = 1;
    for (uint64_t ly = 0; ly < layers && ok; ly++) if (nvn_deswizzle(d, 0, (unsigned)ly, mem, lin + ly * per, (size_t)pitch)) ok = 0;
    for (uint64_t ly = 0; ly < layers && ok; ly++) for (uint64_t y = 0; y < h && ok; y++) for (uint64_t x = 0; x < w; x++)
        if (memcmp(lin + ly * per + y * pitch + x * bpb, lin, cb)) { ok = 0; break; }
    float v = 0;
    if (ok) {
        if (kind == 0) { uint32_t u = lin[0]; if (cb == 2) u |= (uint32_t)lin[1] << 8; v = (float)u / (cb == 2 ? 65535.0f : 255.0f); }
        else if (kind == 1) { uint16_t hv; memcpy(&hv, lin, 2); v = vkt_half(hv); }
        else memcpy(&v, lin, 4);
        if (v != v) ok = 0; else v = v < 0 ? 0 : v > 1 ? 1 : v;
    }
    free(lin);
    if (ok) *out = v;
    return ok;
}
// -- texel buffer rows: kinds and formats (tests/test_vk_tbuf_2d_copy.py and test_vk_tex3d_copy.py compile these too) --
// Whether a fetch through a texture's header has a row 0 of level 0 to read as a buffer (vk_tbuf_view_2d): 1D, 2D, 3D, their arrays, a rectangle, a cube or a cube array, single-sample.
// Romance of the Three Kingdoms 8 Remake's vertex shader d07ed992f95ff00f fetches slot 2 as a texel buffer where the game leaves a 1x1 RGBA8 3D texture bound (nvn target 2). An integer
// 1D fetch (TLDS 1D, how a buffer is read) through such a header most likely reads texel (x, 0) of slice 0 / layer 0 / face 0, as it reads (x, 0) of a 2D one (an assumption from how the
// texture unit takes the header, as for the 2D rows below: not measured on the hardware). A multisampled texture has no one texel at (x, 0) (which sample?), a buffer texture is a buffer
int vk_tex_row_kind(const nvn_texdesc *d) {
    if (d->samples > 1) return 0;
    switch (d->target) { case 0: case 1: case 2: case 3: case 4: case 7: case 8: case 9: return 1; default: return 0; }   // (not 2D_MULTISAMPLE(_ARRAY) 5 / 6, BUFFER 10)
}
// The formats whose channels the CPU maps (vk_swz_texels): every channel of one size, in R, G, B, A order (bgr: B, G, R, A in memory). n: their components, cb: a component's bytes,
// one: ONE's bits, out: the four-component format of the same component type, R, G, B, A, a mapped row is written in (a component the mapping takes from G, B or A of a format that
// lacks it reads 0, 0, 1, as Vulkan fills a format's missing components). Packed formats are not mapped. srgb: an 8-bit sRGB format, which no device has a texel buffer of; its
// row is written as the sampler reads it, linear values, in R16G16B16A16_SFLOAT (R, G and B decoded from sRGB, A as UNORM; vk_srgb_halves). Romance of the Three Kingdoms 8 Remake's
// d07ed992f95ff00f fetches slots 0 and 2 as texel buffers over a 2048x1024 RGBA8 texture (nvn 0x25) that a view of another format of its texel size reads with a mapping: of those, the
// sRGB views (0x37, 0x38 over RGBA8; 0x9b, 0x9c over BGRA8) and the packed ones (0x3d to 0x40) were not in this table ([RED] "not one whose channels the CPU maps", build 1.0.1-20,
// which did not name the view's format: tbuf_desc_for's line now does), and an sRGB view is by far the more common of the two
typedef struct { VkFormat vk, out; uint8_t n, cb; uint32_t one; uint8_t bgr, srgb; } swz_fmt;
static const swz_fmt SWZ_FMTS[] = {
    {VK_FORMAT_R8_UNORM, VK_FORMAT_R8G8B8A8_UNORM, 1, 1, 0xff}, {VK_FORMAT_R8G8_UNORM, VK_FORMAT_R8G8B8A8_UNORM, 2, 1, 0xff}, {VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_R8G8B8A8_UNORM, 4, 1, 0xff},
    {VK_FORMAT_R8_SNORM, VK_FORMAT_R8G8B8A8_SNORM, 1, 1, 0x7f}, {VK_FORMAT_R8G8_SNORM, VK_FORMAT_R8G8B8A8_SNORM, 2, 1, 0x7f}, {VK_FORMAT_R8G8B8A8_SNORM, VK_FORMAT_R8G8B8A8_SNORM, 4, 1, 0x7f},
    {VK_FORMAT_R8_UINT, VK_FORMAT_R8G8B8A8_UINT, 1, 1, 1}, {VK_FORMAT_R8G8_UINT, VK_FORMAT_R8G8B8A8_UINT, 2, 1, 1}, {VK_FORMAT_R8G8B8A8_UINT, VK_FORMAT_R8G8B8A8_UINT, 4, 1, 1},
    {VK_FORMAT_R8_SINT, VK_FORMAT_R8G8B8A8_SINT, 1, 1, 1}, {VK_FORMAT_R8G8_SINT, VK_FORMAT_R8G8B8A8_SINT, 2, 1, 1}, {VK_FORMAT_R8G8B8A8_SINT, VK_FORMAT_R8G8B8A8_SINT, 4, 1, 1},
    {VK_FORMAT_R16_UNORM, VK_FORMAT_R16G16B16A16_UNORM, 1, 2, 0xffff}, {VK_FORMAT_R16G16_UNORM, VK_FORMAT_R16G16B16A16_UNORM, 2, 2, 0xffff}, {VK_FORMAT_R16G16B16A16_UNORM, VK_FORMAT_R16G16B16A16_UNORM, 4, 2, 0xffff},
    {VK_FORMAT_R16_SNORM, VK_FORMAT_R16G16B16A16_SNORM, 1, 2, 0x7fff}, {VK_FORMAT_R16G16_SNORM, VK_FORMAT_R16G16B16A16_SNORM, 2, 2, 0x7fff}, {VK_FORMAT_R16G16B16A16_SNORM, VK_FORMAT_R16G16B16A16_SNORM, 4, 2, 0x7fff},
    {VK_FORMAT_R16_UINT, VK_FORMAT_R16G16B16A16_UINT, 1, 2, 1}, {VK_FORMAT_R16G16_UINT, VK_FORMAT_R16G16B16A16_UINT, 2, 2, 1}, {VK_FORMAT_R16G16B16A16_UINT, VK_FORMAT_R16G16B16A16_UINT, 4, 2, 1},
    {VK_FORMAT_R16_SINT, VK_FORMAT_R16G16B16A16_SINT, 1, 2, 1}, {VK_FORMAT_R16G16_SINT, VK_FORMAT_R16G16B16A16_SINT, 2, 2, 1}, {VK_FORMAT_R16G16B16A16_SINT, VK_FORMAT_R16G16B16A16_SINT, 4, 2, 1},
    {VK_FORMAT_R16_SFLOAT, VK_FORMAT_R16G16B16A16_SFLOAT, 1, 2, 0x3c00}, {VK_FORMAT_R16G16_SFLOAT, VK_FORMAT_R16G16B16A16_SFLOAT, 2, 2, 0x3c00}, {VK_FORMAT_R16G16B16A16_SFLOAT, VK_FORMAT_R16G16B16A16_SFLOAT, 4, 2, 0x3c00},
    {VK_FORMAT_R32_UINT, VK_FORMAT_R32G32B32A32_UINT, 1, 4, 1}, {VK_FORMAT_R32G32_UINT, VK_FORMAT_R32G32B32A32_UINT, 2, 4, 1}, {VK_FORMAT_R32G32B32A32_UINT, VK_FORMAT_R32G32B32A32_UINT, 4, 4, 1},
    {VK_FORMAT_R32_SINT, VK_FORMAT_R32G32B32A32_SINT, 1, 4, 1}, {VK_FORMAT_R32G32_SINT, VK_FORMAT_R32G32B32A32_SINT, 2, 4, 1}, {VK_FORMAT_R32G32B32A32_SINT, VK_FORMAT_R32G32B32A32_SINT, 4, 4, 1},
    {VK_FORMAT_R32_SFLOAT, VK_FORMAT_R32G32B32A32_SFLOAT, 1, 4, 0x3f800000u}, {VK_FORMAT_R32G32_SFLOAT, VK_FORMAT_R32G32B32A32_SFLOAT, 2, 4, 0x3f800000u}, {VK_FORMAT_R32G32B32A32_SFLOAT, VK_FORMAT_R32G32B32A32_SFLOAT, 4, 4, 0x3f800000u},
    {VK_FORMAT_B8G8R8A8_UNORM, VK_FORMAT_R8G8B8A8_UNORM, 4, 1, 0xff, 1},
    {VK_FORMAT_R8G8B8A8_SRGB, VK_FORMAT_R16G16B16A16_SFLOAT, 4, 1, 0x3c00, 0, 1}, {VK_FORMAT_B8G8R8A8_SRGB, VK_FORMAT_R16G16B16A16_SFLOAT, 4, 1, 0x3c00, 1, 1},   // (one: half 1.0)
};
static const swz_fmt *swz_fmt_of(VkFormat vk) { for (size_t i = 0; i < sizeof SWZ_FMTS / sizeof *SWZ_FMTS; i++) if (SWZ_FMTS[i].vk == vk) return &SWZ_FMTS[i]; return NULL; }
// The four-component format a mapped row of format vk is written in, and its texel's bytes; 0 where the CPU maps no channels of vk
int vk_swz_fmt(VkFormat vk, VkFormat *out, unsigned *bpt) { const swz_fmt *s = swz_fmt_of(vk); if (!s) return 0; *out = s->out; *bpt = s->srgb ? 8u : 4u * s->cb; return 1; }
// Whether a mapped row of format vk is written as linear values (an 8-bit sRGB format: halves through vk_srgb_halves), so even its plain mapping needs the mapping's row
int vk_swz_srgb(VkFormat vk) { const swz_fmt *s = swz_fmt_of(vk); return s && s->srgb; }
// The nearest half of a float (ties to even, as a GPU's conversion rounds; overflow to infinity, NaN kept a NaN)
uint16_t vkt_to_half(float f) {
    uint32_t x; memcpy(&x, &f, 4); uint16_t sign = (uint16_t)(x >> 16 & 0x8000); float a = fabsf(f);
    if (a != a) return sign | 0x7e00;
    if (a >= 65520.0f) return sign | 0x7c00;
    if (a < 6.103515625e-05f) return sign | (uint16_t)nearbyintf(a * 16777216.0f);   // (below 2^-14: subnormal, in units of 2^-24; 1024 is the least normal)
    int e; float m = frexpf(a, &e);   // a = m 2^e, m in [0.5, 1)
    uint32_t q = (uint32_t)nearbyintf(m * 2048.0f);   // (1024 to 2048: the implicit bit and 10 bits)
    if (q == 2048) { q = 1024; e++; }
    return sign | (uint16_t)((uint32_t)(e + 14) << 10 | (q - 1024));
}
// The linear values of an 8-bit component as halves: lut[k] the sRGB value k decoded (IEC 61966-2-1: k / 255 / 12.92 up to 0.04045, else ((k / 255 + 0.055) / 1.055)^2.4), lut[256 + k]
// k / 255 (an sRGB format's alpha, which is not encoded). The CPU maps sRGB rows by them (vk_swz_texels) and the GPU by the same table (stage_swz puts it beside the row for
// shaders/swzrow.comp), so both write the same bits
void vk_srgb_halves(uint16_t lut[512]) {
    for (int k = 0; k < 256; k++) {
        double c = k / 255.0, l = c <= 0.04045 ? c / 12.92 : pow((c + 0.055) / 1.055, 2.4);
        lut[k] = vkt_to_half((float)l); lut[256 + k] = vkt_to_half((float)c);
    }
}
// A format's components, as a read of it fills the others (4 where this table does not know it: every channel then counts)
int vk_swz_comps(VkFormat vk) { const swz_fmt *s = swz_fmt_of(vk); return s ? s->n : 4; }
// Whether a channel mapping (VK_COMPONENT_SWIZZLE_* values: IDENTITY 0 the component itself, ZERO 1, ONE 2, R 3 .. A 6) moves nothing in a format of n components, once a read fills
// the missing ones with G and B zero and A one: an R32F texture under (R, ZERO, ZERO, ONE) reads as itself, so its row needs no mapping (a texel buffer view has none)
int vk_swz_plain(const int sw[4], int n) {
    for (int c = 0; c < 4; c++) {
        int s = sw[c] ? sw[c] : 3 + c, v;   // what component c reads: 0..3 a component of the texel, 4 zero, 5 one
        if (s >= 3 && s <= 6) v = s - 3 < n ? s - 3 : s == 6 ? 5 : 4; else v = s == 2 ? 5 : 4;
        if (v != (c < n ? c : c == 3 ? 5 : 4)) return 0;
    }
    return 1;
}
// The mapping sw (as vk_swz_plain reads it) over format vk as moves of raw components: *nc components of *cb bytes a texel, ONE's bits *one, and *codes, 4 bits a component c
// of the mapped texel (at 4 * c): 0 to 3 the texel's component at that place in memory (R, G, B, A; a BGRA format's turned around), 4 zero, 5 one (ONE, or A of a format
// without one). The CPU maps by it (vk_swz_texels) and the GPU too (shaders/swzrow.comp, stage_swz), so both write the same bytes. 0: vk is not mapped
int vk_swz_codes(VkFormat vk, const int sw[4], unsigned *nc, unsigned *cb, uint32_t *one, uint32_t *codes) {
    const swz_fmt *s = swz_fmt_of(vk); if (!s) return 0;
    uint32_t k4 = 0;
    for (int c = 0; c < 4; c++) {
        int sel = sw[c] ? sw[c] : 3 + c, k = sel - 3;
        unsigned code = sel >= 3 && sel <= 6 && k < s->n ? (unsigned)(s->bgr && k < 3 ? 2 - k : k) : sel == 2 || sel == 6 ? 5u : 4u;   // (k: R, G, B, A; where it sits)
        k4 |= (uint32_t)code << (4 * c);
    }
    *nc = s->n; *cb = s->cb; *one = s->one; *codes = k4;
    return 1;
}
// n texels of format vk (src, packed) with the mapping sw applied (vk_swz_codes), into four-component texels of vk_swz_fmt's format (dst, packed): its components' bits moved, or an
// sRGB format's bytes as linear halves (vk_srgb_halves: R, G and B, the first three in memory, decoded; A as UNORM; ONE half 1.0). 0: vk is not mapped
int vk_swz_texels(VkFormat vk, const int sw[4], const uint8_t *src, uint32_t n, uint8_t *dst) {
    unsigned nc, cb; uint32_t one, codes;
    if (!vk_swz_codes(vk, sw, &nc, &cb, &one, &codes)) return 0;
    int srgb = vk_swz_srgb(vk); uint16_t lut[512]; if (srgb) vk_srgb_halves(lut);
    unsigned ib = nc * cb, ocb = srgb ? 2 : cb, ob = 4 * ocb;
    for (uint32_t i = 0; i < n; i++) {
        const uint8_t *in = src + (size_t)i * ib; uint8_t *out = dst + (size_t)i * ob;
        for (int c = 0; c < 4; c++) {
            unsigned code = codes >> (4 * c) & 15; uint32_t v = code == 5 ? one : 0;
            if (code < 4 && srgb) { uint16_t hv = lut[(code < 3 ? 0 : 256) + in[code]]; memcpy(out + c * 2, &hv, 2); }
            else if (code < 4) memcpy(out + c * cb, in + code * cb, cb);
            else memcpy(out + c * ocb, &v, ocb);   // (the low bytes: little-endian)
        }
    }
    return 1;
}
// What a depth image's depth aspect copies into (vkCmdCopyImageToBuffer: *bytes a texel, tightly packed) and the colour format that reads it as floats (*view): D16 as R16_UNORM, D32F
// (alone or with stencil) as R32_SFLOAT, D24 (X8_D24, D24_S8: the depth in a word's low 24 bits, the top 8 undefined) as R32_SFLOAT once d24float.comp made each word its float (*conv).
// Keyed by the image's own format (DEPTH24 is D32F on a device without X8_D24 attachments, vk_fmt). 0 for a format without depth (S8_UINT, a colour format)
int vk_depth_float_fmt(VkFormat host, VkFormat *view, unsigned *bytes, int *conv) {
    switch (host) {
    case VK_FORMAT_D16_UNORM: *view = VK_FORMAT_R16_UNORM; *bytes = 2; *conv = 0; return 1;
    case VK_FORMAT_D32_SFLOAT: case VK_FORMAT_D32_SFLOAT_S8_UINT: *view = VK_FORMAT_R32_SFLOAT; *bytes = 4; *conv = 0; return 1;
    case VK_FORMAT_X8_D24_UNORM_PACK32: case VK_FORMAT_D24_UNORM_S8_UINT: *view = VK_FORMAT_R32_SFLOAT; *bytes = 4; *conv = 1; return 1;
    default: return 0;
    }
}
// The box filter a 3D copy's downscale on the CPU takes for format vk (as3d_new, vk_tex_down2): 1 8-bit UNORM, 2 8-bit sRGB (R, G, B averaged as linear values, A as UNORM),
// 3 8-bit SNORM, 4 16-bit UNORM, 5 16-bit float, 6 32-bit float; *n components of *cb bytes. 0: none (integer formats, which have no average a sampler reads, packed, depth, ...)
int vk_tex_down_kind(VkFormat vk, unsigned *n, unsigned *cb) {
    switch (vk) {
    case VK_FORMAT_R8_UNORM: *n = 1; *cb = 1; return 1; case VK_FORMAT_R8G8_UNORM: *n = 2; *cb = 1; return 1;
    case VK_FORMAT_R8G8B8A8_UNORM: case VK_FORMAT_B8G8R8A8_UNORM: *n = 4; *cb = 1; return 1;
    case VK_FORMAT_R8G8B8A8_SRGB: case VK_FORMAT_B8G8R8A8_SRGB: *n = 4; *cb = 1; return 2;
    case VK_FORMAT_R8_SNORM: *n = 1; *cb = 1; return 3; case VK_FORMAT_R8G8_SNORM: *n = 2; *cb = 1; return 3; case VK_FORMAT_R8G8B8A8_SNORM: *n = 4; *cb = 1; return 3;
    case VK_FORMAT_R16_UNORM: *n = 1; *cb = 2; return 4; case VK_FORMAT_R16G16_UNORM: *n = 2; *cb = 2; return 4; case VK_FORMAT_R16G16B16A16_UNORM: *n = 4; *cb = 2; return 4;
    case VK_FORMAT_R16_SFLOAT: *n = 1; *cb = 2; return 5; case VK_FORMAT_R16G16_SFLOAT: *n = 2; *cb = 2; return 5; case VK_FORMAT_R16G16B16A16_SFLOAT: *n = 4; *cb = 2; return 5;
    case VK_FORMAT_R32_SFLOAT: *n = 1; *cb = 4; return 6; case VK_FORMAT_R32G32_SFLOAT: *n = 2; *cb = 4; return 6; case VK_FORMAT_R32G32B32A32_SFLOAT: *n = 4; *cb = 4; return 6;
    default: return 0;
    }
}
// -- end of the texel buffer row kinds and formats --
// w x h texels of format vk (vk_tex_down_kind's) halved in place, a box filter: texel (x, y) the average of (2x, 2y) to (2x + 1, 2y + 1), the last column or row repeated where the
// size is odd (a size of 1 stays 1); *w and *h become the new size. An sRGB format's R, G and B are averaged as linear values and encoded again, as a mip chain of it is made.
// 0: vk has no box filter here
int vk_tex_down2(uint8_t *p, uint32_t *w, uint32_t *h, VkFormat vk) {
    unsigned n, cb; int kind = vk_tex_down_kind(vk, &n, &cb); if (!kind) return 0;
    uint32_t sw = *w, sh = *h, dw = sw > 1 ? sw / 2 : 1, dh = sh > 1 ? sh / 2 : 1; size_t tb = (size_t)n * cb;
    double lin[256];   // (sRGB to linear: a call's own table)
    if (kind == 2) for (int k = 0; k < 256; k++) { double c = k / 255.0; lin[k] = c <= 0.04045 ? c / 12.92 : pow((c + 0.055) / 1.055, 2.4); }
    for (uint32_t y = 0; y < dh; y++) for (uint32_t x = 0; x < dw; x++) {   // (in place: each texel written is before every one read after it)
        uint32_t x0 = 2 * x < sw ? 2 * x : sw - 1, x1 = x0 + 1 < sw ? x0 + 1 : x0, y0 = 2 * y < sh ? 2 * y : sh - 1, y1 = y0 + 1 < sh ? y0 + 1 : y0;
        const uint8_t *q[4] = {p + ((size_t)y0 * sw + x0) * tb, p + ((size_t)y0 * sw + x1) * tb, p + ((size_t)y1 * sw + x0) * tb, p + ((size_t)y1 * sw + x1) * tb};
        uint8_t out[16];
        for (unsigned c = 0; c < n; c++) {
            size_t o = (size_t)c * cb;
            if (kind == 1 || (kind == 2 && c == 3)) out[o] = (uint8_t)((q[0][o] + q[1][o] + q[2][o] + q[3][o] + 2) / 4);
            else if (kind == 2) { double l = (lin[q[0][o]] + lin[q[1][o]] + lin[q[2][o]] + lin[q[3][o]]) / 4, e = l <= 0.0031308 ? l * 12.92 : 1.055 * pow(l, 1 / 2.4) - 0.055;
                                  long v = lround(e * 255); out[o] = (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v); }
            else if (kind == 3) { int sum = (int8_t)q[0][o] + (int8_t)q[1][o] + (int8_t)q[2][o] + (int8_t)q[3][o]; out[o] = (uint8_t)(int8_t)((sum >= 0 ? sum + 2 : sum - 2) / 4); }
            else if (kind == 4) { uint16_t a[4]; for (int k = 0; k < 4; k++) memcpy(&a[k], q[k] + o, 2); uint16_t v = (uint16_t)((a[0] + a[1] + a[2] + a[3] + 2u) / 4); memcpy(out + o, &v, 2); }
            else if (kind == 5) { float sum = 0; for (int k = 0; k < 4; k++) { uint16_t hv; memcpy(&hv, q[k] + o, 2); sum += vkt_half(hv); } uint16_t v = vkt_to_half(sum / 4); memcpy(out + o, &v, 2); }
            else { float sum = 0; for (int k = 0; k < 4; k++) { float f; memcpy(&f, q[k] + o, 4); sum += f; } sum /= 4; memcpy(out + o, &sum, 4); }
        }
        memcpy(p + ((size_t)y * dw + x) * tb, out, tb);
    }
    *w = dw; *h = dh;
    return 1;
}
// Level level of layer layer of a texture (d: its description, the image's format; mem, size: its guest storage, block-linear) read on the CPU into w x h texels of vk, halved steps
// times (vk_tex_down2): an uncompressed one deswizzled in its own format (its texel size vk's), a block-compressed one deswizzled as blocks and decoded (nvn_bc_decode: vk the decoded
// format, bc_target's: RGBA8, sRGB for the sRGB BC formats, R8 / RG8, RGBA16F). The texels in *out (malloc'd, the caller's to free), *w x *h of them. At most DOWN_MAX bytes of texels
// at the level read. 1: read; else why. A 3D copy of a texture no level of which the device's 3D images hold within the cap is made so (as3d_down_fill)
enum { DOWN_MAX = 64 << 20 };
int vk_tex_down_level(const nvn_texdesc *d, const void *mem, uint64_t size, unsigned level, unsigned layer, VkFormat vk, uint32_t steps, uint8_t **out, uint32_t *ow, uint32_t *oh, const char **why) {
    const char *wy = NULL; if (!why) why = &wy;
    unsigned n, cb; *out = NULL;
    if (!vk_tex_down_kind(vk, &n, &cb)) { *why = "its format has no box filter here"; return 0; }
    if (!mem) { *why = "no storage"; return 0; }
    if (d->flags & (NVN_TEXTURE_FLAGS_LINEAR | NVN_TEXTURE_FLAGS_LINEAR_RENDER_TARGET | NVN_TEXTURE_FLAGS_SPARSE)) { *why = "its storage is linear or sparse"; return 0; }
    if (d->samples > 1 || d->target == 2 || d->target == 10) { *why = "multisampled, a 3D texture or a buffer"; return 0; }
    nvn_texlayout L; nvn_tex_layout(d, &L);
    if (L.size > size) { *why = "its storage is smaller than its layout"; return 0; }
    uint32_t w = d->width >> level ? d->width >> level : 1, h = d->target == 0 || d->target == 3 ? 1 : (d->height >> level ? d->height >> level : 1);
    size_t tb = (size_t)n * cb;
    if ((uint64_t)w * h * tb > DOWN_MAX) { *why = "its level is over 64 MB of texels"; return 0; }
    uint8_t *px = malloc((size_t)w * h * tb); if (!px) { *why = "out of memory"; return 0; }
    unsigned blk = nvn_bc_block_size(d->format);
    int ok = 1;
    if (blk) {
        static const struct { int fmt, as; } unorm[] = {{0x45, 0x41}, {0x46, 0x42}, {0x47, 0x43}, {0x48, 0x44}, {0x4e, 0x4d}};   // (an sRGB format's blocks decode to the same bytes)
        int df = d->format; for (size_t i = 0; i < sizeof unorm / sizeof *unorm; i++) if (unorm[i].fmt == df) df = unorm[i].as;
        size_t pitch = (size_t)((w + 3) / 4) * blk, bytes = pitch * ((h + 3) / 4);
        uint8_t *blocks = malloc(bytes);
        if (!blocks) { ok = 0; *why = "out of memory"; }
        else if (nvn_bc_pixel_size(df) != tb) { ok = 0; *why = "its decoded texels are not of the copy's format"; }
        else if (nvn_deswizzle(d, level, layer, mem, blocks, pitch)) { ok = 0; *why = "its storage was refused by the deswizzle"; }
        else if (nvn_bc_decode(df, w, h, 1, blocks, bytes, pitch, bytes, px, (size_t)w * h * tb, (size_t)w * tb, (size_t)w * h * tb)) { ok = 0; *why = "the decoder refused its blocks"; }
        free(blocks);
    } else if (L.bpb != tb) { ok = 0; *why = "its texels are not of the copy's format's size"; }
    else if (nvn_deswizzle(d, level, layer, mem, px, (size_t)w * tb)) { ok = 0; *why = "its storage was refused by the deswizzle"; }
    for (uint32_t i = 0; ok && i < steps; i++) vk_tex_down2(px, &w, &h, vk);
    if (!ok) { free(px); return 0; }
    *out = px; *ow = w; *oh = h;
    return 1;
}
// What a block-compressed texture's row 0 of level 0 decodes into for a texel buffer (vk_tbuf_view_2d): the decoder's formats (nvn_bc_decode: R8 / RG8 for BC4 / BC5, RGBA8 for the
// colour ones, RGBA16F for BC6H). An sRGB BC format's texels are its sRGB bytes (RGBA8 sRGB), which no texel buffer holds: the caller writes them as linear halves (vk_swz_texels).
// ASTC is not decoded here. 1: the texture can; else why
int vk_tex_bc_row_check(const nvn_texdesc *d, VkFormat *vkf, unsigned *bpt, const char **why) {
    const char *w = NULL; VkFormat f = VK_FORMAT_UNDEFINED;
    switch (d->format) {
    case 0x41: case 0x42: case 0x43: case 0x44: case 0x4d: f = VK_FORMAT_R8G8B8A8_UNORM; break;   // BC1 (RGB, RGBA), BC2, BC3, BC7
    case 0x49: f = VK_FORMAT_R8_UNORM; break; case 0x4a: f = VK_FORMAT_R8_SNORM; break;           // BC4 unsigned, signed
    case 0x4b: f = VK_FORMAT_R8G8_UNORM; break; case 0x4c: f = VK_FORMAT_R8G8_SNORM; break;       // BC5
    case 0x4f: case 0x50: f = VK_FORMAT_R16G16B16A16_SFLOAT; break;                                // BC6H
    case 0x45: case 0x46: case 0x47: case 0x48: case 0x4e: f = VK_FORMAT_R8G8B8A8_SRGB; break;                              // BC1, BC2, BC3, BC7 sRGB
    default: w = "its format is not a BC one the CPU decodes"; break;
    }
    if (!w && (d->flags & (NVN_TEXTURE_FLAGS_LINEAR | NVN_TEXTURE_FLAGS_LINEAR_RENDER_TARGET | NVN_TEXTURE_FLAGS_SPARSE))) w = "its storage is linear or sparse";
    if (!w && !vk_tex_row_kind(d)) w = "multisampled, or of a target with no row 0 to read";   // (an array, a cube or a 3D texture: its layer 0 / slice 0, as an uncompressed one's)
    if (w) { if (why) *why = w; return 0; }
    *vkf = f; *bpt = nvn_bc_pixel_size(d->format);
    return *bpt != 0;
}
// Row 0 of level 0 of a BC texture decoded into row (cap bytes), *texels of it (the width, capped at what cap holds), in *vkf and *bpt bytes a texel. Only the blocks of its first
// block row the texels need are read (layer 0, slice 0), each straight from the block-linear storage where nvn_bl_offset puts it (as vk_tex_row0_raw reads texels: a block of 8 or
// 16 bytes never straddles a GOB row's 16-byte segment), and decoded one texel high. Romance of the Three Kingdoms 8 Remake's vertex shader d07ed992f95ff00f fetches two values from
// a slot that holds a BC7 2D texture; there and under 93428b7671daeae3 it leaves a 4096x2048 BC3 one too (its level 0 8 MB, over the 4 MB this deswizzled whole before: [RED]
// "its level 0 is over 4 MB" after a long session, build 1.0.1-22), so no size of the level limits it now
int vk_tex_bc_row0(const nvn_texdesc *d, const void *mem, uint64_t size, uint8_t *row, size_t cap, uint32_t *texels, VkFormat *vkf, unsigned *bpt, const char **why) {
    const char *w = NULL; if (!why) why = &w;
    if (!mem || !row || !vk_tex_bc_row_check(d, vkf, bpt, why)) { if (!*why) *why = "no storage"; return 0; }
    unsigned blk = nvn_bc_block_size(d->format);
    uint32_t row_bytes, rows, slices, bpb; uint64_t base; unsigned th, td;
    if (!blk || nvn_deswizzle_geom(d, 0, 0, &row_bytes, &rows, &slices, &base, &th, &td, &bpb) || bpb != blk) { *why = "its storage was refused by the deswizzle"; return 0; }
    nvn_texlayout L; nvn_tex_layout(d, &L);
    if (L.size > size) { *why = "its storage is smaller than its layout"; return 0; }
    uint64_t width = d->width ? d->width : 1, n = width < cap / *bpt ? width : cap / *bpt;
    if (!n) { *why = "its row does not fit"; return 0; }
    uint32_t nb = (uint32_t)((n + 3) / 4);   // (the blocks the texels lie in)
    uint8_t *blocks = malloc((size_t)nb * blk); if (!blocks) { *why = "out of memory"; return 0; }
    int ok = 1;
    for (uint32_t i = 0; i < nb && ok; i++) {
        uint64_t o = base + nvn_bl_offset(i * blk, 0, 0, row_bytes, rows, th, td);
        if (o + blk > size) { ok = 0; *why = "its storage is smaller than its layout"; break; }
        memcpy(blocks + (size_t)i * blk, (const uint8_t *)mem + o, blk);
    }
    size_t nbytes = (size_t)nb * blk;
    if (ok && nvn_bc_decode(d->format, (unsigned)n, 1, 1, blocks, nbytes, nbytes, nbytes, row, (size_t)(n * *bpt), (size_t)(n * *bpt), (size_t)(n * *bpt))) { ok = 0; *why = "the decoder refused its blocks"; }
    free(blocks);
    if (ok) *texels = (uint32_t)n;
    return ok;
}
// Row 0 of level 0 (layer 0, slice 0) of an uncompressed block-linear texture: its first n texels of bpb bytes (its storage format's) into dst, read where nvn_bl_offset puts them.
// Row 0 lies in the first GOB row of each GOB column (y = z = 0: a column's block apart, the 16-byte segments of the GOB's row 0 at 0, 32, 256 and 288), so no level is deswizzled
// and no size caps it; a texel of up to 16 bytes never straddles a segment. 1: read; else why
int vk_tex_row0_raw(const nvn_texdesc *d, const void *mem, uint64_t size, uint32_t n, uint8_t *dst, const char **why) {
    uint32_t row_bytes, rows, slices, bpb; uint64_t base; unsigned th, td; int bw = 1, bh = 1;
    if (d->flags & (NVN_TEXTURE_FLAGS_LINEAR | NVN_TEXTURE_FLAGS_LINEAR_RENDER_TARGET | NVN_TEXTURE_FLAGS_SPARSE)) { *why = "its storage is linear or sparse"; return 0; }
    if (nvn_fmt_bpb(d->format, &bw, &bh) && (bw > 1 || bh > 1)) { *why = "its format is block-compressed (a row of blocks, not of texels)"; return 0; }
    if (!mem || nvn_deswizzle_geom(d, 0, 0, &row_bytes, &rows, &slices, &base, &th, &td, &bpb)) { *why = "its storage was refused by the deswizzle"; return 0; }
    nvn_texlayout L; nvn_tex_layout(d, &L);
    if (L.size > size) { *why = "its storage is smaller than its layout"; return 0; }
    if (!bpb || bpb > 16 || (bpb & (bpb - 1)) || (uint64_t)n * bpb > row_bytes) { *why = "its texels are not of 1 to 16 bytes, or the row is shorter"; return 0; }
    for (uint32_t i = 0; i < n; i++) {
        uint64_t o = base + nvn_bl_offset(i * bpb, 0, 0, row_bytes, rows, th, td);
        if (o + bpb > size) { *why = "its storage is smaller than its layout"; return 0; }
        memcpy(dst + (size_t)i * bpb, (const uint8_t *)mem + o, bpb);
    }
    return 1;
}
// Row 0 of level 0 of an uncompressed colour texture with a channel mapping, read on the CPU from its guest storage (vk_tex_row0_raw) in format vk (the view's, of the storage's texel
// size bpb) and mapped (vk_swz_texels; sw: VK_COMPONENT_SWIZZLE_* values): its first texels in row (cap bytes), *texels of them, in *vkf (vk_swz_fmt) of *bpt bytes. A texel buffer view
// has no channel mapping, so the row is built with it applied. 1: done; else why
int vk_tex_swz_row0(const nvn_texdesc *d, const void *mem, uint64_t size, VkFormat vk, unsigned bpb, const int sw[4], uint8_t *row, size_t cap, uint32_t *texels, VkFormat *vkf, unsigned *bpt, const char **why) {
    const char *w = NULL; if (!why) why = &w;
    const swz_fmt *s = swz_fmt_of(vk);
    if (!s || bpb != (unsigned)s->n * s->cb) { *why = "its format is not one whose channels the CPU maps (of one size, in R, G, B, A order)"; return 0; }
    if (!vk_tex_row_kind(d)) { *why = "multisampled, or of a target with no row 0 to read"; return 0; }
    if (!mem || !row) { *why = "no storage"; return 0; }
    *vkf = s->out; *bpt = s->srgb ? 8u : 4u * s->cb;
    uint64_t width = d->width ? d->width : 1, n = width < cap / *bpt ? width : cap / *bpt;
    if (!n) { *why = "its row does not fit"; return 0; }
    uint8_t *raw = malloc((size_t)n * bpb); if (!raw) { *why = "out of memory"; return 0; }
    int ok = vk_tex_row0_raw(d, mem, size, (uint32_t)n, raw, why) && vk_swz_texels(vk, sw, raw, (uint32_t)n, row);
    free(raw);
    if (ok) *texels = (uint32_t)n;
    return ok;
}
// ---- end of the small-texture helpers ----
// ---- host movie frames ----
// The movie decoder's native-texture output (hle_movie.c md_out_tex → hle_nvn.c nvn_host_write_texture) used to be swizzled into the texture's guest storage by the
// game's thread and deswizzled, hashed and uploaded again here once its pages were found written: the same 8 MB (a 1080p RGBA frame) went through the CPU twice. On the
// Retroid Pocket Nova Link's Awakening's opening (1080p VP9 at 60 fps) spent 4 to 14 ms a picture in the write and 1 to 3.6 ms a frame in the re-upload, and the screen
// showed 72 to 80% of the movie's changes; with the frames handed over here 95 to 96%, at about 2.3 ms (the copy) and 0.7 ms (the upload). Now the frame is copied as it is into a slot per texture serial (the newest wins) and the replay copies it into the upload command
// buffer's scratch memory and onto the image, over whatever the packaged path did. Three buffers a slot: the pending frame (the movie client's thread, in
// GetOutputBuffer, fills a spare and swaps it in), the last one uploaded (a new image of the same texture, after an eviction, gets it again: the movie's last picture stays when it ends), and the spare.
// DM_MOVIE_DIRECT=0 (hle_nvn.c) keeps every frame on the guest-memory path
typedef struct { uint8_t *p; size_t cap; int w, h; uint64_t gen; } hbuf;
typedef struct { hbuf pend, last, spare; uint64_t gen; } hslot;
static nvn_hmap g_hf = {.klen = sizeof(uint64_t)}; static pthread_mutex_t g_hf_mu = PTHREAD_MUTEX_INITIALIZER;
static uint64_t g_hf_seq;   // (atomic) bumped by every frame queued and every slot gone: an image whose texture looked at this value already has nothing to take
static int g_hf_live;       // (atomic) slots alive: no lookups pay for the table while no movie plays
uint64_t g_hf_n, g_hf_bytes, g_hf_ns, g_hf_dropped;   // frames uploaded, their bytes and the replay's CPU time; frames replaced by a newer one before an upload (gfx_vk_present.c)
static void hbuf_free(hbuf *b) { free(b->p); memset(b, 0, sizeof *b); }
static void hslot_free(hslot *s) { hbuf_free(&s->pend); hbuf_free(&s->last); hbuf_free(&s->spare); free(s); }
static void hf_drop_serial(uint64_t serial) {
    if (!__atomic_load_n(&g_hf_live, __ATOMIC_ACQUIRE)) return;
    pthread_mutex_lock(&g_hf_mu);
    hslot *s = nvn_hm_del(&g_hf, &serial);
    if (s) { __atomic_sub_fetch(&g_hf_live, 1, __ATOMIC_ACQ_REL); __atomic_add_fetch(&g_hf_seq, 1, __ATOMIC_ACQ_REL); }
    pthread_mutex_unlock(&g_hf_mu);
    if (s) hslot_free(s);
}
void mtl_tex_host_frame_drop(const tex_t *t) { if (t && t->serial) hf_drop_serial(t->serial); }
int mtl_tex_host_frame(const tex_t *t, const void *rgba, int w, int h, size_t row) {
    if (!t || !t->serial || !rgba || w <= 0 || h <= 0 || (uint32_t)w > t->d.width || (uint32_t)h > t->d.height || row < (size_t)w * 4) return 0;
    // linear textures are copied from their pool by every upload buffer (lin_copy) and sparse ones read through their page table: those keep guest memory
    if (t->d.flags & (NVN_TEXTURE_FLAGS_LINEAR | NVN_TEXTURE_FLAGS_LINEAR_RENDER_TARGET | NVN_TEXTURE_FLAGS_SPARSE) || sparse_tex(t)) return 0;
    const vkfmt_t *f = vk_fmt(t->d.format);
    if (!f || f->bpb != 4 || f->compressed || f->dec || f->depth || f->stencil) return 0;
    size_t n = (size_t)w * h * 4;
    pthread_mutex_lock(&g_hf_mu);
    hslot *s = nvn_hm_get(&g_hf, &t->serial);
    if (!s) {
        if (!(s = calloc(1, sizeof *s))) { pthread_mutex_unlock(&g_hf_mu); return 0; }
        nvn_hm_put(&g_hf, &t->serial, s); __atomic_add_fetch(&g_hf_live, 1, __ATOMIC_ACQ_REL);
        static int nl; if (nl++ < 8) VKLOG("movie frames for texture serial %llu (%ux%u nvn format %#x) go straight to its image (%dx%d)", (unsigned long long)t->serial, t->d.width, t->d.height, t->d.format, w, h);
    }
    hbuf b = s->spare; memset(&s->spare, 0, sizeof s->spare);
    pthread_mutex_unlock(&g_hf_mu);
    if (b.cap < n) { free(b.p); b.p = malloc(n); b.cap = b.p ? n : 0; if (!b.p) return 0; }   // (an allocation failure: this frame goes through guest memory)
    if (row == (size_t)w * 4) memcpy(b.p, rgba, n);
    else for (int y = 0; y < h; y++) memcpy(b.p + (size_t)y * w * 4, (const uint8_t *)rgba + (size_t)y * row, (size_t)w * 4);
    b.w = w; b.h = h;
    pthread_mutex_lock(&g_hf_mu);
    if ((s = nvn_hm_get(&g_hf, &t->serial))) {   // (the texture may have been released meanwhile: then the frame goes)
        b.gen = ++s->gen;
        if (s->pend.p) { g_hf_dropped++; if (!s->spare.p) s->spare = s->pend; else hbuf_free(&s->pend); }
        s->pend = b; memset(&b, 0, sizeof b);
        __atomic_add_fetch(&g_hf_seq, 1, __ATOMIC_ACQ_REL);
    }
    pthread_mutex_unlock(&g_hf_mu);
    free(b.p);
    return 1;
}
static void hf_copy(vkimg_t *im, const hbuf *b) {
    VkCommandBuffer cb = vk_upload_cmd();
    vk_img_barrier_all(cb);   // after the reads of earlier submissions
    if (im->layout != VK_IMAGE_LAYOUT_GENERAL) vk_tex_prepare(cb, im);
    VkBuffer sb; VkDeviceSize so; size_t n = (size_t)b->w * b->h * 4;
    uint8_t *dst = vk_scratch(n, 16, &sb, &so); memcpy(dst, b->p, n);
    VkBufferImageCopy r = {so, 0, 0, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0, 0, 0}, {(uint32_t)b->w, (uint32_t)b->h, 1}};
    vkCmdCopyBufferToImage(cb, sb, im->img, VK_IMAGE_LAYOUT_GENERAL, 1, &r);
    im->hf_gen = b->gen; im->cgen++; g_hf_n++; g_hf_bytes += n;
}
// the replay, inside a submission, after vk_tex_ decided the image's content: the newest frame queued for this texture, or the last one again for an image that lacks it
static void hf_apply(vkimg_t *im, const tex_t *t) {
    if (!__atomic_load_n(&g_hf_live, __ATOMIC_ACQUIRE)) return;
    uint64_t seq = __atomic_load_n(&g_hf_seq, __ATOMIC_ACQUIRE);
    if (im->hf_seen == seq && im->hf_serial == t->serial) return;
    im->hf_seen = seq; im->hf_serial = t->serial;
    struct timespec a, c; clock_gettime(CLOCK_MONOTONIC, &a);
    pthread_mutex_lock(&g_hf_mu);
    hslot *s = nvn_hm_get(&g_hf, &t->serial);
    if (!s) { pthread_mutex_unlock(&g_hf_mu); return; }
    if (im->levels != 1 || im->layers != 1 || im->d != 1 || im->samples != 1 || im->aspect != VK_IMAGE_ASPECT_COLOR_BIT || !(im->usage & VK_IMAGE_USAGE_TRANSFER_DST_BIT) ||
        (s->pend.p && ((uint32_t)s->pend.w > im->w || (uint32_t)s->pend.h > im->h))) {
        VKRED_ONCE(16, "movie frame for texture serial %llu does not fit its image (%ux%u levels %u layers %u samples %u): dropped", (unsigned long long)t->serial, im->w, im->h, im->levels, im->layers, im->samples);
        pthread_mutex_unlock(&g_hf_mu); return;
    }
    hbuf b = s->pend;
    if (b.p) {   // the newest frame: taken out, copied without the lock, then kept as the last one
        memset(&s->pend, 0, sizeof s->pend);
        pthread_mutex_unlock(&g_hf_mu);
        hf_copy(im, &b);
        pthread_mutex_lock(&g_hf_mu);
        if ((s = nvn_hm_get(&g_hf, &t->serial))) { if (!s->spare.p) s->spare = s->last; else hbuf_free(&s->last); s->last = b; memset(&b, 0, sizeof b); }
        pthread_mutex_unlock(&g_hf_mu);
        free(b.p);
    } else {
        if (s->last.p && im->hf_gen != s->last.gen && (uint32_t)s->last.w <= im->w && (uint32_t)s->last.h <= im->h) hf_copy(im, &s->last);   // (rare: a new image; copied under the lock, the slot may go)
        pthread_mutex_unlock(&g_hf_mu);
    }
    clock_gettime(CLOCK_MONOTONIC, &c); g_hf_ns += (uint64_t)((c.tv_sec - a.tv_sec) * 1000000000ll + (c.tv_nsec - a.tv_nsec));
}
static int packaged_tex(const tex_t *t);
enum { TEX_CONTENT_NONE, TEX_CONTENT_TRACKED, TEX_CONTENT_INITIAL };
static int cpu_content_tex(const tex_t *t, const vkfmt_t *f);
static int cpu_content_ask(vkimg_t *im, const tex_t *t, const vkfmt_t *f, int first);
static int lin_copy(vkimg_t *im, const tex_t *t, const vkfmt_t *f);
static void vk_tex_view_drop_all(vkimg_t *im);
// Images over the same memory with different descriptions (the storage key differs) are separate Vulkan images: on the Switch a texture sees what another
// one over its memory rendered, here it does not. They are linked both ways at creation (up to 8 each), and a sampled image older than an overlapping
// image's last rendering is logged ([alias] stale read), to find what a game reinterprets
static uint64_t g_wseq;
static void alias_link(vkimg_t *im) {
    for (uint32_t i = 0; i < g_by_key.cap; i++) {
        vkimg_t *o = g_by_key.vals[i]; if (!o || o == im || o->pool != im->pool || o->off >= im->off + im->size || im->off >= o->off + o->size) continue;
        if (im->novl < 8 && o->novl < 8) { im->ovl[im->novl++] = o; o->ovl[o->novl++] = im; }
    }
}
static void alias_unlink(vkimg_t *im) {
    for (int i = 0; i < im->novl; i++) { vkimg_t *o = im->ovl[i]; for (int j = 0; j < o->novl; j++) if (o->ovl[j] == im) { o->ovl[j] = o->ovl[--o->novl]; break; } }
    im->novl = 0;
}
static void alias_check(vkimg_t *im) {   // im is about to be sampled
    for (int i = 0; i < im->novl; i++) {
        vkimg_t *o = im->ovl[i]; if (o->wseq <= im->wseq || o->wseq <= im->rseen) continue;
        im->rseen = o->wseq;
        static int n; if (n++ < 200) VKLOG("[alias] stale read: %ux%u fmt %#x levels %u at %+lld..%+lld sampled, but %ux%u fmt %#x levels %u at %+lld..%+lld rendered over its memory later",
            im->w, im->h, im->nvn_format, im->levels, (long long)im->off, (long long)(im->off + im->size), o->w, o->h, o->nvn_format, o->levels, (long long)o->off, (long long)(o->off + o->size));
    }
}
extern uint64_t g_tex_frame;   // presents so far, for the packaged textures' last use (vk_tex_sweep)
// Images are kept per storage key until their pool goes, so a texture the game streams into memory another texture had before gets an image of its own and the old one
// stayed: Xenoblade Chronicles 3 streams its field textures through pools that live for good, the device's GPU memory grew by about 470 MB a minute while walking (6.3 GB
// after 20 minutes) and Android's low-memory killer ended the game. A new image takes over: the images of the same pool over its memory that were not looked up in the
// last EVICT_KEEP presents go (their memory now holds another texture; one drawn again is made and filled again). Called with g_img_mu held
enum { EVICT_KEEP = 60 };
static uint64_t g_img_n, g_img_bytes, g_img_evicted;   // live images and their bytes, images evicted so far (vk_tex_sweep's line)
// an image an image keeps of its own (its block-compressed stand-in bc_draw, its 3D copy as3d, its copies in other shapes shp): its views, then the image once the GPU is past this submission
static void img_drop_own(vkimg_t *d) { vk_lrz_forget(d); vk_tex_view_drop_all(d); if (d->sub) vk_defer_free_image_sub(d->img, d->sub); else vk_defer_free_image(d->img, d->mem); free(d); }
// The memory of the copies an image is read through (its cp_bytes: as3d, shp, tb2d), a number the [mem] line reads (vk_tex_mem, vk_tex_hist_log, vk_tex_drop_idle). Those run on
// other threads (the memory log's) under g_img_mu, which the replay thread does not hold while it makes a copy or evicts a row copy (tb2d_room frees the copy itself): reading the
// copies' own sizes through im->as3d, im->shp or im->tb2d there could meet a copy being made or one already freed. So each copy adds its memory to its image's count as it comes
// and takes it away as it goes (relaxed atomics: a number, no pointer is followed), and the readers follow no pointer; an image itself goes only under g_img_mu
static void cp_add(vkimg_t *im, uint64_t n) { __atomic_fetch_add(&im->cp_bytes, n, __ATOMIC_RELAXED); }
static void cp_sub(vkimg_t *im, uint64_t n) { __atomic_fetch_sub(&im->cp_bytes, n, __ATOMIC_RELAXED); }
static uint64_t cp_bytes(const vkimg_t *im) { return __atomic_load_n(&im->cp_bytes, __ATOMIC_RELAXED); }
// an image a shader reads as a texel buffer: its row 0 of level 0 in a buffer of its own (size bytes: the row and a zero tail; bytes its memory, mem and sub where it is bound:
// sub a slot of a shared block, vk_image_memory's, else mem its own), and the texel buffer views over it in up to two formats ("texel buffer reads of textures" below; cgen,
// frame, up: its image's cgen + 1, the present + 1 and the upload command buffer (g_up_gen) at the last fill, 0 never filled; key: what it holds, 0 the row as the image holds it,
// else the channel mapping and format of a mapped row; zeroed: filled with zeros since its content last changed kind; used: the bind it was last read at, for the eviction of the
// least recently read; owner: its image; prev, next: the list of live copies)
struct vk_tb2d { VkBuffer buf; VkDeviceMemory mem; void *sub; uint64_t bytes, size, cgen, frame, up, key, used; VkBufferView v[2]; VkFormat vf[2]; int zeroed; vkimg_t *owner; struct vk_tb2d *prev, *next; };
// The live copies, their number and memory (vk_tbuf_view_2d evicts the least recently read beyond TB2D_COUNT or TB2D_BUDGET). Under g_tb2d_mu: an image may go on another thread
// than the replay's, which makes, reads and evicts them, and an image's tb2d pointer is cleared under it by whichever takes the copy out (img_drop or an eviction)
static struct vk_tb2d *g_tb2d_head; static uint64_t g_tb2d_live, g_tb2d_mem; static pthread_mutex_t g_tb2d_mu = PTHREAD_MUTEX_INITIALIZER;
static void tb2d_link(struct vk_tb2d *c) { c->prev = NULL; c->next = g_tb2d_head; if (g_tb2d_head) g_tb2d_head->prev = c; g_tb2d_head = c; g_tb2d_live++; g_tb2d_mem += c->bytes; cp_add(c->owner, c->bytes); }   // (g_tb2d_mu held)
static void tb2d_unlink(struct vk_tb2d *c) { if (c->prev) c->prev->next = c->next; else g_tb2d_head = c->next; if (c->next) c->next->prev = c->prev; g_tb2d_live--; g_tb2d_mem -= c->bytes; cp_sub(c->owner, c->bytes); }   // (g_tb2d_mu held)
// a copy out of the list: the views, then the buffer and its memory (or its block's slot), once the GPU is past this submission (the views listed first, as vk_tbuf_drop_pool's
// before their pool's buffer)
static void tb2d_free(struct vk_tb2d *c) { for (int k = 0; k < 2; k++) if (c->v[k]) vk_defer_free_bview(c->v[k]); if (c->sub) vk_defer_free_buffer_sub(c->buf, c->sub); else vk_defer_free_buffer(c->buf, c->mem); free(c); }
static void tb2d_drop(vkimg_t *im) {   // im's copy goes (its image goes, or a larger one replaces it)
    pthread_mutex_lock(&g_tb2d_mu); struct vk_tb2d *c = im->tb2d; im->tb2d = NULL; if (c) tb2d_unlink(c); pthread_mutex_unlock(&g_tb2d_mu);
    if (c) tb2d_free(c);
}
static void img_drop(vkimg_t *im) { if (im->bc_draw) img_drop_own(im->bc_draw); if (im->as3d) img_drop_own(im->as3d); for (size_t k = 0; k < sizeof im->shp / sizeof *im->shp; k++) if (im->shp[k]) img_drop_own(im->shp[k]); tb2d_drop(im);
    vk_lrz_forget(im); if (im->lin_mem) nvn_dirty_release(im->lin_mem, im->lin_len); if (im->packaged && !im->pkg_released && im->pkg_mem) nvn_dirty_release(im->pkg_mem, im->pkg_len); g_img_n--; g_img_bytes -= im->size > 0 ? (uint64_t)im->size : 0; alias_unlink(im); vk_tex_view_drop_all(im); if (im->full) vk_defer_free_view(im->full); if (im->sub) vk_defer_free_image_sub(im->img, im->sub); else vk_defer_free_image(im->img, im->mem); free(im); }
static void img_evict(vkimg_t *o) {   // o is out of g_by_key already
    vk_ev(VKEV_EVICT, o->pool, (uint64_t)o->off, (uint64_t)o->w | (uint64_t)o->h << 16 | (uint64_t)(o->nvn_format & 0xffff) << 32 | (uint64_t)(o->samples & 0xff) << 48);   // (vk_device_lost)
    img_drop(o); g_img_evicted++;
}
// Render targets made at several sizes over one storage (dynamic resolution). Luigi's Mansion 3 makes its scene targets at the size of the moment, 1844x1038 to 1920x1080 in
// 16:9 steps that change about once a second, every size over the same pool and offset (`[alias] stale read` names 1844x1038, 1914x1077 and 1920x1080 at +8847360). The key
// holds the size, so each size had an image of its own, and evict_overlaps took old ones only at a creation and only when not looked up for EVICT_KEEP presents: the game goes
// through about 80 sizes of about 10 targets in 30 s and comes back to each within a second, so once every size existed nothing was made and nothing went (824 render-target
// images, 2.9 GB of GPU memory after 106 s on an 8 GB device, and Android killed the game; DM_VK_IMG_HIST showed them as `rt` groups with almost none idle, and the
// memory-pressure trim takes only packaged images). On the Switch the sizes share that memory and a size drawn there overwrites the others' bytes, so a size not looked up in
// the last presents holds what the console no longer has. Such a size variant (rt_size_variant: the same pool, offset, family, target, format, layout flags, samples, depth or
// layers and packaged block height; another width or height, and the level count that follows from them) that has been a render target goes once it was not looked up for
// DM_VK_RT_VARIANT_KEEP presents (default 2; 0 = EVICT_KEEP alone): at a creation over its memory (evict_overlaps, which walks the table) and at the first lookup in a present
// of another variant that has been a render target (evict_rt_variants: that image's overlap links, at most 8, no walk; a variant not linked there, both lists being full, goes
// at the next creation over the memory instead). The variant drawn last stays whatever its age: its bytes are what the console's memory holds until another size is drawn
// there. One used again is made again, empty, and the game draws it before it samples it, as it must on the console, where another size was drawn over it. The window is small
// because the sizes come back within a second (EVICT_KEEP's 60 presents kept them all); 2 keeps what was used in this present or the last one, so two sizes over one storage in
// every frame (passes that reuse it at another size) or in alternate frames stay, and an image is never dropped in a present that looked it up
static uint64_t g_img_evicted_rtv;   // of g_img_evicted, the size variants of a render target (vk_tex_sweep's line)
static int g_rtv_keep = -1;          // DM_VK_RT_VARIANT_KEEP, read at the first lookup that needs it
static int rt_variant_keep(void) { if (g_rtv_keep < 0) { const char *e = getenv("DM_VK_RT_VARIANT_KEEP"); int v = e ? atoi(e) : 2; g_rtv_keep = v > 0 ? v : 0; } return g_rtv_keep; }
static int full_levels(const nvn_texdesc *d) {   // the levels of a whole chain at its size
    uint32_t m = d->width > d->height ? d->width : d->height; int n = 1;
    if (d->target == NVN_TEXTURE_TARGET_3D && d->depth > m) m = d->depth;
    while (n < 32 && m >> n) n++;
    return n;
}
// Two keys of one storage whose descriptions differ only in the size: the width or height, and the levels where both have as many as their whole chain less the same count
// (a fixed count, a whole chain, one stopped short of it by a fixed count). The stride is not compared (a linear layout's follows the width); a 1D array's height is its layers
static int rt_size_variant(const akey *a, const akey *b) {
    const nvn_texdesc *x = &a->d, *y = &b->d;
    if (a->pool != b->pool || a->off != b->off || a->family != b->family || x->target != y->target || x->target == NVN_TEXTURE_TARGET_1D_ARRAY || x->format != y->format ||
        x->flags != y->flags || (x->samples > 1 ? x->samples : 1) != (y->samples > 1 ? y->samples : 1) || x->depth != y->depth || x->pkg_block_h != y->pkg_block_h ||
        (x->width == y->width && x->height == y->height)) return 0;
    int lx = x->levels ? (int)x->levels : 1, ly = y->levels ? (int)y->levels : 1;
    return lx == ly || full_levels(x) - lx == full_levels(y) - ly;
}
// im: a render target found by its key, at its first lookup in this present (vk_tex_). Its size variants over the same storage that were not looked up for the window and
// are not the one drawn last go. Gathered first: img_drop unlinks each, which moves im->ovl's entries. Called with g_img_mu held
static void evict_rt_variants(vkimg_t *im) {
    int keep = rt_variant_keep(); if (!keep) return;
    akey ik, ok; memcpy(&ik, im->key, sizeof ik);
    vkimg_t *v[8]; int nv = 0; uint64_t neww = im->wseq;
    for (int i = 0; i < im->novl && nv < 8; i++) { vkimg_t *o = im->ovl[i]; memcpy(&ok, o->key, sizeof ok);
        if (o->rt_last && rt_size_variant(&ik, &ok)) { v[nv++] = o; if (o->wseq > neww) neww = o->wseq; } }
    for (int j = 0; j < nv; j++) { vkimg_t *o = v[j];
        if (g_tex_frame - o->used < (uint64_t)keep || o->wseq >= neww || nvn_hm_get(&g_by_key, o->key) != o) continue;
        nvn_hm_del(&g_by_key, o->key); img_evict(o); g_img_evicted_rtv++; }
}
// k: the new image's key (its storage is [k->off, k->off + size) of k->pool). The keys are gathered, then deleted (a delete moves the table's entries)
static void evict_overlaps(const akey *k, int64_t size) {
    uint64_t pool = k->pool, neww = 0; int64_t off = k->off; int keep = rt_variant_keep();
    akey ks[64]; uint64_t kw[64]; uint8_t kv[64]; int n = 0;   // the keys to drop, their images' last drawing, and whether only the size-variant rule takes them
    for (uint32_t i = 0; i < g_by_key.cap && n < 64; i++) {
        vkimg_t *o = g_by_key.vals[i]; if (!o || o->pool != pool || o->off >= off + size || off >= o->off + o->size) continue;
        memcpy(&ks[n], g_by_key.keys + (size_t)i * g_by_key.klen, sizeof(akey));
        uint64_t age = g_tex_frame - o->used; int var = keep && o->rt_last && rt_size_variant(k, &ks[n]);
        if (var && o->wseq > neww) neww = o->wseq;
        if (age < EVICT_KEEP && !(var && age >= (uint64_t)keep)) continue;
        kv[n] = age < EVICT_KEEP; kw[n++] = o->wseq;
    }
    for (int j = 0; j < n; j++) { if (kv[j] && kw[j] >= neww) continue;   // the variant drawn last
        vkimg_t *o = nvn_hm_get(&g_by_key, &ks[j]); if (!o) continue; nvn_hm_del(&g_by_key, &ks[j]); img_evict(o); g_img_evicted_rtv += kv[j]; }
}
static vkimg_t *vk_tex_(const tex_t *t);
vkimg_t *vk_tex(const tex_t *t) { extern int g_prof_on; extern uint64_t g_prof_ns[8]; struct timespec a, b; if (g_prof_on) clock_gettime(CLOCK_MONOTONIC, &a);
    vkimg_t *im = vk_tex_(t); if (g_prof_on) { clock_gettime(CLOCK_MONOTONIC, &b); g_prof_ns[1] += (uint64_t)((b.tv_sec - a.tv_sec) * 1000000000ll + (b.tv_nsec - a.tv_nsec)); } return im; }
static vkimg_t *vk_tex_(const tex_t *t) {
    if (!t || !t->serial || t->magic != MAGIC('T', 'E', 'X', 0)) return NULL;
    const vkfmt_t *f = vk_fmt(t->d.format);
    if (!f) { VKRED_ONCE(14, "texture format %#x has no Vulkan counterpart here (first case %ux%u target %d)", t->d.format, t->d.width, t->d.height, t->d.target); return NULL; }
    if (t->d.target == NVN_TEXTURE_TARGET_BUFFER) return NULL;   // buffer textures: texel buffer views of the pool (vk_tex_view)
    akey k; memset(&k, 0, sizeof k); k.pool = (uint64_t)(uintptr_t)t->pool; k.off = t->off; k.d = t->d;
    // flags that do not change the storage's layout are not part of the key: on the Switch two textures over the same memory that differ only in them see the
    // same texels. Xenoblade Chronicles 3 renders its shadow maps and depth-stencil buffer through textures with COMPRESSIBLE and samples them through others with
    // IMAGE added; as separate images those were never written, the shadows were total and the stencil's material tags 0, and its lit scene black. IMAGE stays
    // in the key for colour formats (it gives the image storage usage), not for depth and stencil, which cannot be storage images
    k.d.flags &= NVN_TEXTURE_FLAGS_LINEAR | NVN_TEXTURE_FLAGS_SPARSE | NVN_TEXTURE_FLAGS_LINEAR_RENDER_TARGET | NVN_TEXTURE_FLAGS_MINIMAL_LAYOUT | (f->depth || f->stencil ? 0 : NVN_TEXTURE_FLAGS_IMAGE);
    int keyed = t->pool != NULL;
    // CPU-write marks affect uploads below, never storage identity. Packaged
    // initialization metadata may close a family but cannot split existing peers.
    pthread_mutex_lock(&g_img_mu);
    vkimg_t *im = keyed ? texture_storage_lookup(&k, t) : nvn_hm_get(&g_by_serial, &t->serial);
    if (!im) {
        if (keyed) evict_overlaps(&k, (int64_t)t->L.size);
        im = img_new(t, vk_fmt(k.d.format)); if (!im) { pthread_mutex_unlock(&g_img_mu); return NULL; }
        if (k.family) im->family_formats = texture_family_bit(t->d.format);
        im->pool = k.pool; im->off = t->off; im->size = (int64_t)t->L.size; im->flags = t->d.flags; g_img_n++; g_img_bytes += t->L.size;
        if (keyed) { memcpy(im->key, &k, sizeof k); alias_link(im); nvn_hm_put(&g_by_key, &k, im); } else nvn_hm_put(&g_by_serial, &t->serial, im);
    } else if (keyed && im->rt_last && im->novl && im->used != g_tex_frame) evict_rt_variants(im);   // a render target's first lookup in this present: its stale sizes go
    im->used = g_tex_frame;
    pthread_mutex_unlock(&g_img_mu);
    if (!vk_sub_open()) return __atomic_load_n(&im->looked, __ATOMIC_ACQUIRE) ? im : NULL;   // looked up outside a submission (present): nothing can be recorded, a new image has no contents yet
    int first = !__atomic_exchange_n(&im->looked, 1, __ATOMIC_ACQ_REL);   // its first use is the first lookup inside a submission, not its creation (which may have been outside one)
    // a texture's first use: written by the CPU since it was registered (profile tex_dirty_upload), it is CPU-written from now on, as at nvn_mtl.m's first resolution;
    // otherwise only a later nvn_ft_poll pass finds it, and its first draws read zeros
    int nvn_ft_written(const tex_t *);
    if (t->mem && lin_copy(im, t, f)) return im;
    int content = TEX_CONTENT_NONE;
    if (t->mem) {
        // A key hit can reuse a packaged image for another texture over the same storage. Refresh it only before GPU writes have made the image authoritative.
        if (packaged_tex(t) || (im->packaged && !im->gpu_w) || (first && nvn_ft_written(t))) content = TEX_CONTENT_TRACKED;
        else if (cpu_content_ask(im, t, f, first)) content = cpu_content_tex(t, f);   // (its first use; a texture of the IMAGE first-use path again once a present)
    }
    if (content == TEX_CONTENT_INITIAL) pkg_upload(im, t, f, 0);
    else if (content == TEX_CONTENT_TRACKED) {
        im->pkg_used = g_tex_frame;
        if (!im->packaged) { im->packaged = 1; pkg_upload(im, t, f, 1); }
        else {
            uint64_t now = nvn_dirty_now();
            if (im->pkg_sparse) { if (nvn_sparse_since(t->pool, (uint64_t)(uintptr_t)t->mem, t->L.size, im->pkg_vgen, im->pkg_stamp)) pkg_upload(im, t, f, 1); }   // mapped or written since
            else if (now != im->pkg_seen && nvn_dirty_since_span(im->pkg_span, t->mem, t->L.size, im->pkg_stamp)) {   // pages written since the upload
                // The GPU wrote the image since (a compute shader's image stores, a copy, a render) and its storage still holds the bytes of the upload: the writes were around
                // it on shared pages, and an upload would put the CPU's bytes over the GPU's. Monster Hunter Rise's spot light profiles (512x1x64 R16F, written by a compute
                // shader into memory the game had zeroed) were uploaded again as zeros at presents 60 and 1079: every spot light's profile read 0 and the faces lit only by
                // those lights (the character maker, cutscenes) came out black. A sparse texture has no memory at t->mem to hash (it takes the branch above)
                if (im->gpu_w && pkg_hash(t->mem, t->L.size) == im->pkg_hash) { nvn_dirty_protect(t->mem, t->L.size); im->pkg_stamp = nvn_dirty_now(); im->pkg_released = 0;
                    static int nl; if (nl++ < 16) VKLOG("texture %ux%u nvn format %#x at %p: its pages were written, its bytes are as uploaded and the GPU wrote it: kept", t->d.width, t->d.height, t->d.format, (const void *)t->mem); }
                else pkg_upload(im, t, f, 1);
            }
            im->pkg_seen = now;
        }
    } else if (first) vk_tex_prepare(vk_upload_cmd(), im);
    hf_apply(im, t);
    return im;
}
// Packaged textures give up their write protection (nvn_dirty_release; drawn again, they are uploaded and protected again) when not drawn for PKG_IDLE presents, and the
// least recently drawn ones beyond that while the protected runs, each splitting its pool's mapping, are more than PKG_RUNS (textures stay protected until the game writes them).
// Textures drawn in the last PKG_KEEP presents keep theirs (released, they would be uploaded again at once). Swept every 300 presents, with the pools whose mapping the
// protection has split most mapped again in one piece (nvn_dirty_defrag: Xenoblade Chronicles 3 went from 43,000 mappings after 25 minutes of walking, toward the kernel's
// limit of 65,530, to about 17,500)
enum { PKG_IDLE = 1800, PKG_KEEP = 60, PKG_RUNS = 8000 };   // about 60 s and 2 s at 30 fps; at most about 16,000 mappings for the protection
uint64_t g_tex_frame;
typedef struct { uint64_t used; vkimg_t *im; } pkg_age;
static int pkg_age_cmp(const void *a, const void *b) { uint64_t x = ((const pkg_age *)a)->used, y = ((const pkg_age *)b)->used; return x < y ? -1 : x > y; }
void vk_tex_sweep(void) {
    if (++g_tex_frame % 300) return;
    uint64_t idle = 0, lru = 0, before = nvn_dirty_released();
    pthread_mutex_lock(&g_img_mu);
    pkg_age *v = NULL; size_t nv = 0, cap = 0;
    for (int m = 0; m < 2; m++) {
        nvn_hmap *h = m ? &g_by_serial : &g_by_key;
        for (uint32_t i = 0; i < h->cap; i++) {
            vkimg_t *im = h->vals[i];
            if (!im || !im->packaged || im->pkg_released || !im->pkg_mem) continue;
            if (g_tex_frame - im->pkg_used >= PKG_IDLE) { nvn_dirty_release(im->pkg_mem, im->pkg_len); im->pkg_released = 1; idle++; continue; }
            if (g_tex_frame - im->pkg_used < PKG_KEEP) continue;
            if (nv == cap) { cap = cap ? cap * 2 : 4096; pkg_age *nw = realloc(v, cap * sizeof *v); if (!nw) break; v = nw; }
            v[nv++] = (pkg_age){im->pkg_used, im};
        }
    }
    { int vk_pool_remap_ro(void *mem, size_t len); int nvn_dirty_defrag(int (*)(void *, size_t)); struct timespec t0, t1; clock_gettime(CLOCK_MONOTONIC, &t0); int d = nvn_dirty_defrag(vk_pool_remap_ro); clock_gettime(CLOCK_MONOTONIC, &t1); static uint64_t nd;
        if (d && (nd += d) <= 8) VKLOG("dirty-page tracking: %d pool(s) mapped again in one piece in %.1f ms (%llu so far)", d, (t1.tv_sec - t0.tv_sec) * 1e3 + (t1.tv_nsec - t0.tv_nsec) / 1e6, (unsigned long long)nd); }
    int runs = nvn_dirty_runs();
    if (runs > PKG_RUNS && nv) {   // the least recently drawn first, in batches, until the runs are well under the budget
        qsort(v, nv, sizeof *v, pkg_age_cmp);
        for (size_t i = 0; i < nv && runs > PKG_RUNS * 3 / 4; ) {
            for (size_t e = i + 256; i < nv && i < e; i++) { nvn_dirty_release(v[i].im->pkg_mem, v[i].im->pkg_len); v[i].im->pkg_released = 1; lru++; }
            runs = nvn_dirty_runs();
        }
    }
    pthread_mutex_unlock(&g_img_mu);
    free(v);
    static uint64_t total; total += idle + lru;
    if (g_tex_frame % 3000 == 0) VKLOG("images: %llu live, %.0f MB of textures, %llu evicted so far (a newer texture over their memory), %llu of them size variants of a render target (DM_VK_RT_VARIANT_KEEP)",
                                       (unsigned long long)g_img_n, g_img_bytes / 1048576.0, (unsigned long long)g_img_evicted, (unsigned long long)g_img_evicted_rtv);
    if ((idle || lru) && (g_tex_frame % 3000 == 0 || lru)) VKLOG("packaged textures: %llu not drawn for %d presents and %llu least recently drawn released their write protection (%llu pages; %llu so far); %d protected runs",
                    (unsigned long long)idle, PKG_IDLE, (unsigned long long)lru, (unsigned long long)(nvn_dirty_released() - before), (unsigned long long)total, runs);
}
// Uploaded images the game has not looked up for idle presents (the replay thread, at a submission: gfx_vk_core.c vk_mem_tick, as evict_overlaps drops images inside a
// lookup there): their texels are still in their storage, and one drawn again is made and uploaded from it at its next lookup (vk_tex: it is CPU-written, or packaged).
// Images kept their memory until their pool went, and pools of loaded areas live for good: Super Mario Odyssey held 493 images (270 MB) beside its pools, on an 8 GB
// AYN Thor that Android's low-memory killer ended it on. Only under memory pressure (gfx_vk_core.c g_mem_pressure). Images the GPU wrote (gpu_w), linear copies (lin_mem),
// images drawn into through a block-compressed stand-in (bc_draw: the GPU copied its blocks back into them, and gpu_w is the stand-in's) and images with no storage key
// stay: their memory alone holds what they show
static int idle_img(const vkimg_t *im, uint64_t idle) { return im->packaged && !im->gpu_w && !im->lin_mem && !im->bc_draw && im->looked && g_tex_frame - im->used >= idle; }
uint64_t vk_tex_drop_idle(uint64_t idle, uint64_t *n_out) {
    uint64_t bytes = 0, n = 0;
    pthread_mutex_lock(&g_img_mu);
    for (int k = 64; k == 64;) {
        akey ks[64]; k = 0;
        for (uint32_t i = 0; i < g_by_key.cap && k < 64; i++) { vkimg_t *im = g_by_key.vals[i]; if (im && idle_img(im, idle)) memcpy(&ks[k++], g_by_key.keys + (size_t)i * g_by_key.klen, sizeof ks[0]); }
        for (int j = 0; j < k; j++) { vkimg_t *im = nvn_hm_get(&g_by_key, &ks[j]); if (!im) continue; nvn_hm_del(&g_by_key, &ks[j]); bytes += im->vk_bytes + cp_bytes(im); n++; img_drop(im); }
    }
    pthread_mutex_unlock(&g_img_mu);
    *n_out = n; return bytes;
}
// The live images and their memory as the driver sized it (block-compressed stand-ins, 3D copies, copies in other shapes and row copies included: summed here, so img_drop, the families
// and the stand-ins keep no count; the copies through their image's cp_bytes, cp_add above), and those vk_tex_drop_idle would take (the [mem] line: gfx_vk_core.c mem_line)
void vk_tex_mem(uint64_t idle, uint64_t *n, uint64_t *bytes, uint64_t *n_idle, uint64_t *idle_bytes) {
    pthread_mutex_lock(&g_img_mu);
    *n = g_img_n; *bytes = *n_idle = *idle_bytes = 0;
    for (int tb = 0; tb < 2; tb++) { const nvn_hmap *m = tb ? &g_by_serial : &g_by_key;
        for (uint32_t i = 0; i < m->cap; i++) { vkimg_t *im = m->vals[i]; if (!im) continue;
            *bytes += im->vk_bytes + (im->bc_draw ? im->bc_draw->vk_bytes : 0) + cp_bytes(im);
            if (!tb && idle_img(im, idle)) { ++*n_idle; *idle_bytes += im->vk_bytes + cp_bytes(im); } } }
    pthread_mutex_unlock(&g_img_mu);
}
// What the live images are (DM_VK_IMG_HIST, with each [mem] line): Luigi's Mansion 3 on an 8 GB device reached `images 1008 (2673 MB ...)` within 95 s and was killed, and the
// trim freed 2 MB, as none of its images is packaged (its textures get their content from GPU copies, so idle_img never takes them). By kind (an attachment once, GPU-written,
// packaged, other) with those not looked up for PKG_IDLE presents counted, and the 12 largest groups of one format and size. The stand-in of a block-compressed image
// (bc_draw), a 3D copy (as3d), copies in other shapes (shp) and a row copy (tb2d) count in their image's bytes, as in vk_tex_mem (cp_bytes). The fields are copied under g_img_mu; sorting and logging are after it
typedef struct { uint64_t bytes; uint32_t w, h, d, layers, levels, samples; int kind, nvn, vk, idle; } hist_img;
typedef struct { hist_img k; uint64_t bytes; uint32_t n, idle; } hist_grp;
static int hist_key_cmp(const void *a, const void *b) {
    const hist_img *x = a, *y = b;
#define HC(f) if (x->f != y->f) return x->f < y->f ? -1 : 1;
    HC(kind) HC(nvn) HC(vk) HC(w) HC(h) HC(d) HC(layers) HC(levels) HC(samples)
#undef HC
    return 0;
}
static int hist_grp_cmp(const void *a, const void *b) { uint64_t x = ((const hist_grp *)a)->bytes, y = ((const hist_grp *)b)->bytes; return x < y ? 1 : x > y ? -1 : 0; }
void vk_tex_hist_log(void) {
    static const char *const kn[4] = {"rt", "gpu_w", "packaged", "other"};
    pthread_mutex_lock(&g_img_mu);
    size_t cap = (size_t)g_img_n + 64, n = 0;
    hist_img *v = malloc(cap * sizeof *v);
    if (!v) { pthread_mutex_unlock(&g_img_mu); return; }
    for (int tb = 0; tb < 2; tb++) { const nvn_hmap *m = tb ? &g_by_serial : &g_by_key;
        for (uint32_t i = 0; i < m->cap && n < cap; i++) { const vkimg_t *im = m->vals[i]; if (!im) continue;
            hist_img *e = &v[n++];
            e->kind = im->rt_last ? 0 : im->gpu_w ? 1 : im->packaged ? 2 : 3;
            e->bytes = im->vk_bytes + (im->bc_draw ? im->bc_draw->vk_bytes : 0) + cp_bytes(im);
            e->nvn = im->nvn_format; e->vk = (int)im->fmt; e->w = im->w; e->h = im->h; e->d = im->d; e->layers = im->layers; e->levels = im->levels; e->samples = im->samples;
            e->idle = g_tex_frame - im->used >= PKG_IDLE; } }
    pthread_mutex_unlock(&g_img_mu);
    uint64_t kb[4] = {0}, kib[4] = {0}; unsigned kc[4] = {0}, kic[4] = {0};
    for (size_t i = 0; i < n; i++) { int k = v[i].kind; kc[k]++; kb[k] += v[i].bytes; if (v[i].idle) { kic[k]++; kib[k] += v[i].bytes; } }
    VKLOG("[mem] images by kind: %s %u (%.0f MB, idle %u %.0f MB), %s %u (%.0f MB, idle %u %.0f MB), %s %u (%.0f MB, idle %u %.0f MB), %s %u (%.0f MB, idle %u %.0f MB)",
          kn[0], kc[0], kb[0] / 1048576.0, kic[0], kib[0] / 1048576.0, kn[1], kc[1], kb[1] / 1048576.0, kic[1], kib[1] / 1048576.0,
          kn[2], kc[2], kb[2] / 1048576.0, kic[2], kib[2] / 1048576.0, kn[3], kc[3], kb[3] / 1048576.0, kic[3], kib[3] / 1048576.0);
    hist_grp *g = n ? malloc(n * sizeof *g) : NULL; size_t ng = 0;
    if (g) {
        qsort(v, n, sizeof *v, hist_key_cmp);
        for (size_t i = 0; i < n; i++) {
            if (!ng || hist_key_cmp(&g[ng - 1].k, &v[i])) { g[ng].k = v[i]; g[ng].bytes = 0; g[ng].n = g[ng].idle = 0; ng++; }
            g[ng - 1].bytes += v[i].bytes; g[ng - 1].n++; g[ng - 1].idle += v[i].idle;
        }
        qsort(g, ng, sizeof *g, hist_grp_cmp);
        for (size_t i = 0; i < ng && i < 12; i++) { const hist_grp *r = &g[i];
            VKLOG("[mem] image group: %s nvn %#x vk %d %ux%ux%u layers %u levels %u samples %u: %u images, %.1f MB (%.1f MB each), idle %u",
                  kn[r->k.kind], (unsigned)r->k.nvn, r->k.vk, (unsigned)r->k.w, (unsigned)r->k.h, (unsigned)r->k.d, (unsigned)r->k.layers, (unsigned)r->k.levels, (unsigned)r->k.samples,
                  (unsigned)r->n, r->bytes / 1048576.0, r->bytes / 1048576.0 / r->n, (unsigned)r->idle); }
    }
    free(g); free(v);
}
// The keys are gathered first, 64 a pass, then deleted (a delete rehashes the table): a rescan from the start after each delete went over the whole table once per image,
// under the lock the replay's texture lookups take, for each of the pools Pokémon Scarlet drops while a capture loads
void vk_tex_drop_pool(const void *pool) {   // the pool is finalized: its textures' images go once the GPU is done with them
    pthread_mutex_lock(&g_img_mu); uint64_t dropped = 0;
    for (int n = 64; n == 64;) {
        akey ks[64]; n = 0;
        for (uint32_t i = 0; i < g_by_key.cap && n < 64; i++) {
            if (!g_by_key.vals[i]) continue;
            memcpy(&ks[n], g_by_key.keys + (size_t)i * g_by_key.klen, sizeof ks[n]);
            if (ks[n].pool == (uint64_t)(uintptr_t)pool) n++;
        }
        for (int j = 0; j < n; j++) { vkimg_t *im = nvn_hm_get(&g_by_key, &ks[j]); if (!im) continue; nvn_hm_del(&g_by_key, &ks[j]); img_drop(im); dropped++; }
    }
    pthread_mutex_unlock(&g_img_mu);
    if (dropped) vk_ev(VKEV_IMG_DROP, (uint64_t)(uintptr_t)pool, dropped, 0);
}
// CPU-written textures (WriteTexels / a dirty first use): packaged from now on
static nvn_hmap g_cpu_written = {.klen = sizeof(uint64_t)}; static pthread_mutex_t g_cw_mu = PTHREAD_MUTEX_INITIALIZER;
void mtl_tex_cpu_written(const tex_t *t) { if (!t->serial) return; pthread_mutex_lock(&g_cw_mu); nvn_hm_put(&g_cpu_written, &t->serial, (void *)1); pthread_mutex_unlock(&g_cw_mu); }
// Linear textures (LINEAR) in a pool are their storage on the Switch: the CPU writes the pool memory and the GPU reads it (Metal's tex_linear makes them on the pool buffer).
// Hades II rasterizes its glyphs on the CPU into a 1024x1216 R8 IMAGE|LINEAR atlas (pool CPU_UNCACHED|GPU_CACHED, no flush, no WriteTexels) and decodes its Bink movies
// into linear planes: as GPU-only images of zeros all text, the title art and the movies were blank. A Vulkan image cannot be bound to the pool's memory (a dedicated
// AHardwareBuffer import, bound to its buffer), so each upload command buffer that a submission's draws need it in copies it from the pool buffer on the GPU (lin_copy).
// The packaged path (CPU upload, re-upload on written pages) is the fallback; as the only path the page faults of the CPU's writes cost Hades II about 120 a frame and
// 2 million while loading. Not LINEAR_RENDER_TARGET: the GPU draws into those, and a copy from storage would replace what it drew
static int linear_tex(const tex_t *t) { return t->pool && (t->d.flags & (NVN_TEXTURE_FLAGS_LINEAR | NVN_TEXTURE_FLAGS_LINEAR_RENDER_TARGET)) == NVN_TEXTURE_FLAGS_LINEAR; }
// lin_copy takes LINEAR_RENDER_TARGET textures too: Super Mario Bros. Wonder's CPU writes its sky's four 64x1 RGBA16F gradients straight into such textures (NVN flags 0x40)
// that nothing draws into, and as GPU-only images of zeros the sky drew diagonal bands of saturated colour over every level. What the GPU draws into one (gpu_w) stays, as for a
// cleared or copied linear texture, until the CPU writes its storage again. The packaged path (linear_tex) still leaves them out: a re-upload there would replace a drawing
static int linear_storage(const tex_t *t) { return t->pool && (t->d.flags & (NVN_TEXTURE_FLAGS_LINEAR | NVN_TEXTURE_FLAGS_LINEAR_RENDER_TARGET)); }
extern uint64_t g_up_gen;
static int lin_copy(vkimg_t *im, const tex_t *t, const vkfmt_t *f) {   // 1 = the image holds its storage as of this upload buffer
    if (!linear_storage(t) || im->levels != 1 || im->d != 1 || im->layers != 1 || f->bw > 1 || f->bh > 1 || !f->bpb || im->aspect != VK_IMAGE_ASPECT_COLOR_BIT) return 0;
    size_t stride = t->d.stride ? t->d.stride : (size_t)im->w * f->bpb; VkBuffer b; VkDeviceSize o;
    if (stride % f->bpb || stride < (size_t)im->w * f->bpb || !vk_buf_at((uint64_t)(uintptr_t)t->mem, (uint64_t)stride * (im->h - 1) + (uint64_t)im->w * f->bpb, &b, &o) || o % f->bpb) return 0;
    // the GPU wrote it (a clear, a copy, a storage write): it holds that until the CPU writes its storage again, which its pages, set read-only, tell
    size_t len = stride * (im->h - 1) + (size_t)im->w * f->bpb;
    if (im->gpu_w && !im->lin_mem) { nvn_dirty_protect(t->mem, len); im->lin_stamp = nvn_dirty_now(); im->lin_span = nvn_dirty_span(t->mem, len); im->lin_mem = t->mem; im->lin_len = len; return 1; }
    if (im->gpu_w) { if (!nvn_dirty_since_span(im->lin_span, t->mem, len, im->lin_stamp)) return 1; nvn_dirty_release(im->lin_mem, im->lin_len); im->lin_mem = NULL; im->gpu_w = 0; im->lin_gen = 0; }
    VkCommandBuffer cb = vk_upload_cmd();
    if (im->lin_gen == g_up_gen) return 1;
    im->lin_gen = g_up_gen; im->cgen++;
    vk_img_barrier_all(cb);   // after the reads of earlier submissions
    if (im->layout != VK_IMAGE_LAYOUT_GENERAL) vk_tex_prepare(cb, im);
    VkBufferImageCopy r = {o, (uint32_t)(stride / f->bpb), 0, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0, 0, 0}, {im->w, im->h, 1}};
    vkCmdCopyBufferToImage(cb, b, im->img, VK_IMAGE_LAYOUT_GENERAL, 1, &r);
    return 1;
}
// A texture the CPU filled before its first use, as nxnative's tex_cpu_content (nvn_mtl.m) takes it: a sampled block-compressed texture (BC and ASTC are not colour-renderable, so
// data in its storage at first use is the CPU's), or an uncompressed 3D texture with none of the flags below (upstream 6a16b7d3, #1050: Xenoblade Chronicles 3's particle steering
// fields, 10x10x10 RGBA8 and RGBA16F, flags 0; as GPU textures of zeros every send-off particle moved along (-1, -1, -1)). It is made CPU-written: uploaded now, again when its pages
// change. The compressed case was missing here: Xenoblade Chronicles 3's particle sprites (the husks' 128x128 BC7 sRGB, flags 0) were images of zeros, so the particle
// pixel shader read alpha 0 and discarded every pixel (no red husk particles, no send-off ones). A pool the CPU cannot access is filled from its storage once in the same way, as the
// Mac's tex_init_fill does (the game cannot write it again). DM_NVN_STORAGE_FIRST_USE=0 turns this off.
static int mem_any(const uint8_t *p, uint64_t n) {   // whether any byte is non-zero (stops at the first)
    uint64_t i = 0, v;
    for (; i + 8 <= n; i += 8) { memcpy(&v, p + i, 8); if (v) return 1; }
    for (; i < n; i++) if (p[i]) return 1;
    return 0;
}
// An uncompressed texture may alias a render target. Its CPU storage is not authoritative
// after the GPU wrote any overlapping image, even when this description is looked up for the first time. who: where not NULL, that image's fields, copied under the lock
static int cpu_storage_gpu_written(const tex_t *t, vkimg_t *who) {
    int written = 0;
    pthread_mutex_lock(&g_img_mu);
    for (uint32_t i = 0; i < g_by_key.cap; i++) {
        const vkimg_t *im = g_by_key.vals[i];
        if (im && im->gpu_w && im->pool == (uint64_t)(uintptr_t)t->pool && im->off < t->off + (int64_t)t->L.size && t->off < im->off + im->size) { written = 1; if (who) *who = *im; break; }
    }
    pthread_mutex_unlock(&g_img_mu);
    return written;
}
// Whether a texture is one the IMAGE first-use path of cpu_content_tex takes (below): an uncompressed colour IMAGE texture, single-sample, with no packaged layout, in a pool the
// CPU can write (not virtual, not CPU_NO_ACCESS), not compressible (what the GPU renders into), linear, sparse, display or video; of any target with DM_NVN_CPU_IMAGE_FIRST_USE (2),
// a 3D one with DM_NVN_CPU_IMAGE3D_FIRST_USE (1); 0 otherwise. cpu_content_tex then takes it where its bytes are not zero and no GPU-written image overlaps them
static int cpu_image_first_use(const tex_t *t, const vkfmt_t *f) {
    static int img3d = -1, imgall = -1, on = -1;
    if (img3d < 0) { const char *e = getenv("DM_NVN_CPU_IMAGE3D_FIRST_USE"); img3d = e && atoi(e) != 0; }
    if (imgall < 0) { const char *e = getenv("DM_NVN_CPU_IMAGE_FIRST_USE"); imgall = e && atoi(e) != 0; }
    if (!img3d && !imgall) return 0;   // (every game but those whose profile opts in: two tests a lookup)
    if (on < 0) { const char *e = getenv("DM_NVN_STORAGE_FIRST_USE"); on = !e || atoi(e) != 0; }
    if (!on || !t->pool || t->has_layout || t->d.samples > 1 || (t->pool->flags & (NVN_MEMORY_POOL_FLAGS_VIRTUAL | NVN_MEMORY_POOL_FLAGS_CPU_NO_ACCESS))) return 0;
    if (f->compressed || f->dec || f->depth || f->stencil || !(t->d.flags & NVN_TEXTURE_FLAGS_IMAGE)) return 0;
    if (t->d.flags & (NVN_TEXTURE_FLAGS_COMPRESSIBLE | NVN_TEXTURE_FLAGS_LINEAR | NVN_TEXTURE_FLAGS_LINEAR_RENDER_TARGET | NVN_TEXTURE_FLAGS_SPARSE | NVN_TEXTURE_FLAGS_DISPLAY | NVN_TEXTURE_FLAGS_VIDEO_DECODE)) return 0;
    return imgall ? 2 : t->d.target == 2;
}
// Whether vk_tex asks cpu_content_tex at this lookup of im (first: its first use). Every texture at its first use, as before; a texture of the IMAGE first-use path again, once a
// present, while its image is neither packaged (cpu_content_tex took it: tracked from then on) nor written by the GPU (its image is then its content). ROMANCE OF THE THREE KINGDOMS 8
// REMAKE's battle trees came out black: their G-buffer pixel shader e3019175936f3d21 writes albedo.a from slot 2, a 1x1 R32F IMAGE default (pool flags 0xa2) whose storage held
// 1.0 while its image held 0 (DM_VK_TEXDUMP), with DM_NVN_CPU_IMAGE_FIRST_USE on; none of its kind was named among the IMAGE textures uploaded at their first use, so most likely
// its first use came before the CPU filled it (a first look finds zeros and leaves it), and as only the first use was asked, it stayed a GPU image of zeros (build 1.0.1-18).
// Asked again once a present (img_look), a fill after the first use is uploaded and tracked from the next present's first lookup on
static int cpu_content_ask(vkimg_t *im, const tex_t *t, const vkfmt_t *f, int first) {
    if (!first && (im->packaged || im->gpu_w || im->img_look == g_tex_frame + 1)) return 0;
    int img = cpu_image_first_use(t, f);
    if (!first && !img) return 0;
    if (img) im->img_look = g_tex_frame + 1;
    return 1;
}
static int cpu_content_tex(const tex_t *t, const vkfmt_t *f) {
    static int on = -1; if (on < 0) { const char *e = getenv("DM_NVN_STORAGE_FIRST_USE"); on = !e || atoi(e) != 0; }
    if (!on || !t->pool || t->has_layout || t->d.samples > 1) return 0;
    if (t->pool->flags & NVN_MEMORY_POOL_FLAGS_VIRTUAL) return 0;
    // A BC format decoded on the CPU (f->dec != 0, f->compressed == 0) is still block-compressed in guest memory.
    int guest_comp = f->compressed || f->dec;
    // COMPRESSIBLE leaves out what the GPU may render into, which a block-compressed format never is: there the flag says nothing about who wrote the storage. With the
    // profile's tex_cpu_uncached it does not leave such a texture out: Cardfight!! Vanguard Dear Days 2 sets the flag on every texture and copies its BC7 font arrays
    // (1024x1024, 4 to 18 layers) into CPU-uncached pools with no flush; left out, they were images of zeros and no text was drawn anywhere
    if (t->d.flags & ((DM_GAME_TEX_CPU_UNCACHED && guest_comp ? 0 : NVN_TEXTURE_FLAGS_COMPRESSIBLE) | NVN_TEXTURE_FLAGS_LINEAR | NVN_TEXTURE_FLAGS_LINEAR_RENDER_TARGET | NVN_TEXTURE_FLAGS_SPARSE)) return 0;
    int no_cpu = (t->pool->flags & NVN_MEMORY_POOL_FLAGS_CPU_NO_ACCESS) != 0;
    int initial_only = 0;
    // Opt-in (DM_NVN_CPU_IMAGE3D_FIRST_USE=1): an uncompressed 3D IMAGE texture in storage the CPU can write whose bytes are not zero at its first use, with no GPU-written image over
    // them, is CPU-written like a 3D texture without the flag (tracked: uploaded now, again when its pages change). ROMANCE OF THE THREE KINGDOMS 8 REMAKE's final colour pass
    // grades through a 32x32x32 RGBA8 LUT with IMAGE set, in a CPU_UNCACHED | GPU_CACHED pool the CPU filled; as an image of zeros its whole 3D map graded to
    // black behind the menus (Retroid Pocket 6, 1.0.1-13: the scene before that pass held light, the pass wrote 921,600 zero texels)
    // DM_NVN_CPU_IMAGE_FIRST_USE=1 takes every target so (1D, 2D, arrays, cube, 3D; not multisample, display or video): the same game's battle terrain blends its
    // materials by a 256x256x4 RGBA8 IMAGE array the CPU filled (317,775 bytes not zero), read as zeros, so every terrain pixel came out black under the fog (1.0.1-17);
    // its city trees too. Its render targets and storage images all carry COMPRESSIBLE (0xc), which the check above leaves out before this
    // Such a texture is looked at again once a present while its storage is zeros (cpu_content_ask), as the CPU may fill it after its first use; the zeros are found before the
    // overlap scan (a pass over every image), and each refusal is said (16 lines each; an overlap names the GPU-written image), so a device run tells the two apart
    int image3d = cpu_image_first_use(t, f);
    if (image3d && !mem_any(t->mem, t->L.size)) {
        static int nz; if (nz++ < 16) VKLOG("texture %ux%ux%u nvn format %#x target %d at pool %p+%#llx (flags %#x, pool flags %#x): an IMAGE texture of the first-use path whose storage is zeros at this look: left for a later look (once a present until the CPU fills it or the GPU writes it)",
                                            t->d.width, t->d.height, t->d.depth, t->d.format, t->d.target, (const void *)t->pool, (unsigned long long)t->off, t->d.flags, t->pool->flags);
        return 0; }
    vkimg_t gw;
    if (image3d && cpu_storage_gpu_written(t, &gw)) {
        static int nw; if (nw++ < 16) VKLOG("texture %ux%ux%u nvn format %#x target %d at pool %p+%#llx: an IMAGE texture of the first-use path whose storage the CPU filled, left out: a GPU-written image overlaps it (nvn format %#x, %ux%u, pool offset %#llx +%#llx)",
                                            t->d.width, t->d.height, t->d.depth, t->d.format, t->d.target, (const void *)t->pool, (unsigned long long)t->off, gw.nvn_format, gw.w, gw.h,
                                            (unsigned long long)gw.off, (unsigned long long)gw.size);
        return 0; }
    // IMAGE (a render target or storage image) does not exclude a compressed texture: BC and ASTC are neither, so its bytes at first use are the CPU's.
    if (!guest_comp && !image3d && (t->d.flags & NVN_TEXTURE_FLAGS_IMAGE)) {
        if (!no_cpu || t->d.target != NVN_TEXTURE_TARGET_2D) return 0;
        // Luigi's Mansion 3 binds prefilled R8 and RGB9E5 atlases this way. Profiles
        // can seed these images once, without treating their storage as CPU-writable.
        static int enabled = -1;
        if (enabled < 0) { const char *e = getenv("DM_NVN_CPU_NO_ACCESS_IMAGE_FIRST_USE"); enabled = e && atoi(e) != 0; }
        if (!enabled) return 0;
        initial_only = 1;
    }
    // CPU-filled 2D tables need the same first upload as compressed/3D textures. NieR's
    // 256x16 RGBA8 LUT had 16,384 nonzero storage bytes but an all-black GPU image; its
    // final colour pass consequently erased an otherwise correct title image.
    // CPU-accessible 2D storage has its own opt-in and uses the tracked upload path.
    static int tex2d = -1; if (tex2d < 0) { const char *e = getenv("DM_NVN_CPU_TEX2D_FIRST_USE"); tex2d = e && atoi(e) != 0; }
    if (!guest_comp && t->d.target != 2 && !image3d &&
        ((!initial_only && (!tex2d || no_cpu)) || f->depth || f->stencil ||
         (t->d.flags & (NVN_TEXTURE_FLAGS_DISPLAY | NVN_TEXTURE_FLAGS_VIDEO_DECODE)) || cpu_storage_gpu_written(t, NULL))) return 0;
    if (!mem_any(t->mem, t->L.size)) return 0;
    if (initial_only) {
        static int n;
        if (n++ < 16) VKLOG("texture %ux%u nvn format %#x at pool %p+%#llx: initial IMAGE data uploaded from CPU_NO_ACCESS storage",
                            t->d.width, t->d.height, t->d.format, (const void *)t->pool, (unsigned long long)t->off);
        return TEX_CONTENT_INITIAL;
    }
    if (image3d) { static int n3; if (n3++ < 16) VKLOG("texture %ux%ux%u nvn format %#x target %d at %p (flags %#x, pool flags %#x): an IMAGE texture the CPU filled before its first use: uploaded from its storage (DM_NVN_CPU_IMAGE%s_FIRST_USE)",
                                                       t->d.width, t->d.height, t->d.depth, t->d.format, t->d.target, (const void *)t->mem, t->d.flags, t->pool->flags, image3d == 2 ? "" : "3D"); }
    static int n; if (n++ < 8) VKLOG("texture %ux%ux%u nvn format %#x at %p (pool flags %#x): the CPU filled it before its first use: uploaded from its storage", t->d.width, t->d.height, t->d.depth, t->d.format, (const void *)t->mem, t->pool->flags);
    mtl_tex_cpu_written(t);
    return TEX_CONTENT_TRACKED;
}
static int packaged_tex(const tex_t *t) {
    if (t->has_layout || linear_tex(t) || sparse_tex(t)) return 1;
    pthread_mutex_lock(&g_cw_mu); int r = nvn_hm_get(&g_cpu_written, &t->serial) != NULL; pthread_mutex_unlock(&g_cw_mu);
    return r;
}
void mtl_tex_init(const tex_t *t) { (void)t; }
// A released serial's mark goes once no queued job can still bind it: under asynchronous replay (nvn_jobs_queued, hle_nvn.c) a texture Finalized between submit and replay is still
// drawn by that submission, whose first use of it decides its content, and a mark deleted at once would have made it a GPU-only image of zeros there. The deletion waits for the
// replay of the first job queued after the release (vk_tex_release_drain, from vk_exec_reset); without a replay thread it is at once
uint64_t nvn_jobs_queued(void); uint64_t nvn_replaying_job(void);
typedef struct { uint64_t serial, seq; } cwrel_t;
static cwrel_t *g_cwrel; static int g_ncwrel, g_capcwrel;   // under g_cw_mu
void mtl_tex_release(tex_t *t) {   // images belong to their storage key, dropped with the pool; the serial's CPU-written mark goes (serials are never reused: kept, the table grew by one entry per CPU-written texture made)
    if (!t->serial) return;
    hf_drop_serial(t->serial);   // its host movie frames (the image keeps the one uploaded)
    uint64_t seq = nvn_jobs_queued();
    pthread_mutex_lock(&g_cw_mu);
    if (!seq) nvn_hm_del(&g_cpu_written, &t->serial);
    else if (nvn_hm_get(&g_cpu_written, &t->serial)) {
        if (g_ncwrel == g_capcwrel) { g_capcwrel = g_capcwrel ? 2 * g_capcwrel : 256; g_cwrel = realloc(g_cwrel, sizeof *g_cwrel * (size_t)g_capcwrel); if (!g_cwrel) die("[vk] texture release list allocation failed"); }
        g_cwrel[g_ncwrel++] = (cwrel_t){t->serial, seq};
    }
    pthread_mutex_unlock(&g_cw_mu);
}
void vk_tex_release_drain(void) {   // the replay thread, at each submission (vk_exec_reset): the releases made before the job being replayed was queued
    uint64_t job = nvn_replaying_job(); if (!job) return;
    pthread_mutex_lock(&g_cw_mu);
    int o = 0; for (int i = 0; i < g_ncwrel; i++) { if (g_cwrel[i].seq < job) nvn_hm_del(&g_cpu_written, &g_cwrel[i].serial); else g_cwrel[o++] = g_cwrel[i]; }
    g_ncwrel = o;
    pthread_mutex_unlock(&g_cw_mu);
}
int mtl_tex_gpu_owned(uint64_t serial) { (void)serial; return 0; }

// ---- depth texels as floats ----
// A depth texture read where Vulkan cannot read its depth: under a texel buffer binding (its row 0, vk_tbuf_view_2d) or a sampled 3D binding (its 3D copy, as3d_get). Romance of the
// Three Kingdoms 8 Remake's vertex shader d07ed992f95ff00f fetches slots 0 and 1 as texel buffers where the game leaves its 1280x720 DEPTH24_STENCIL8 depth buffer bound, and samples
// a sampler3D (binding 3; slots 8 and 9 are its 3D images) where it leaves its 1024x1024 DEPTH16 shadow map. On the Switch the header decides, and a depth texture sampled or fetched without a comparison reads its depth
// as the first component of (d, 0, 0, 1), as in GL. Its depth aspect is copied into a buffer (vkCmdCopyImageToBuffer), which a colour format reads (vk_depth_float_fmt: R16_UNORM for
// D16, R32_SFLOAT for D32F); D24 words are made floats on the GPU first (shaders/d24float.comp). The copy goes through a scratch buffer of this file's (stage_image), which the caller
// copies out of, so the copies themselves need no storage usage; each dispatch takes a descriptor set of the submission's pools (vk_alloc_set: the set lives as long as the commands
// that read it). The same buffer stages the copies Vulkan makes only through a buffer: between a 1D image and a 2D or 3D one (a 1D texture's 3D copy, "reads in another shape"). Recorded in the upload command buffer, after the caller's full barrier (ordering it after the depth image's writes and the earlier reads of the scratch buffer); the
// barriers here order the copy into it, the dispatch and the caller's copy out of it (transfer write, then compute read and write, then transfer read). The compute pipeline is bound
// in the upload command buffer, whose state the replay's dispatches (in its main command buffers) never see
#include "d24float_comp.spv.h"
enum { DZF_MAX = 16 << 20 };   // the scratch buffer's size at most: a 3D copy's levels of a depth layer (AS3D_MAX of image memory, at most 4 bytes a texel) fit
static struct { VkPipeline p; VkPipelineLayout pl; VkDescriptorSetLayout dl; VkBuffer b; VkDeviceMemory m; VkDeviceSize n; int bad; } g_dzf;   // (the replay thread's)
static int dzf_dsl(void) {   // the passes' descriptor set layout, one storage buffer (the D24 pass's and the channel mapping's below): 1, or 0 where it cannot be made
    static int bad;
    if (g_dzf.dl || bad) return !bad;
    VkDescriptorSetLayoutBinding lb = {0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL};
    VkDescriptorSetLayoutCreateInfo li = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, NULL, 0, 1, &lb};
    if (vkCreateDescriptorSetLayout(V.dev, &li, NULL, &g_dzf.dl)) { g_dzf.dl = VK_NULL_HANDLE; bad = 1; return 0; }
    void vk_dsl_register(VkDescriptorSetLayout l, const VkDescriptorSetLayoutBinding *b, uint32_t n); vk_dsl_register(g_dzf.dl, &lb, 1);   // (what vk_alloc_set counts)
    return 1;
}
// a compute pipeline of the passes' layout from SPIR-V (spv, bytes long) with pc bytes of push constants: 1, or 0 where it cannot be made
static int dzf_pipe(const uint32_t *spv, size_t bytes, uint32_t pc, VkPipelineLayout *pl, VkPipeline *p) {
    *p = VK_NULL_HANDLE;
    if (!dzf_dsl()) return 0;
    VkPushConstantRange pr = {VK_SHADER_STAGE_COMPUTE_BIT, 0, pc};
    VkShaderModuleCreateInfo mi = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, bytes, spv}; VkShaderModule sm = VK_NULL_HANDLE;
    VkPipelineLayoutCreateInfo pli = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, NULL, 0, 1, &g_dzf.dl, 1, &pr};
    int ok = !vkCreateShaderModule(V.dev, &mi, NULL, &sm) && !vkCreatePipelineLayout(V.dev, &pli, NULL, pl);
    if (ok) {
        VkComputePipelineCreateInfo ci = {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, NULL, 0, {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0, VK_SHADER_STAGE_COMPUTE_BIT, sm, "main", NULL}, *pl, VK_NULL_HANDLE, 0};
        if (vkCreateComputePipelines(V.dev, VK_NULL_HANDLE, 1, &ci, NULL, p)) { *p = VK_NULL_HANDLE; ok = 0; }
    }
    if (sm) vkDestroyShaderModule(V.dev, sm, NULL);
    return ok;
}
static int dzf_init(void) {   // the D24 pipeline: 1, or 0 where it cannot be made (said once)
    if (g_dzf.p || g_dzf.bad) return !g_dzf.bad;
    if (!dzf_pipe(d24float_comp_spv, sizeof d24float_comp_spv, 4, &g_dzf.pl, &g_dzf.p)) g_dzf.bad = 1;
    if (g_dzf.bad) VKLOG("[RED] the D24 depth-to-float compute pipeline could not be made: D24 depth textures under texel buffer or 3D bindings keep the dummy");
    return !g_dzf.bad;
}
static int dzf_buf(VkDeviceSize n) {   // the scratch buffer holds at least n bytes (grown by half again, the old one freed once the GPU is past this submission)
    if (g_dzf.n >= n) return 1;
    if (n > DZF_MAX) return 0;
    if (g_dzf.b) vk_defer_free_buffer(g_dzf.b, g_dzf.m);
    g_dzf.b = VK_NULL_HANDLE; g_dzf.m = VK_NULL_HANDLE; g_dzf.n = 0; n = n < (256u << 10) ? 256u << 10 : n + n / 2; if (n > DZF_MAX) n = DZF_MAX;
    VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, NULL, 0, n, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, VK_SHARING_MODE_EXCLUSIVE};
    if (vkCreateBuffer(V.dev, &bi, NULL, &g_dzf.b)) { g_dzf.b = VK_NULL_HANDLE; return 0; }
    VkMemoryRequirements req; vkGetBufferMemoryRequirements(V.dev, g_dzf.b, &req);
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, req.size, vk_mem_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT)};
    if (ai.memoryTypeIndex == UINT32_MAX || vkAllocateMemory(V.dev, &ai, NULL, &g_dzf.m)) { vkDestroyBuffer(V.dev, g_dzf.b, NULL); g_dzf.b = VK_NULL_HANDLE; g_dzf.m = VK_NULL_HANDLE; return 0; }
    if (vkBindBufferMemory(V.dev, g_dzf.b, g_dzf.m, 0)) { vkDestroyBuffer(V.dev, g_dzf.b, NULL); vkFreeMemory(V.dev, g_dzf.m, NULL); g_dzf.b = VK_NULL_HANDLE; g_dzf.m = VK_NULL_HANDLE; return 0; }
    g_dzf.n = n;
    return 1;
}
// im's regions r[0..n) (their aspect, and their bufferOffset in the scratch buffer, 4-byte aligned; bytes: the span they fill, a multiple of 4 where conv, or more where a pass
// writes after them: stage_swz) copied into the scratch buffer, D24 words made floats in place where conv, in the upload command buffer cb after the caller's barrier. The buffer,
// for the caller's copy out of it; VK_NULL_HANDLE (nothing recorded) where the pipeline or the buffer cannot be had or the span is over DZF_MAX
static VkBuffer stage_image(VkCommandBuffer cb, const vkimg_t *im, const VkBufferImageCopy *r, uint32_t n, VkDeviceSize bytes, int conv) {
    if ((conv && !dzf_init()) || !dzf_buf(bytes)) return VK_NULL_HANDLE;
    vkCmdCopyImageToBuffer(cb, im->img, VK_IMAGE_LAYOUT_GENERAL, g_dzf.b, n, r);
    vk_img_barrier_all(cb);   // the copy's writes before the dispatch's reads and writes (or the caller's copy out of the buffer)
    if (conv && bytes >= 4) {
        uint32_t words = (uint32_t)(bytes / 4), groups = (words + 63) / 64, gx = groups < 65535 ? groups : 65535, gy = (groups + gx - 1) / gx;
        VkDescriptorSet set = vk_alloc_set(g_dzf.dl);
        VkDescriptorBufferInfo bi = {g_dzf.b, 0, bytes};
        VkWriteDescriptorSet w = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, set, 0, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, NULL, &bi, NULL};
        vkUpdateDescriptorSets(V.dev, 1, &w, 0, NULL);
        vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, g_dzf.p);
        vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, g_dzf.pl, 0, 1, &set, 0, NULL);
        vkCmdPushConstants(cb, g_dzf.pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof words, &words);
        vkCmdDispatch(cb, gx, gy, 1);
        vk_img_barrier_all(cb);   // the dispatch's writes before the caller's copy out of the buffer
    }
    return g_dzf.b;
}
// Channel mappings on the GPU. A colour texture with a channel mapping under a texel buffer binding (vk_tbuf_view_2d), which a texel buffer view cannot apply, whose content is only
// on the GPU's side: the GPU draws into it, or its storage is none the CPU reads (no memory, linear or sparse), so its row cannot be mapped on the CPU from guest storage.
// Romance of the Three Kingdoms 8 Remake's vertex shader d07ed992f95ff00f fetches slot 3 as a texel buffer where the game leaves a 1024x1024 RGBA8 texture with a mapping in battle
// ([RED] "its channels are swizzled ... its storage is none the CPU reads", build 1.0.1-17). Its row 0 of level 0 (layer 0, slice 0: any target vk_tex_row_kind takes, one
// region) is copied into the scratch buffer as the image holds it (stage_image), and shaders/swzrow.comp moves each component's bits where the mapping puts them into
// four-component texels after the row, which the caller copies out. The moves are vk_swz_codes's, the table vk_swz_texels maps a row by on the CPU, so both paths write the
// same bytes for every format it maps (8, 16 and 32-bit UNORM, SNORM, float and integer components, BGRA8): bits are moved, not read as values and written back (a sampled view
// with the mapping would read an SNORM -128 as -1.0 and write -127, and would need a shader for each view type, 1D, 2D or 3D, and each of float, uint and sint). The passes'
// descriptor set layout, a pipeline and push constants of its own; its barriers as stage_image's conversion (transfer write, compute read and write, transfer read). An 8-bit sRGB
// row is written as linear halves through the CPU's table (vk_srgb_halves), recorded into the buffer after the mapped texels (vkCmdUpdateBuffer, 1 KB), so the GPU rounds nothing
// itself and its bits are the CPU path's
#include "swzrow_comp.spv.h"
typedef struct { uint32_t n, src, dst, nc, cb, sel, one, lut; } swz_pc;   // swzrow.comp's push constants, in its order
static struct { VkPipeline p; VkPipelineLayout pl; int bad; } g_swz;   // (the replay thread's)
static int swz_init(void) {   // the channel-mapping pipeline: 1, or 0 where it cannot be made (said once)
    if (g_swz.p || g_swz.bad) return !g_swz.bad;
    if (!dzf_pipe(swzrow_comp_spv, sizeof swzrow_comp_spv, sizeof(swz_pc), &g_swz.pl, &g_swz.p)) g_swz.bad = 1;
    if (g_swz.bad) VKLOG("[RED] the channel-mapping compute pipeline could not be made: colour textures with a channel mapping that the CPU cannot map keep the dummy under texel buffer bindings");
    return !g_swz.bad;
}
// im's row 0 of level 0 (layer 0, slice 0: n texels of nc components of cb bytes) with the mapping codes applied (vk_swz_codes; one: ONE's bits; srgb: 8-bit sRGB components, written
// as linear halves), in the scratch buffer, in the upload command buffer ucb after the caller's barrier. The buffer and *off, where its mapped texels start (n x 4 x cb bytes, an sRGB
// row's n x 8), for the caller's copy out of it; VK_NULL_HANDLE (nothing recorded) where the pipeline or the buffer cannot be had
static VkBuffer stage_swz(VkCommandBuffer ucb, const vkimg_t *im, uint32_t n, unsigned nc, unsigned cb, uint32_t one, uint32_t codes, int srgb, VkDeviceSize *off) {
    VkDeviceSize in = ((VkDeviceSize)n * nc * cb + 15) & ~(VkDeviceSize)15, out = (VkDeviceSize)n * 4 * (srgb ? 2 : cb), lut = in + ((out + 15) & ~(VkDeviceSize)15);   // (the row as the image holds it, the mapped texels, the sRGB table)
    VkDeviceSize total = srgb ? lut + 1024 : in + out;
    if (!swz_init() || !dzf_buf(total)) return VK_NULL_HANDLE;
    if (srgb) { uint16_t t[512]; vk_srgb_halves(t); vkCmdUpdateBuffer(ucb, g_dzf.b, lut, sizeof t, t); }   // (before the row's copy: stage_image's barrier orders both before the pass)
    VkBufferImageCopy r = {0, 0, 0, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0, 0, 0}, {n, 1, 1}};
    VkBuffer b = stage_image(ucb, im, &r, 1, total, 0);   // (the buffer holds total already: not made again)
    if (!b) return VK_NULL_HANDLE;
    swz_pc pc = {n, 0, (uint32_t)(in / 4), nc, cb, codes, one, srgb ? (uint32_t)(lut / 4) : 0};
    uint32_t groups = (n + 63) / 64, gx = groups < 65535 ? groups : 65535, gy = (groups + gx - 1) / gx;
    VkDescriptorSet set = vk_alloc_set(g_dzf.dl);
    VkDescriptorBufferInfo bi = {b, 0, total};
    VkWriteDescriptorSet w = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, set, 0, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, NULL, &bi, NULL};
    vkUpdateDescriptorSets(V.dev, 1, &w, 0, NULL);
    vkCmdBindPipeline(ucb, VK_PIPELINE_BIND_POINT_COMPUTE, g_swz.p);
    vkCmdBindDescriptorSets(ucb, VK_PIPELINE_BIND_POINT_COMPUTE, g_swz.pl, 0, 1, &set, 0, NULL);
    vkCmdPushConstants(ucb, g_swz.pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof pc, &pc);
    vkCmdDispatch(ucb, gx, gy, 1);
    vk_img_barrier_all(ucb);   // the pass's writes before the caller's copy out of the buffer
    *off = in;
    return b;
}

// ---------------- views ----------------
typedef struct vview { VkImageView v; VkImageViewType type; VkFormat fmt; uint32_t lv0, nlv, ly0, nly; VkComponentMapping swz; VkImageAspectFlags aspect; int attach; VkImageUsageFlags usage; struct vview *next; } vview;   // attach: an attachment view (its usage differs from a sampling view's)
static nvn_hmap g_views = {.klen = sizeof(vkimg_t *)};   // vkimg_t* → vview list
static pthread_mutex_t g_view_mu = PTHREAD_MUTEX_INITIALIZER;
extern uint64_t g_tex_gen;
static void vk_tex_view_drop_all(vkimg_t *im) {
    pthread_mutex_lock(&g_view_mu);
    vview *v = nvn_hm_get(&g_views, &im); g_tex_gen++;
    while (v) { vview *n = v->next; vk_defer_free_view(v->v); free(v); v = n; }
    nvn_hm_del(&g_views, &im);
    pthread_mutex_unlock(&g_view_mu);
}
static VkComponentSwizzle swz_comp(int nvn) {   // NVN swizzle enum: 0 zero 1 one 2 R 3 G 4 B 5 A
    switch (nvn) { case 0: return VK_COMPONENT_SWIZZLE_ZERO; case 1: return VK_COMPONENT_SWIZZLE_ONE; case 2: return VK_COMPONENT_SWIZZLE_R; case 3: return VK_COMPONENT_SWIZZLE_G; case 4: return VK_COMPONENT_SWIZZLE_B; default: return VK_COMPONENT_SWIZZLE_A; }
}
static VkComponentSwizzle apply(VkComponentSwizzle outer, const VkComponentMapping *inner, VkComponentSwizzle self) {   // outer picks a channel of what inner produces
    if (outer == VK_COMPONENT_SWIZZLE_IDENTITY) outer = self;
    switch (outer) {
    case VK_COMPONENT_SWIZZLE_R: return inner->r == VK_COMPONENT_SWIZZLE_IDENTITY ? VK_COMPONENT_SWIZZLE_R : inner->r;
    case VK_COMPONENT_SWIZZLE_G: return inner->g == VK_COMPONENT_SWIZZLE_IDENTITY ? VK_COMPONENT_SWIZZLE_G : inner->g;
    case VK_COMPONENT_SWIZZLE_B: return inner->b == VK_COMPONENT_SWIZZLE_IDENTITY ? VK_COMPONENT_SWIZZLE_B : inner->b;
    case VK_COMPONENT_SWIZZLE_A: return inner->a == VK_COMPONENT_SWIZZLE_IDENTITY ? VK_COMPONENT_SWIZZLE_A : inner->a;
    default: return outer;
    }
}
static VkComponentMapping sample_swizzle(const VkComponentMapping *format, const tex_t *t, const view_t *v, int attachment) {
    if (attachment) return (VkComponentMapping){0};
    // NVN view selectors override texture selectors; both refer to the NVN
    // format's channels. Applying the texture first composes two selectors
    // and can turn a requested mask channel into a different component.
    int sw[4];
    if (v && v->set_swizzle) for (int c=0;c<4;c++) sw[c]=v->swz[c];
    else if (t->set_swz) for (int c=0;c<4;c++) sw[c]=(t->swz>>(3*c))&7;
    else return *format;
    return (VkComponentMapping){
        apply(swz_comp(sw[0]),format,VK_COMPONENT_SWIZZLE_R),
        apply(swz_comp(sw[1]),format,VK_COMPONENT_SWIZZLE_G),
        apply(swz_comp(sw[2]),format,VK_COMPONENT_SWIZZLE_B),
        apply(swz_comp(sw[3]),format,VK_COMPONENT_SWIZZLE_A)};
}
__thread VkFormat vk_view_fmt; __thread uint32_t vk_view_layers; __thread VkImageUsageFlags vk_view_usage;
__thread VkImageViewType vk_view_type; __thread VkImageAspectFlags vk_view_aspect; __thread uint32_t vk_view_samples; __thread int vk_view_of3d;   // (gfx_vk.h)
VkImageView vk_tex_view(const tex_t *t, const view_t *vw, int dim, int arrayed, int as_attachment, vkimg_t **img_out) {
    return vk_tex_view_as(t, vw, dim, arrayed, as_attachment, img_out, 0);
}
// Whether a block-compressed image drawn into through a view of format vf (one texel a block) takes a stand-in (vk_tex_view_as, DM_VK_BC_DRAW = mode), and the
// stand-in's size in blocks. Only where every level is whole in blocks of the stand-in's own chain, and its levels fit that chain: a 32x32x16 BC4 image of 6 levels
// is an 8x8x16 stand-in of 5 at most (Vulkan's mipLevels limit, max(width, height, depth)), so it keeps the direct path
static int bc_standin_ok(const vkimg_t *im, const vkfmt_t *cf, const vkfmt_t *vf, int mode, uint32_t *bw_out, uint32_t *bh_out) {
    if (!mode || !(mode > 1 || im->vtype == VK_IMAGE_VIEW_TYPE_3D) || !cf || !vf || !cf->compressed || cf->dec || vf->compressed || !cf->bw || !cf->bh || cf->bpb != vf->bpb || im->samples > 1) return 0;
    uint32_t bw = (im->w + cf->bw - 1) / cf->bw, bh = (im->h + cf->bh - 1) / cf->bh;
    for (uint32_t l = 0; l < im->levels; l++) { uint32_t w = im->w >> l ? im->w >> l : 1, h = im->h >> l ? im->h >> l : 1;
        if ((w + cf->bw - 1) / cf->bw != (bw >> l ? bw >> l : 1) || (h + cf->bh - 1) / cf->bh != (bh >> l ? bh >> l : 1)) return 0; }
    uint32_t m = bw > bh ? bw : bh, full = 1; if (im->vtype == VK_IMAGE_VIEW_TYPE_3D && im->d > m) m = im->d;
    while (m >> full) full++;
    if (im->levels > full) return 0;
    *bw_out = bw; *bh_out = bh; return 1;
}
// ---- 3D reads of 2D textures ----
// A shader that declares a 3D image over a 2D texture. Romance of the Three Kingdoms XIV's campaign map draws with a vertex shader (ae839f0c53f1f54c) whose slots 8 and 9 are
// sampler3D in the game's own reflection (sWind, sWindRipple, read with TEXS 3D.LZ): wind volumes its vertices sway by. Where no volume applies the game binds an 8x8 RGBA8 2D
// texture there (nvn target 1), its neutral one. On the Switch the texture's header decides how it is sampled, so the shader most likely reads that texture's texels at (u, v);
// in Vulkan a 3D descriptor over a 2D view is undefined (view_misfit, gfx_vk_exec.c), so the binding took a typed dummy of zeros ([RED], 16 and more times a binding every run)
// and the sway read zeros instead. Such a binding now reads a copy of the texture as a 3D image of depth 1 (as3d: its format, size, levels and format list; Vulkan
// copies a 2D layer into a 3D slice), made at the binding's first read and freed with the texture's image (img_drop_own: an eviction, its pool's end, the idle trim). The copy is
// recorded in the upload command buffer, which runs before the draws of its submission (or part), as the binding may be inside a render pass: there it follows the texture's own
// upload or first clear, after a full barrier that also orders it after the earlier submissions' reads of the copy (the buffer ends with one before the draws). It is copied
// again when the texture's content can have changed since: after a fill recorded on the CPU's side (cgen: an upload, a linear copy, a movie frame, the first clear) at the next
// read, and for a texture the GPU writes (gpu_w: an attachment, a storage image, a copy or clear destination, which keep no generation) once a present while it is read so,
// which takes what the draws before that upload buffer wrote (a write in the draws after it reaches the copy at the next present).
// A 2D array there gives one layer the same way. Romance of the Three Kingdoms 8 Remake's colour grading (pixel shader 630ae2257b5b832d, the main view's last pass) reads
// slots 3 and 4 with TEXS 3D.LZ (both sampler3D in the game's reflection) at the colour's log and gamma-2.2 encodings, the second mixed in by a uniform weight (c5 +0x14, and
// read only where it is above 0); in gameplay slot 4 holds a 1280x720 RGBA8 render target of 5 layers (nvn target 4): 32 [RED] lines a run, a dummy every frame. A 3D
// instruction carries no array index, so where the header decides the addressing it most likely reads the layer the header starts at, at (u, v), its third coordinate unused:
// the view's first layer, as this file's 2D reads of an array take (tex_view). The copy holds that layer alone (as3d_layer; a read through a view of another layer copies
// again, and two layers read in one upload command buffer get a [RED] line, as only the last reaches both). The other reading, the instruction's 3D addressing over the
// layers as slices (depth = the layer count, the third coordinate normalized over them), is not taken: neither is measured on the hardware, it would copy all the layers at
// each present (17.6 MB against 3.5 MB here), and in that pass neither gives a grading volume (a render target is no LUT: the game most likely leaves the slot stale with the
// weight at 0). A cube texture or a cube array there gives its layer 0 the same way (face +X of the view's first cube: Romance of the Three Kingdoms 8 Remake leaves a white 1x1 cube
// array, nvn target 9, under d07ed992f95ff00f's sampler3D bindings 1 and 3), a rectangle as a 2D one, a 1D texture or 1D array its row as a 3D image of w x 1 x 1 (through the
// scratch buffer below: Vulkan copies no 1D image into a 3D one), a block-compressed one its blocks where the device has 3D images of its format, else its levels of that layer
// decoded on the CPU from guest storage into bc_target's format while the GPU has not written it (as3d_bc_fill). Single-sample only, up to AS3D_MAX bytes a layer (a decoded
// copy: its own bytes): above it, or where the device has no 3D image of the format and size, the dummy and the [RED] line as before, which names the reason, as it does for the
// kinds the copy does not take. A block-compressed 1D texture is one of those (img_blocks): its row goes through the scratch buffer in texels of its format's size, and a row of
// blocks is no row of texels (a region one texel high cuts its 4x4 blocks, and its bytes a block are not a texel's); none was seen in a game.
// DM_VK_TEX3D_COPY=0 (live, gfx_vk_exec.c tex_desc_for): the dummy for all of them, as before
// A depth texture there takes a 3D copy in a colour format of its depth ("depth texels as floats" above: R16_UNORM for D16, R32_SFLOAT for D32F and for D24 made floats on the GPU),
// so a sample reads (d, 0, 0, 1), as a depth texture sampled without a comparison reads in NVN and GL. Romance of the Three Kingdoms 8 Remake's vertex shader d07ed992f95ff00f
// samples a sampler3D (binding 3; slots 8 and 9 are its 3D images) where the game leaves its 1024x1024 DEPTH16 shadow map bound: 18 [RED] lines in 0.6 s, a dummy each draw.
// Its levels go image (depth aspect) → buffer → (D24: the compute pass) → buffer → the copy's colour levels, copied again as a colour source's are: after a CPU-side fill, and
// once a present while the GPU writes it (a shadow map is drawn every frame: 2 MB a present for that DEPTH16 one). A stencil texture, or a combined one read through its stencil,
// keeps the dummy and the reason
// 12 MB a layer (its share of the image's memory as the driver sized it): a 1920x1080 RGBA8 or a 1280x720 RGBA16F layer with the driver's padding, the largest a game draws its
// frame in. A source the GPU writes is copied again once a present while it is read, so a copy moves at most 2 x 12 MB a present (0.7 GB/s at 30 presents, under 2% of an
// Adreno 740's bandwidth) and holds as much memory again; the 8x8 neutral texture above: 256 bytes, the grading pass's layer: 3.5 MB (was 4 MB a texture: that layer fit, but
// not the same target at 1080p). Each copy belongs to its texture's image (no count of them to run out: they go with it)
// A texture larger than the device's 3D images (maxImageDimension3D, or its format's maxExtent as a 3D image) gives the copy its levels from the first one a 3D image holds
// (as3d_base; only those, down the chain), so a read samples the same texture at a lower resolution (as a sampler whose LOD starts there would), not zeros: Romance of the Three
// Kingdoms 8 Remake leaves BC3 textures of 64x4096 and 4096x2048 under d07ed992f95ff00f's sampler3D binding 1, and an Adreno 740 under Turnip makes 3D images up to 2048 (and none
// of BC formats: their copy is decoded on the CPU, as above, from that level): 30 [RED] lines and a dummy each draw before (build 1.0.1-19). The 12 MB cap is the chosen levels'
// texels (as3d_bytes) and moves the first level down as the device's limits do: a 2048x2048 RGBA8 texture's copy starts at its 1024x1024 level (16 MB at level 0). Not measured on
// the hardware which level the Switch reads there either.
// A texture none of whose levels fits (one of a single level: the same game's 4096x2048 BC3 one under 160ff6c133d34079's sampler3D binding 9, 32 [RED] lines in build 1.0.1-20,
// after the first levels above) gives a copy of one level made on the CPU from guest storage (as3d_down_fill: vk_tex_down_level): its smallest level deswizzled (and decoded, where
// it holds blocks), halved with a box filter (vk_tex_down2) until a 3D image holds it within the cap (as3d_down: the halvings; a 4096x2048 BC3 one: 2048x1024 RGBA8, 8 MB), made again
// after a CPU-side fill. Only where its guest storage is its content (the CPU reads it, the GPU has not written it), and of the formats vk_tex_down_kind filters (not integer or
// packed ones, not depth); else the dummy and the [RED] line, which says which. The CPU's pass is long for a large level (a 4096x2048 BC3 one: 8 million texels decoded), once a fill
enum { AS3D_MAX = 12 << 20 };
uint64_t g_as3d_made, g_as3d_copies, g_as3d_binds, g_as3d_bytes;   // (gfx_vk.h)
// whether an image holds blocks (a compressed format the device samples as such; one decoded on the CPU at its upload holds texels): a copy of its row one texel high, through
// a buffer in texels of its format's size, would cut the blocks and misread their bytes as texels, so the 1D copies here and below refuse it
static int img_blocks(const vkimg_t *im) { const vkfmt_t *f = vk_fmt(im->nvn_format); return f && f->compressed && !f->dec; }
__thread const char *vk_view_no3d;
static const char *const as3d_why[] = {NULL, "larger than the device's 3D images or the 12 MB cap at each of its levels, and a depth texture (none is downscaled)",
                                       "the device has no 3D image of its format and size", "its image could not be made",
                                       "its depth format has no colour format that reads it", "the D24 depth-to-float compute pipeline could not be made",
                                       "larger than the device's 3D images or the 12 MB cap at each of its levels, and its content is only the GPU's (the CPU downscales from guest storage only)",
                                       "larger than the device's 3D images or the 12 MB cap at each of its levels, and the CPU has no box filter for its format (integer, packed, or another host format)"};   // (im->as3d_no: refused once)
// the largest 3D image of a format: its maxExtent (vkGetPhysicalDeviceImageFormatProperties) within the device's maxImageDimension3D (0: none given)
static VkExtent3D as3d_max(VkExtent3D e) { uint32_t m = V.props.limits.maxImageDimension3D; if (m) { if (e.width > m) e.width = m; if (e.height > m) e.height = m; } return e; }
// a copy's memory, as the cap reckons it: levels n of a w x h texture from level b (texels in blocks of bw x bh of bpb bytes)
static uint64_t as3d_bytes(uint32_t w, uint32_t h, uint32_t b, uint32_t n, unsigned bw, unsigned bh, unsigned bpb) {
    uint64_t t = 0;
    for (uint32_t l = b; l < b + n && l < 32; l++) { uint64_t lw = w >> l ? w >> l : 1, lh = h >> l ? h >> l : 1; t += (lw + bw - 1) / bw * ((lh + bh - 1) / bh) * bpb; }
    return t;
}
// the first of levels levels of a w x h texture whose size a 3D image of at most max holds and whose levels from it are within the cap (levels where none is)
static uint32_t as3d_level(uint32_t w, uint32_t h, uint32_t levels, VkExtent3D max, unsigned bw, unsigned bh, unsigned bpb) {
    uint32_t b = 0;
    while (b < levels && b < 32 && ((w >> b ? w >> b : 1) > max.width || (h >> b ? h >> b : 1) > max.height || as3d_bytes(w, h, b, levels - b, bw, bh, bpb) > AS3D_MAX)) b++;
    return b < 32 ? b : levels;
}
// whether a texture's guest storage is its image's content and the CPU reads it: block-linear memory, not sparse, and the GPU has not written the image (a CPU-made copy's source)
static int as3d_cpu_reads(const vkimg_t *im, const tex_t *t) {
    return t && t->mem && !sparse_tex(t) && !(t->d.flags & (NVN_TEXTURE_FLAGS_LINEAR | NVN_TEXTURE_FLAGS_LINEAR_RENDER_TARGET | NVN_TEXTURE_FLAGS_SPARSE)) && !im->gpu_w;
}
// the nvn format of a format bc_target decodes into (a decoded copy's own: tex_view then views it in that format, not the texture's block-compressed one)
static int nvn_of_decoded(VkFormat vk) {
    switch (vk) { case VK_FORMAT_R8_UNORM: return 0x01; case VK_FORMAT_R8_SNORM: return 0x02; case VK_FORMAT_R8G8_UNORM: return 0x0D; case VK_FORMAT_R8G8_SNORM: return 0x0E;
                  case VK_FORMAT_R8G8B8A8_SRGB: return 0x38; case VK_FORMAT_R16G16B16A16_SFLOAT: return 0x29; default: return 0x25; }
}
// The copy of im, empty (the device's limits from vkGetPhysicalDeviceImageFormatProperties); NULL and *no the reason (as3d_why) where there is none. Its sampling views take the
// formats im's do (tex_view): its format list where it has one (DM_VK_UBWC), MUTABLE_FORMAT where it had it. A depth image's copy is a colour image of its depth in one format
// (vk_depth_float_fmt), with no list, and its nvn format the colour one's (R16 0x06, R32F 0x0A); a block-compressed one the device has no 3D image of, in its decoded format
// (bc_target, nvn_of_decoded). Sampled and copied only: no storage or attachment usage. A 1D image's copy is w x 1 x 1 (its h is 1). Where the device's 3D images do not hold
// im's level 0 within the cap, the copy holds its levels from the first one they hold so (as3d_base, as3d_level; a decoded copy's in the decoded format's limits); where they hold
// none, one level halved on the CPU (as3d_down, from its smallest level, as3d_base; t: its texture, whose guest storage it is made from)
static vkimg_t *as3d_new(const vkimg_t *im, const tex_t *t, int *no) {
    VkImageUsageFlags u = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    VkImageCreateFlags fl = im->cflags & VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT; VkImageFormatProperties fp;
    VkFormat fmt = im->fmt, fmt2 = im->fmt2; int fixed = im->fixed_fmt, nvn = im->nvn_format;
    const vkfmt_t *bf = vk_fmt(im->nvn_format);
    unsigned bw = 1, bh = 1, bpb = bf ? (bf->dec ? bf->dbpp : bf->bpb) : 4;   // (the copy's texels, in blocks where it keeps them: as3d_bytes)
    if (bf && bf->compressed && !bf->dec) { bw = bf->bw ? bf->bw : 1; bh = bf->bh ? bf->bh : 1; }
    if (im->aspect != VK_IMAGE_ASPECT_COLOR_BIT) {
        unsigned bytes; int conv;
        if (!vk_depth_float_fmt(im->fmt, &fmt, &bytes, &conv)) { *no = 4; return NULL; }
        if (conv && !dzf_init()) { *no = 5; return NULL; }
        fmt2 = VK_FORMAT_UNDEFINED; fixed = 0; fl = 0; nvn = fmt == VK_FORMAT_R16_UNORM ? 0x06 : 0x0A; bw = bh = 1; bpb = bytes;
    }
    int q = !vkGetPhysicalDeviceImageFormatProperties(V.pd, fmt, VK_IMAGE_TYPE_3D, VK_IMAGE_TILING_OPTIMAL, u, fl, &fp), dec = 0;
    uint32_t base = q ? as3d_level(im->w, im->h, im->levels, as3d_max(fp.maxExtent), bw, bh, bpb) : 0;
    int ok = q && base < im->levels && fp.maxMipLevels >= im->levels - base;
    if (!ok && im->aspect == VK_IMAGE_ASPECT_COLOR_BIT && bf && bf->compressed && !bf->dec && bf->vk >= VK_FORMAT_BC1_RGB_UNORM_BLOCK && bf->vk <= VK_FORMAT_BC7_SRGB_BLOCK) {
        vkfmt_t df = *bf; bc_target(&df);   // (blocks the device has no 3D image of, or none of whose levels fits: their texels, decoded on the CPU; its own bytes, more than its blocks')
        fmt = df.vk; fmt2 = VK_FORMAT_UNDEFINED; fixed = 0; fl = 0; nvn = nvn_of_decoded(df.vk); bw = bh = 1; bpb = df.dbpp; dec = 1;
        q = !vkGetPhysicalDeviceImageFormatProperties(V.pd, fmt, VK_IMAGE_TYPE_3D, VK_IMAGE_TILING_OPTIMAL, u, fl, &fp);
        base = q ? as3d_level(im->w, im->h, im->levels, as3d_max(fp.maxExtent), 1, 1, df.dbpp) : 0;
        ok = q && base < im->levels && fp.maxMipLevels >= im->levels - base;
    }
    if (!ok && !q) { *no = 2; return NULL; }
    uint32_t w, h, levels, down = 0;
    if (!ok) {   // no level a 3D image holds within the cap: the smallest, halved on the CPU from guest storage until one does (as3d_down_fill)
        unsigned dn, dcb; VkExtent3D mx = as3d_max(fp.maxExtent);
        if (im->aspect != VK_IMAGE_ASPECT_COLOR_BIT) { *no = 1; return NULL; }
        if (!vk_tex_down_kind(fmt, &dn, &dcb) || dn * dcb != bpb || (!dec && (!bf || bf->vk != im->fmt))) { *no = 7; return NULL; }   // (guest texels in the copy's format)
        if (!as3d_cpu_reads(im, t)) { *no = 6; return NULL; }
        base = im->levels - 1; uint32_t sw = im->w >> base ? im->w >> base : 1, sh0 = im->h >> base ? im->h >> base : 1;
        do { down++; w = sw >> down ? sw >> down : 1; h = sh0 >> down ? sh0 >> down : 1; } while ((w > mx.width || h > mx.height || (uint64_t)w * h * bpb > AS3D_MAX) && down < 32);
        levels = 1;
        static int nd; if (nd++ < 16) VKLOG("texture %ux%u (%u levels, nvn format %#x) read as a 3D image: none of its levels fits the device's 3D images of %s (up to %ux%u) within the 12 MB cap: its 3D copy is its level %u (%ux%u) halved %u times on the CPU from guest storage%s (%ux%u)",
                                            im->w, im->h, im->levels, im->nvn_format, dec ? "the decoded format" : "its format", mx.width, mx.height, base, sw, sh0, down, dec ? ", decoded" : "", w, h);
    } else {
        w = im->w >> base ? im->w >> base : 1; h = im->h >> base ? im->h >> base : 1; levels = im->levels - base;
        if (base) { static int nb; if (nb++ < 16) VKLOG("texture %ux%u (%u levels, nvn format %#x) read as a 3D image: its 3D copy holds its levels from %u (%ux%u, %u levels%s), the first the device's 3D images of %s hold (up to %ux%u) within the 12 MB cap",
                                                          im->w, im->h, im->levels, im->nvn_format, base, w, h, levels, dec ? ", decoded on the CPU" : "", dec ? "the decoded format" : "its format",
                                                          as3d_max(fp.maxExtent).width, as3d_max(fp.maxExtent).height); }
    }
    vkimg_t *sh = calloc(1, sizeof *sh); if (!sh) { *no = 3; return NULL; }
    sh->w = w; sh->h = h; sh->d = 1; sh->layers = 1; sh->levels = levels; sh->as3d_base = base; sh->as3d_down = down; sh->samples = 1; sh->target = NVN_TEXTURE_TARGET_3D; sh->nvn_format = nvn;
    sh->fmt = fmt; sh->vtype = VK_IMAGE_VIEW_TYPE_3D; sh->aspect = VK_IMAGE_ASPECT_COLOR_BIT; sh->fixed_fmt = fixed; sh->fmt2 = fmt2; sh->usage = u; sh->cflags = fl;
    VkFormat fls[2] = {fmt, fmt2}; VkImageFormatListCreateInfo fli = {VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO, NULL, fmt2 ? 2u : 1u, fls};
    VkImageCreateInfo ci = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, fixed ? &fli : NULL, fl, VK_IMAGE_TYPE_3D, fmt, {w, h, 1}, levels, 1, VK_SAMPLE_COUNT_1_BIT,
                            VK_IMAGE_TILING_OPTIMAL, u, VK_SHARING_MODE_EXCLUSIVE, 0, NULL, VK_IMAGE_LAYOUT_UNDEFINED};
    if (vkCreateImage(V.dev, &ci, NULL, &sh->img)) { free(sh); *no = 3; return NULL; }
    VkMemoryRequirements req; vkGetImageMemoryRequirements(V.dev, sh->img, &req); VkDeviceSize moff; sh->vk_bytes = req.size;
    if (!(sh->mem = vk_image_memory(&req, vk_mem_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT), &moff, &sh->sub))) {
        vkDestroyImage(V.dev, sh->img, NULL); free(sh); *no = 3; return NULL; }
    VKCHK(vkBindImageMemory(V.dev, sh->img, sh->mem, moff));
    sh->layout = VK_IMAGE_LAYOUT_UNDEFINED;
    return sh;
}
// A block-compressed image's levels of layer ly decoded on the CPU from its texture's guest storage (t: its blocks deswizzled level by level, bc_decode into bc_target's format) and
// uploaded into its decoded copy sh through scratch memory, in cb after as3d_copy's barrier. Only while the GPU has not written the image (its guest storage is then its content) and
// its storage is block-linear memory the CPU reads. 1: recorded
// im's level as3d_base of layer ly halved as3d_down times on the CPU from its texture's guest storage (vk_tex_down_level: deswizzled, decoded where it holds blocks; t->d in the
// image's own format) and uploaded into sh's one level through scratch memory, in cb after as3d_copy's barrier. Only while the guest storage is the image's content (as3d_cpu_reads).
// 1: recorded
static int as3d_down_fill(VkCommandBuffer cb, vkimg_t *sh, const vkimg_t *im, uint32_t ly, const tex_t *t) {
    if (!as3d_cpu_reads(im, t)) return 0;
    nvn_texdesc d = t->d; d.format = im->nvn_format;
    uint8_t *px = NULL; uint32_t w = 0, h = 0; unsigned n, cbs;
    if (!vk_tex_down_kind(sh->fmt, &n, &cbs) || !vk_tex_down_level(&d, t->mem, t->L.size, sh->as3d_base, ly, sh->fmt, sh->as3d_down, &px, &w, &h, NULL)) return 0;
    if (w != sh->w || h != sh->h) { free(px); return 0; }
    VkDeviceSize bytes = (VkDeviceSize)w * h * n * cbs; VkBuffer sb; VkDeviceSize so; uint8_t *dst = vk_scratch(bytes, 16, &sb, &so);
    memcpy(dst, px, (size_t)bytes); free(px);
    VkBufferImageCopy r = {so, 0, 0, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0, 0, 0}, {w, h, 1}};
    vkCmdCopyBufferToImage(cb, sb, sh->img, VK_IMAGE_LAYOUT_GENERAL, 1, &r);
    return 1;
}
static int as3d_bc_fill(VkCommandBuffer cb, vkimg_t *sh, const vkimg_t *im, uint32_t ly, const tex_t *t) {
    const vkfmt_t *bf = vk_fmt(im->nvn_format);
    if (!bf || !bf->bpb || !as3d_cpu_reads(im, t)) return 0;
    vkfmt_t df = *bf; bc_target(&df);
    for (uint32_t l = 0; l < sh->levels && l < 16; l++) {   // (the copy's level l: im's level as3d_base + l)
        uint32_t sl = sh->as3d_base + l, w = im->w >> sl ? im->w >> sl : 1, h = im->h >> sl ? im->h >> sl : 1; size_t pitch = (size_t)((w + 3) / 4) * bf->bpb, slab = pitch * ((h + 3) / 4);
        uint8_t *blocks = malloc(slab); if (!blocks) return 0;
        if (nvn_deswizzle(&t->d, sl, ly, t->mem, blocks, pitch)) { free(blocks); return 0; }
        VkBuffer sb; VkDeviceSize so; uint8_t *dst = vk_scratch((VkDeviceSize)w * h * df.dbpp, 16, &sb, &so);
        bc_decode(&df, blocks, pitch, w, h, 1, dst); free(blocks);
        VkBufferImageCopy r = {so, 0, 0, {VK_IMAGE_ASPECT_COLOR_BIT, l, 0, 1}, {0, 0, 0}, {w, h, 1}};
        vkCmdCopyBufferToImage(cb, sb, sh->img, VK_IMAGE_LAYOUT_GENERAL, 1, &r);
    }
    return 1;
}
// im's levels of layer ly into its copy sh, in the upload command buffer (above). While im has no content yet (never prepared) the copy keeps its own (zeros), and is copied at the next read.
// A depth image's levels go through the scratch buffer as floats (stage_image), then into the copy's colour levels from it; a 1D image's through it as they are (texels: as3d_get
// refuses a 1D image of blocks); a decoded copy's are
// decoded from the texture t's storage (as3d_bc_fill). The copy's level l is im's level as3d_base + l. 1: recorded (or nothing to copy yet); 0: nothing could be (no scratch buffer,
// its levels over DZF_MAX, no storage to decode)
static int as3d_copy(vkimg_t *sh, const vkimg_t *im, uint32_t ly, const tex_t *t) {
    uint32_t b = sh->as3d_base;
    VkCommandBuffer cb = vk_upload_cmd();
    vk_img_barrier_all(cb);   // after im's upload or clear in this buffer, and after the earlier submissions' reads of sh (and of the scratch buffer)
    if (sh->layout != VK_IMAGE_LAYOUT_GENERAL) vk_tex_prepare(cb, sh);
    if (im->layout != VK_IMAGE_LAYOUT_GENERAL) return 1;
    int one_d = im->vtype == VK_IMAGE_VIEW_TYPE_1D || im->vtype == VK_IMAGE_VIEW_TYPE_1D_ARRAY;
    if (sh->as3d_down) {   // (a level halved on the CPU)
        if (!as3d_down_fill(cb, sh, im, ly, t)) return 0;
    } else if (im->aspect != VK_IMAGE_ASPECT_COLOR_BIT || one_d) {   // through the scratch buffer (one region a level, 16-byte aligned: a depth copy's offset must be a multiple of 4, a colour one's of its texel)
        VkFormat cf; unsigned bytes = 4; int conv = 0; VkBufferImageCopy r[32]; uint32_t n = 0; VkDeviceSize off = 0;
        VkImageAspectFlags as = im->aspect == VK_IMAGE_ASPECT_COLOR_BIT ? VK_IMAGE_ASPECT_COLOR_BIT : VK_IMAGE_ASPECT_DEPTH_BIT;
        if (as == VK_IMAGE_ASPECT_DEPTH_BIT) { if (!vk_depth_float_fmt(im->fmt, &cf, &bytes, &conv)) return 0; }
        else { const vkfmt_t *imf = vk_fmt(im->nvn_format); if (!imf || img_blocks(im)) return 0; bytes = imf->dec ? imf->dbpp : imf->bpb; }   // (a texel's bytes)
        for (uint32_t l = 0; l < sh->levels && n < 32; l++) { uint32_t sl = b + l, w = im->w >> sl ? im->w >> sl : 1, h = one_d ? 1 : im->h >> sl ? im->h >> sl : 1;
            r[n++] = (VkBufferImageCopy){off, 0, 0, {as, sl, ly, 1}, {0, 0, 0}, {w, h, 1}}; off += ((VkDeviceSize)w * h * bytes + 15) & ~(VkDeviceSize)15; }
        VkBuffer sb = stage_image(cb, im, r, n, off, conv);
        if (!sb) return 0;
        for (uint32_t i = 0; i < n; i++) { r[i].imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT; r[i].imageSubresource.mipLevel = i; r[i].imageSubresource.baseArrayLayer = 0; }
        vkCmdCopyBufferToImage(cb, sb, sh->img, VK_IMAGE_LAYOUT_GENERAL, n, r);
    } else if (sh->fmt != im->fmt) {   // (a decoded copy of blocks)
        if (!as3d_bc_fill(cb, sh, im, ly, t)) return 0;
    } else {
        VkImageCopy r[32]; uint32_t n = 0;   // (one region a level: one 2D layer into the 3D slice, extent depth 1 = the layer count)
        for (uint32_t l = 0; l < sh->levels && n < 32; l++) { uint32_t sl = b + l;
            r[n++] = (VkImageCopy){{VK_IMAGE_ASPECT_COLOR_BIT, sl, ly, 1}, {0, 0, 0}, {VK_IMAGE_ASPECT_COLOR_BIT, l, 0, 1}, {0, 0, 0}, {im->w >> sl ? im->w >> sl : 1, im->h >> sl ? im->h >> sl : 1, 1}}; }
        vkCmdCopyImage(cb, im->img, VK_IMAGE_LAYOUT_GENERAL, sh->img, VK_IMAGE_LAYOUT_GENERAL, n, r);
    }
    sh->as3d_cgen = im->cgen + 1; sh->as3d_frame = g_tex_frame + 1; sh->as3d_up = g_up_gen; sh->as3d_layer = ly; g_as3d_copies++; g_as3d_bytes += sh->vk_bytes;
    return 1;
}
// im: a texture's image looked up in this submission, read by a binding that declares a 3D image through a view whose first layer is ly (tex_view); t: its texture (a decoded
// copy's storage); sten: the view reads a depth / stencil image's stencil. Its 3D copy, made or copied again as above; NULL where im is a 3D image (its own view) or its copy is
// refused (vk_view_no3d then says why)
static vkimg_t *as3d_get(vkimg_t *im, const tex_t *t, uint32_t ly, int sten) {
    if (im->d != 1 || im->vtype == VK_IMAGE_VIEW_TYPE_3D || ly >= im->layers) return NULL;
    const char *no = im->samples > 1 ? "multisampled" :
                     im->aspect != VK_IMAGE_ASPECT_COLOR_BIT && (sten || !(im->aspect & VK_IMAGE_ASPECT_DEPTH_BIT)) ? "a stencil image, or a view of its stencil (a 3D copy holds colour or depth)" :
                     (im->vtype == VK_IMAGE_VIEW_TYPE_1D || im->vtype == VK_IMAGE_VIEW_TYPE_1D_ARRAY) && img_blocks(im) ? "a block-compressed 1D texture (its row of blocks is no row of texels to copy)" :
                     !(im->usage & VK_IMAGE_USAGE_TRANSFER_SRC_BIT) ? "its image cannot be copied from" : !vk_sub_open() ? "no submission is open" : NULL;
    if (no) { vk_view_no3d = no; return NULL; }
    vkimg_t *sh = im->as3d;
    if (!sh && !im->as3d_no && (sh = as3d_new(im, t, &im->as3d_no))) { im->as3d = sh; cp_add(im, sh->vk_bytes); g_as3d_made++; }   // (refused once: no try at every read)
    if (!sh) { vk_view_no3d = as3d_why[im->as3d_no]; return NULL; }
    if (sh->as3d_layer != ly && sh->as3d_cgen && ((void)vk_upload_cmd(), sh->as3d_up == g_up_gen))   // (begun, so g_up_gen is this buffer's)
        VKRED_ONCE(178, "an array of %ux%u (%u layers, nvn format %#x) is read as a 3D image through views of layers %u and %u in one upload command buffer: its one 3D copy holds the last for both",
                   im->w, im->h, im->layers, im->nvn_format, sh->as3d_layer, ly);
    if ((sh->as3d_cgen != im->cgen + 1 || (im->gpu_w && sh->as3d_frame != g_tex_frame + 1) || sh->as3d_layer != ly) && !as3d_copy(sh, im, ly, t)) {   // (tried again at the next read)
        vk_view_no3d = sh->as3d_down ? "it could not be downscaled on the CPU from guest storage (none the CPU reads, or the GPU wrote it)" :
                       im->aspect != VK_IMAGE_ASPECT_COLOR_BIT ? "its depth could not be copied as floats (no scratch buffer for it, or its levels are over 16 MB)" :
                       sh->fmt != im->fmt ? "its blocks could not be decoded from guest storage (none the CPU reads, or the GPU wrote it)" : "its copy could not be staged (no scratch buffer for it)";
        return NULL; }
    g_as3d_binds++; return sh;
}
// ---- reads in another shape ----
// A sampled 1D, 2D or cube binding (or an array of them) over a texture of another kind, where Vulkan has no view of the declared type over its image. The game leaves whatever another
// pass bound (Romance of the Three Kingdoms 8 Remake's vertex-stage slots change from run to run), and on the Switch the header decides the addressing; in Vulkan a view of another type
// over the image is refused or undefined (view_misfit, gfx_vk_exec.c: the typed dummy of zeros and a [RED] line). Where Vulkan has a view, tex_view takes it (a 2D view of a layer of
// an array or a cube, a 2D-array view of a 2D image or a cube, a cube-array view of a cube); elsewhere such a binding reads a copy of the texture in the declared shape, as the 3D
// copies above (made at the first read, copied again after a CPU-side fill and once a present while the GPU writes the texture, freed with it):
//   SHP_2D_OF_3D   a 2D or 2D-array binding over a 3D texture: its slice 0 (each level's), as a 2D instruction carries no third coordinate (a 2D view of a 3D image needs
//                  VK_EXT_image_2d_view_of_3d, which this host does not enable);
//   SHP_2D_OF_1D   a 2D (array) binding over a 1D texture (array): rows one texel high (layers kept), so every v reads the row;
//   SHP_1D_OF_ROW  a 1D (array) binding over a 2D, 3D or cube texture (or array): row 0 of each level (of each layer; slice 0 of a 3D one), as the texel buffer rows below;
//   SHP_CUBE_OF_2D a cube (array) binding over a square 2D texture of one layer: six copies of it, one a face, as a cube fetch through a 2D header most likely addresses that one
//                  layer whatever the face (the defaults games leave there are uniform). Not measured on the hardware, as none of these.
// The 1D <-> 2D copies go through the scratch buffer (stage_image: Vulkan copies no 1D image into a 2D one). A depth texture's copy keeps its depth format (its depth aspect, which a
// comparison reads; shp_copy gpu_w as its source's, so vk_tex_one_value refuses a GPU-written colour one). A stencil read, a multisampled texture, a cube binding over a layered,
// non-square, 3D or 1D texture, and a block-compressed texture under the 1D <-> 2D shapes (img_blocks: its rows are of blocks, and the buffer holds texels; none seen in a game;
// a decoded one holds texels and is taken) keep the dummy and the [RED] line, which names the reason. Only for sampled bindings (a storage image's writes would go to the copy);
// DM_VK_TEX_SHAPE_COPY=0 (live, gfx_vk_exec.c tex_desc_for): the dummy for all of them, as before.
// One copy a shape an image (im->shp[kind]), kept until the image goes: a texture read in two shapes (a default 1x1 2D one under one shader's sampler1D and another's samplerCube)
// keeps both, so neither is made again as the shaders take turns; one copy an image, replaced by the other shape's, made a copy at each turn and dropped the views of the last,
// each drop moving g_tex_gen, which empties the per-submission view cache and every descriptor set memo (gfx_vk_exec.c). An image's size and format are img_new's for its life,
// so a copy never goes stale in shape: at most four of them, each up to 12 MB
enum { SHP_NONE, SHP_2D_OF_3D, SHP_2D_OF_1D, SHP_1D_OF_ROW, SHP_CUBE_OF_2D, SHP_N };
static const char *const shp_name[SHP_N] = {NULL, "a 2D image of its slice 0", "2D rows one texel high", "a 1D image of its row 0", "a cube of six copies of it"};
static const char *const shp_why[] = {NULL, "over the 12 MB cap", "the device has no image of its format in that shape", "its image could not be made", "over 256 levels x layers to copy"};   // (im->shp_no: refused once)
_Static_assert(SHP_N == sizeof ((vkimg_t *)0)->shp / sizeof (vkimg_t *) && SHP_N == sizeof ((vkimg_t *)0)->shp_no, "vkimg_t keeps a copy and a refusal a shape (gfx_vk.h)");
uint64_t g_shp_made, g_shp_copies, g_shp_binds;   // (gfx_vk.h)
__thread const char *vk_view_shp, *vk_view_noshp;
// im's copy in shape kind, empty (the device's limits from vkGetPhysicalDeviceImageFormatProperties): its format, format list and MUTABLE_FORMAT, as many of its levels as the copy's own
// chain holds; NULL and *no the reason (shp_why) where there is none. Sampled and copied only
static vkimg_t *shp_new(const vkimg_t *im, int kind, uint8_t *no) {
    const vkfmt_t *f = vk_fmt(im->nvn_format);
    unsigned bw = f && f->bw && !f->dec ? f->bw : 1, bh = f && f->bh && !f->dec ? f->bh : 1, bpb = f ? (f->dec ? f->dbpp : f->bpb) : 16;
    uint32_t w = im->w, h = kind == SHP_1D_OF_ROW || kind == SHP_2D_OF_1D ? 1 : im->h;
    uint32_t layers = kind == SHP_CUBE_OF_2D ? 6 : kind == SHP_2D_OF_3D || im->vtype == VK_IMAGE_VIEW_TYPE_3D ? 1 : im->layers, m = w > h ? w : h, full = 1;
    while (full < 32 && m >> full) full++;
    uint32_t levels = im->levels < full ? im->levels : full;
    if ((kind == SHP_1D_OF_ROW || kind == SHP_2D_OF_1D) && (uint64_t)levels * layers > 256) { *no = 4; return NULL; }
    if ((uint64_t)((w + bw - 1) / bw) * ((h + bh - 1) / bh) * (bpb ? bpb : 16) * layers * 4 / 3 > AS3D_MAX) { *no = 1; return NULL; }
    VkImageType ty = kind == SHP_1D_OF_ROW ? VK_IMAGE_TYPE_1D : VK_IMAGE_TYPE_2D;
    VkImageUsageFlags u = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    VkImageCreateFlags fl = (im->cflags & VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT) | (kind == SHP_CUBE_OF_2D ? VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT : 0); VkImageFormatProperties fp;
    if (vkGetPhysicalDeviceImageFormatProperties(V.pd, im->fmt, ty, VK_IMAGE_TILING_OPTIMAL, u, fl, &fp) || fp.maxExtent.width < w || fp.maxExtent.height < h || fp.maxArrayLayers < layers ||
        fp.maxMipLevels < levels) { *no = 2; return NULL; }
    vkimg_t *sp = calloc(1, sizeof *sp); if (!sp) { *no = 3; return NULL; }
    int target = kind == SHP_1D_OF_ROW ? (layers > 1 ? NVN_TEXTURE_TARGET_1D_ARRAY : NVN_TEXTURE_TARGET_1D) : kind == SHP_CUBE_OF_2D ? NVN_TEXTURE_TARGET_CUBEMAP : layers > 1 ? NVN_TEXTURE_TARGET_2D_ARRAY : NVN_TEXTURE_TARGET_2D;
    sp->w = w; sp->h = h; sp->d = 1; sp->layers = layers; sp->levels = levels; sp->samples = 1; sp->target = target; sp->nvn_format = im->nvn_format; sp->fmt = im->fmt; sp->vtype = vtype_of(target);
    sp->aspect = im->aspect; sp->fixed_fmt = im->fixed_fmt; sp->fmt2 = im->fmt2; sp->usage = u; sp->cflags = fl;
    VkFormat fls[2] = {im->fmt, im->fmt2}; VkImageFormatListCreateInfo fli = {VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO, NULL, im->fmt2 ? 2u : 1u, fls};
    VkImageCreateInfo ci = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, im->fixed_fmt ? &fli : NULL, fl, ty, im->fmt, {w, h, 1}, levels, layers, VK_SAMPLE_COUNT_1_BIT,
                            VK_IMAGE_TILING_OPTIMAL, u, VK_SHARING_MODE_EXCLUSIVE, 0, NULL, VK_IMAGE_LAYOUT_UNDEFINED};
    if (vkCreateImage(V.dev, &ci, NULL, &sp->img)) { free(sp); *no = 3; return NULL; }
    VkMemoryRequirements req; vkGetImageMemoryRequirements(V.dev, sp->img, &req); VkDeviceSize moff; sp->vk_bytes = req.size;
    if (!(sp->mem = vk_image_memory(&req, vk_mem_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT), &moff, &sp->sub))) {
        vkDestroyImage(V.dev, sp->img, NULL); free(sp); *no = 3; return NULL; }
    VKCHK(vkBindImageMemory(V.dev, sp->img, sp->mem, moff));
    sp->layout = VK_IMAGE_LAYOUT_UNDEFINED;
    return sp;
}
// im into its copy sp of shape kind, in the upload command buffer behind a full barrier (as as3d_copy): image to image for a 3D one's slice 0 and a cube's faces, through the scratch
// buffer for the 1D <-> 2D shapes (a depth image's depth aspect alone, as it is; texels: shp_get refuses blocks there). 1: recorded (or nothing to copy yet); 0: the scratch buffer
// could not be had
static int shp_copy(vkimg_t *sp, const vkimg_t *im, int kind) {
    VkCommandBuffer cb = vk_upload_cmd();
    vk_img_barrier_all(cb);   // after im's upload or clear in this buffer, and after the earlier submissions' reads of sp (and of the scratch buffer)
    if (sp->layout != VK_IMAGE_LAYOUT_GENERAL) vk_tex_prepare(cb, sp);
    if (im->layout != VK_IMAGE_LAYOUT_GENERAL) return 1;
    if (kind == SHP_2D_OF_3D || kind == SHP_CUBE_OF_2D) {
        VkImageCopy r[96]; uint32_t n = 0;   // (a level: slice 0 into layer 0, or the one layer into each face)
        for (uint32_t l = 0; l < sp->levels && l < 16; l++) { uint32_t w = im->w >> l ? im->w >> l : 1, h = im->h >> l ? im->h >> l : 1;
            for (uint32_t k = 0; k < (kind == SHP_CUBE_OF_2D ? 6u : 1u); k++) r[n++] = (VkImageCopy){{im->aspect, l, 0, 1}, {0, 0, 0}, {im->aspect, l, k, 1}, {0, 0, 0}, {w, h, 1}}; }
        vkCmdCopyImage(cb, im->img, VK_IMAGE_LAYOUT_GENERAL, sp->img, VK_IMAGE_LAYOUT_GENERAL, n, r);
    } else {   // (a level of a layer: its row, w x 1 x 1, at the same level and layer of the copy)
        VkImageAspectFlags as = im->aspect == VK_IMAGE_ASPECT_COLOR_BIT ? VK_IMAGE_ASPECT_COLOR_BIT : VK_IMAGE_ASPECT_DEPTH_BIT;
        unsigned tb = 4; VkFormat cf; int conv;
        if (as == VK_IMAGE_ASPECT_DEPTH_BIT) { if (!vk_depth_float_fmt(im->fmt, &cf, &tb, &conv)) return 0; }
        else { const vkfmt_t *imf = vk_fmt(im->nvn_format); if (!imf || img_blocks(im)) return 0; tb = imf->dec ? imf->dbpp : imf->bpb; }   // (a texel's bytes)
        VkBufferImageCopy r[256]; uint32_t n = 0; VkDeviceSize off = 0;
        for (uint32_t l = 0; l < sp->levels; l++) { uint32_t w = im->w >> l ? im->w >> l : 1;
            for (uint32_t k = 0; k < sp->layers && n < 256; k++) { r[n++] = (VkBufferImageCopy){off, 0, 0, {as, l, k, 1}, {0, 0, 0}, {w, 1, 1}}; off += ((VkDeviceSize)w * tb + 15) & ~(VkDeviceSize)15; } }
        VkBuffer b = stage_image(cb, im, r, n, off, 0);   // (a depth row as its words: the copy keeps the depth format)
        if (!b) return 0;
        vkCmdCopyBufferToImage(cb, b, sp->img, VK_IMAGE_LAYOUT_GENERAL, n, r);
    }
    sp->as3d_cgen = im->cgen + 1; sp->as3d_frame = g_tex_frame + 1; sp->as3d_up = g_up_gen; sp->gpu_w = im->gpu_w; g_shp_copies++;
    return 1;
}
// im's copy in shape kind for a sampled binding (tex_view; sten: the view reads a depth / stencil image's stencil), made or copied again as the 3D copies are; NULL where it is refused
// (vk_view_noshp then says why). vk_view_shp names the shape
static vkimg_t *shp_get(vkimg_t *im, int kind, int sten) {
    vk_view_shp = shp_name[kind];
    const char *no = im->samples > 1 ? "multisampled" :
                     im->aspect != VK_IMAGE_ASPECT_COLOR_BIT && (sten || !(im->aspect & VK_IMAGE_ASPECT_DEPTH_BIT)) ? "a stencil image, or a view of its stencil" :
                     kind == SHP_CUBE_OF_2D && (im->vtype != VK_IMAGE_VIEW_TYPE_2D || im->layers != 1 || im->w != im->h) ? "a cube is made of one square 2D layer only (not a layered, non-square, 1D or 3D texture)" :
                     (kind == SHP_1D_OF_ROW || kind == SHP_2D_OF_1D) && img_blocks(im) ? "block-compressed (its rows are of blocks, and a row copy holds texels)" :
                     !(im->usage & VK_IMAGE_USAGE_TRANSFER_SRC_BIT) ? "its image cannot be copied from" : !vk_sub_open() ? "no submission is open" : NULL;
    if (no) { vk_view_noshp = no; return NULL; }
    vkimg_t *sp = im->shp[kind];   // (one a shape, kept: above)
    if (!sp && !im->shp_no[kind] && (sp = shp_new(im, kind, &im->shp_no[kind]))) { im->shp[kind] = sp; cp_add(im, sp->vk_bytes); g_shp_made++; }
    if (!sp) { vk_view_noshp = shp_why[im->shp_no[kind]]; return NULL; }
    if ((sp->as3d_cgen != im->cgen + 1 || (im->gpu_w && sp->as3d_frame != g_tex_frame + 1)) && !shp_copy(sp, im, kind)) { vk_view_noshp = "its copy could not be staged (no scratch buffer for it)"; return NULL; }
    g_shp_binds++; return sp;
}
// copies: what a sampled binding may read in place of a view Vulkan does not have: 1 a 3D copy, where it declares a 3D image over a texture of another kind (vk_tex_view_3d, as3d_get),
// 2 a copy in the declared 1D, 2D or cube shape (vk_tex_view_shaped, shp_get)
static VkImageView tex_view(const tex_t *t, const view_t *vw, int dim, int arrayed, int as_attachment, vkimg_t **img_out, VkFormat vfmt, int copies) {
    vkimg_t *im = vk_tex(t); if (img_out) *img_out = im;
    if (!im) return VK_NULL_HANDLE;
    if (as_attachment) { im->wseq = ++g_wseq; im->gpu_w = 1; } else if (im->novl) alias_check(im);
    vk_watch(im, as_attachment ? "attachment" : "sampled or image");
    if (!as_attachment) { void vk_texdump_note(vkimg_t *im); vk_texdump_note(im); }
    const vkfmt_t *f = vk_fmt(vw && vw->set_format ? vw->format : t->d.format); if (!f) f = vk_fmt(t->d.format);
    uint32_t lv0 = vw && vw->set_levels ? vw->base_level : 0, nlv = vw && vw->set_levels ? vw->nlevels : im->levels - lv0;
    if (lv0 >= im->levels) lv0 = im->levels - 1; if (!nlv || lv0 + nlv > im->levels) nlv = im->levels - lv0;
    // a 3D image drawn into: the view's layers are depth slices of its level (the image is 2D-array compatible). Xenoblade Chronicles 3 renders its 16x16x16 colour grading
    // LUT one slice per pass through 2D views at layers 0-15; clamped to the image's one layer, every slice went to slice 0, and the graded title sky came out flat blue
    uint32_t nlay = as_attachment && im->vtype == VK_IMAGE_VIEW_TYPE_3D ? (im->d >> lv0 ? im->d >> lv0 : 1) : im->layers;
    uint32_t ly0 = vw && vw->set_layers ? vw->min_layer : 0, nly = vw && vw->set_layers ? vw->nlayers : nlay - ly0;
    if (ly0 >= nlay) ly0 = nlay - 1; if (!nly || ly0 + nly > nlay) nly = nlay - ly0;
    // A block-compressed image drawn into through an uncompressed view of its block size (the game compresses on the GPU: one texel a block). Breath of the Wild
    // makes its 32x32x32 BC4 noise this way, each depth slice of each level through an RGBA16UI view; on Adreno 830 with Turnip 26.2.3 the image read back as zeros
    // in every slice and level afterwards, and the shaders that dissolve Link in a teleport by that noise discarded every pixel at once. With the stand-in it
    // holds noise (18,542 of its 18,744 bytes not zero) and he dissolves and comes back gradually. So such a pass draws into a stand-in in the view's format, the
    // image's size in blocks (bc_standin_ok): gfx_vk_exec.c bc_fill copies the level and layers it draws from the image into it before the pass, and bc_draw_back
    // copies them back as blocks after it, each through a buffer. DM_VK_BC_DRAW (start-up): 0 (default) draws into the image itself as before, 1 stands in for
    // 3D images, 2 for every block-compressed image. The same encoder is in other games (Super Mario 3D World + Bowser's Fury, Animal Crossing: New Horizons,
    // Captain Toad), so a profile turns it on where it was seen to help (Breath of the Wild's android.tsv); a player can try it on another with an env.txt line
    { static int mode = -1; if (mode < 0) { const char *e = getenv("DM_VK_BC_DRAW"); mode = e ? atoi(e) : 0; }
      const vkfmt_t *cf = vk_fmt(im->nvn_format); uint32_t bw = 0, bh = 0;
      if (as_attachment && vw && vw->set_format && bc_standin_ok(im, cf, f, mode, &bw, &bh)) {
          if (!im->bc_draw && !im->bc_tried) {
              im->bc_tried = 1;
              tex_t ct = *t; ct.d.format = vw->format; ct.d.width = (int)bw; ct.d.height = (int)bh;
              vkimg_t *d = img_new(&ct, f);
              if (d) { d->bc_of = im; im->bc_draw = d; }
              static int n; if (n++ < 8) VKLOG("block-compressed image %ux%ux%u, %u levels (nvn format %#x), drawn into through views of format %#x: %s", im->w, im->h, im->d, im->levels, im->nvn_format, vw->format,
                                               d ? "its passes draw into a stand-in in blocks, filled from it before each and copied into it after (DM_VK_BC_DRAW)" : "the stand-in could not be made: drawn into itself"); }
          if (im->bc_draw) { im = im->bc_draw; im->bc_lv = lv0; im->bc_ly = ly0; im->bc_nly = nly; im->gpu_w = 1; if (img_out) *img_out = im; } } }
    int target = vw && vw->set_target ? vw->target : im->target, copied = 0;
    VkImageViewType type = vtype_of(target);
    if ((copies & 2) && !as_attachment) { vk_view_shp = NULL; vk_view_noshp = NULL; }
    // what the shader declares wins over the object's target (a 2D render target sampled as an array, a cube face read as 2D)
    if (dim != 0xff && !as_attachment) {
        VkImageViewType want = dim == 0 ? (arrayed ? VK_IMAGE_VIEW_TYPE_1D_ARRAY : VK_IMAGE_VIEW_TYPE_1D) : dim == 1 ? (arrayed ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D) :
                               dim == 2 ? VK_IMAGE_VIEW_TYPE_3D : dim == 3 ? (arrayed ? VK_IMAGE_VIEW_TYPE_CUBE_ARRAY : VK_IMAGE_VIEW_TYPE_CUBE) : type;
        if (want == VK_IMAGE_VIEW_TYPE_2D && type == VK_IMAGE_VIEW_TYPE_2D_ARRAY) nly = 1;
        // the view reads a depth / stencil image's stencil, as the aspect below takes it (a copy of a depth image holds its depth)
        int sten = (im->aspect & (VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT)) && (!f->depth || t->stencil || (vw && vw->set_dsmode && vw->dsmode == 1));
        int want1d = want == VK_IMAGE_VIEW_TYPE_1D || want == VK_IMAGE_VIEW_TYPE_1D_ARRAY, own1d = im->vtype == VK_IMAGE_VIEW_TYPE_1D || im->vtype == VK_IMAGE_VIEW_TYPE_1D_ARRAY;
        vkimg_t *cp = NULL;   // a copy read in place of the image ("3D reads of 2D textures", "reads in another shape")
        if (want == VK_IMAGE_VIEW_TYPE_CUBE || want == VK_IMAGE_VIEW_TYPE_CUBE_ARRAY) {
            // Returning a 2D view for a cube shader bypassed tex_desc_for's typed dummy. The saved creation flag also requires a square,
            // single-sample 2D image; having six layers alone is insufficient. Check the selected range before either view cache can keep a wrong type.
            // A cube read through a view narrowed to fewer than six faces of a cube-compatible image (Pokemon Sword/Shield's 16x16 reflection probe: layers 6,
            // range 0+1) was refused here, the sampler read the dummy's zero and every lake and river rendered black (issue #511). DM_VK_CUBE_WIDEN (start-up,
            // default 0, set by the game profiles where it was seen) widens such a range to the whole cube that holds its first face, or to whole cubes for an array.
            { static int widen = -1; if (widen < 0) { const char *e = getenv("DM_VK_CUBE_WIDEN"); widen = e && atoi(e) != 0; }
              if (widen && (im->cflags & VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT) && im->layers >= 6 && nly < 6) {
                  uint32_t first = ly0 / 6 * 6; if (first + 6 > im->layers) first = im->layers / 6 * 6 - 6;
                  uint32_t wide = want == VK_IMAGE_VIEW_TYPE_CUBE ? 6 : (im->layers - first) / 6 * 6;
                  static int n; if (n++ < 8) VKLOG("cube view widened to whole faces: image %ux%ux%u layers %u, range %u+%u -> %u+%u type %d (DM_VK_CUBE_WIDEN)", im->w, im->h, im->d, im->layers, ly0, nly, first, wide, want);
                  ly0 = first; nly = wide; } }
            if (!(im->cflags & VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT) || nly < 6 || (want == VK_IMAGE_VIEW_TYPE_CUBE_ARRAY && nly % 6)) {
                if ((copies & 2) && (cp = shp_get(im, SHP_CUBE_OF_2D, sten))) { ly0 = 0; nly = 6; }   // (a square 2D texture of one layer: six copies of it)
                else { VKRED_ONCE(106, "cube view refused: image %ux%ux%u layers %u cflags %#x, levels %u+%u range %u+%u type %d; texture nvn target %d format %#x %ux%ux%u%s%s", im->w, im->h, im->d, im->layers, im->cflags, lv0, nlv, ly0, nly, want,
                                      t->d.target, (unsigned)t->d.format, t->d.width, t->d.height, t->d.depth, (copies & 2) && vk_view_noshp ? "; no cube copy of it: " : "", (copies & 2) && vk_view_noshp ? vk_view_noshp : "");
                    return VK_NULL_HANDLE; }
            } else if (want == VK_IMAGE_VIEW_TYPE_CUBE) nly = 6;
        } else if (want == VK_IMAGE_VIEW_TYPE_3D) {
            // a 1D, 2D or cube texture (or array) read as a 3D one keeps its own type (view_misfit then gives the binding a dummy), unless its 3D copy is read instead (as3d_get: an
            // array's of the view's first layer; a depth texture's in a colour format of its depth, unless the view reads its stencil)
            if (im->d == 1 && (cp = (copies & 1) && im->vtype != VK_IMAGE_VIEW_TYPE_3D ? as3d_get(im, t, ly0, sten) : NULL)) { ly0 = 0; nly = 1; } else want = type;
        } else if (copies & 2) {
            // a 1D or 2D binding (or array) over a texture Vulkan has no such view of: its copy in that shape ("reads in another shape"); an array's layers are kept, and the view's range
            // applies to the copy as to the image
            if (im->vtype == VK_IMAGE_VIEW_TYPE_3D) { if ((cp = shp_get(im, want1d ? SHP_1D_OF_ROW : SHP_2D_OF_3D, sten))) { ly0 = 0; nly = 1; } }
            else if (want1d != own1d) cp = shp_get(im, want1d ? SHP_1D_OF_ROW : SHP_2D_OF_1D, sten);
        }
        if (cp) {
            im = cp; copied = 1; if (img_out) *img_out = cp;
            if (cp->as3d_base) { uint32_t b = cp->as3d_base, e = lv0 + nlv; lv0 = lv0 > b ? lv0 - b : 0; nlv = e > b + lv0 ? e - b - lv0 : 1; }   // (a 3D copy from a lower level: the view's levels in its own)
            if (lv0 >= im->levels) lv0 = im->levels - 1; if (lv0 + nlv > im->levels) nlv = im->levels - lv0;   // (a copy holds as many levels as its chain does)
            if (ly0 >= im->layers) ly0 = im->layers - 1; if (ly0 + nly > im->layers) nly = im->layers - ly0;
        } else if (want != VK_IMAGE_VIEW_TYPE_CUBE && want != VK_IMAGE_VIEW_TYPE_CUBE_ARRAY && want1d != (type == VK_IMAGE_VIEW_TYPE_1D || type == VK_IMAGE_VIEW_TYPE_1D_ARRAY)) want = type;
        type = want;
    }
    if (as_attachment) { type = im->layers > 1 && nly > 1 ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : (im->vtype == VK_IMAGE_VIEW_TYPE_3D ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D); nlv = 1; }
    if (type == VK_IMAGE_VIEW_TYPE_2D || type == VK_IMAGE_VIEW_TYPE_1D || type == VK_IMAGE_VIEW_TYPE_3D) nly = 1;
    VkImageAspectFlags aspect = im->aspect;
    if (aspect == (VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT) && !as_attachment)
        aspect = (!f->depth || t->stencil || (vw && vw->set_dsmode && vw->dsmode == 1)) ? VK_IMAGE_ASPECT_STENCIL_BIT : VK_IMAGE_ASPECT_DEPTH_BIT;   // (STENCIL8 alone may be stored combined)
    VkComponentMapping swz = sample_swizzle(&f->swz,t,vw,as_attachment);
    VkFormat fmt = f->vk;
    const vkfmt_t *imf = vk_fmt(im->nvn_format);   // (a BC format decoded on the CPU counts as compressed: its view keeps the decoded image's format)
    // A block-compressed image drawn into through an uncompressed view of its block size (RGBA32UI over BC3: Mario Kart 8 Deluxe's reflection cubes, Tomodachi Life's Mii
    // face pictures) keeps the view's format: the image is BLOCK_TEXEL_VIEW_COMPATIBLE (img_new) for exactly that, one level and one layer a view. Given the image's own
    // BC3 format by the rule below, the attachment was a compressed view, which nothing can draw into: the Mii maker's alternative-face tiles stayed blank (Odin 3, 2026-11-14)
    int block_view = as_attachment && (im->cflags & VK_IMAGE_CREATE_BLOCK_TEXEL_VIEW_COMPATIBLE_BIT) && imf && imf->compressed && !imf->dec &&
                     !f->compressed && !f->dec && f->bpb == imf->bpb && nlv == 1 && nly == 1;
    if (!block_view && ((im->aspect & ~VK_IMAGE_ASPECT_COLOR_BIT) || (f->compressed || f->dec) != (imf->compressed || imf->dec) || (f->dec && f->dbpp != imf->dbpp))) fmt = im->fmt;   // depth views and block-size changes keep the image's format
    if (copied && (f->depth || f->stencil)) fmt = im->fmt;   // a depth texture's 3D copy: its own colour format (as3d_new), not the texture's depth one (a shape copy keeps it)
    // a storage view in the integer class of the shader's declaration (vfmt, the caller's texel size): identity swizzle, as an image takes no channel mapping. Only where the
    // image allows it: its format list (fixed_fmt) names it, else the image is MUTABLE_FORMAT
    if (vfmt && !as_attachment && im->aspect == VK_IMAGE_ASPECT_COLOR_BIT && (!im->fixed_fmt || vfmt == im->fmt_cls[0] || vfmt == im->fmt_cls[1])) { fmt = vfmt; swz = (VkComponentMapping){0}; }
    if (im->fixed_fmt && fmt != im->fmt && fmt != srgb_twin(im->fmt) && fmt != im->fmt_cls[0] && fmt != im->fmt_cls[1]) { fmt = im->fmt; static int n; if (n++ < 8) VKLOG("[RED] view format %d of a format-listed image (%d, DM_VK_UBWC): the image's own used", f->vk, im->fmt); }
    pthread_mutex_lock(&g_view_mu);
    vview *head = nvn_hm_get(&g_views, &im);
    for (vview *v = head; v; v = v->next)
        if (v->type == type && v->fmt == fmt && v->lv0 == lv0 && v->nlv == nlv && v->ly0 == ly0 && v->nly == nly && v->aspect == aspect && v->attach == (as_attachment != 0) && !memcmp(&v->swz, &swz, sizeof swz)) { pthread_mutex_unlock(&g_view_mu); vk_view_fmt = fmt; vk_view_layers = nly; vk_view_usage = v->usage;
            vk_view_type = type; vk_view_aspect = aspect; vk_view_samples = im->samples; vk_view_of3d = im->vtype == VK_IMAGE_VIEW_TYPE_3D && type != VK_IMAGE_VIEW_TYPE_3D; return v->v; }
    VkImageViewUsageCreateInfo uci = {VK_STRUCTURE_TYPE_IMAGE_VIEW_USAGE_CREATE_INFO, NULL, 0};
    VkFormatProperties fp; vkGetPhysicalDeviceFormatProperties(V.pd, fmt, &fp);
    uci.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    if (as_attachment) uci.usage = (fp.optimalTilingFeatures & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT ? VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT : 0) | (fp.optimalTilingFeatures & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT ? VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT : 0);
    else if ((t->d.flags & NVN_TEXTURE_FLAGS_IMAGE) && (fp.optimalTilingFeatures & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT)) uci.usage |= VK_IMAGE_USAGE_STORAGE_BIT;
    if (copied) uci.usage &= im->usage;   // (a copy is sampled and copied only)
    VkImageViewCreateInfo ci = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, &uci, 0, im->img, type, fmt, swz, {aspect, lv0, nlv, ly0, nly}};
    VkImageView view; VkResult r = vkCreateImageView(V.dev, &ci, NULL, &view);
    if (r) { pthread_mutex_unlock(&g_view_mu); VKRED_ONCE(15, "vkCreateImageView failed (%d): type %d format %d levels %u+%u layers %u+%u of image %ux%ux%u", r, type, fmt, lv0, nlv, ly0, nly, im->w, im->h, im->layers); return VK_NULL_HANDLE; }
    vview *nv = calloc(1, sizeof *nv); *nv = (vview){view, type, fmt, lv0, nlv, ly0, nly, swz, aspect, as_attachment != 0, uci.usage, head};
    nvn_hm_put(&g_views, &im, nv);
    pthread_mutex_unlock(&g_view_mu);
    vk_view_fmt = fmt; vk_view_layers = nly; vk_view_usage = uci.usage;
    vk_view_type = type; vk_view_aspect = aspect; vk_view_samples = im->samples; vk_view_of3d = im->vtype == VK_IMAGE_VIEW_TYPE_3D && type != VK_IMAGE_VIEW_TYPE_3D;
    return view;
}
VkImageView vk_tex_view_as(const tex_t *t, const view_t *vw, int dim, int arrayed, int as_attachment, vkimg_t **img_out, VkFormat vfmt) {
    return tex_view(t, vw, dim, arrayed, as_attachment, img_out, vfmt, 0);
}
VkImageView vk_tex_view_3d(const tex_t *t, const view_t *vw, vkimg_t **img_out) { vk_view_no3d = NULL; return tex_view(t, vw, 2, 0, 0, img_out, 0, 1); }
VkImageView vk_tex_view_shaped(const tex_t *t, const view_t *vw, int dim, int arrayed, vkimg_t **img_out) { return tex_view(t, vw, dim, arrayed, 0, img_out, 0, 2); }

// ---------------- texture / sampler ID tables ----------------
// A registration as the replay of each submission sees it. NVN's texture pool is memory the GPU reads as it runs, and a game rewrites an ID once the work
// that used it is done; with the replay on its own thread (DM_NVN_ASYNC) a submission is replayed after the game has gone on, and Xenoblade Chronicles 3
// rewrites about 90 IDs a second with other textures: a frame replayed late drew with the next frame's textures (whole-screen garbage while the camera
// turned). So each registration keeps the number of replay jobs queued when it was made, and a job sees the newest one made before it was queued
// (nvn_jobs_queued / nvn_replaying_job, gfx/nvn/hle_nvn.c); without a replay thread that is always the newest. TREG_OLD older ones per ID, kept for IDs rewritten
enum { TREG_OLD = 3 };
typedef struct { tex_t t; view_t v; uint8_t ok, has_v; uint64_t seq; } treg_ver;
typedef struct { treg_ver cur; treg_ver *old; } treg_t;   // old: TREG_OLD earlier versions, newest first (allocated at the first rewrite)
static treg_t *g_treg; static int g_ntreg;
uint64_t g_tex_gen = 1;   // changes whenever a texture ID is registered again or views go (gfx_vk_exec.c's per-submission view cache)
uint64_t g_samp_gen = 1;  // changes whenever a sampler ID is registered with other parameters (gfx_vk_exec.c samp_cached and the descriptor set memo)
static samp_par *g_sreg; static uint8_t *g_sreg_ok; static VkSampler *g_samp; static int g_nsreg;
// Samplers as a bind saw them. Super Mario Odyssey hands out sampler IDs from a cache of slots and registers a slot again with other parameters while a command
// buffer it has not submitted yet still binds that ID: the first pass of its bloom (a 400x228 chain, the level read chosen by the sampler's LOD range 0..0) bound a
// sampler that was then registered again as LOD 1..1 to 3..3, and read the chain's previous upsampled level. The bloom came out 2.7 times too strong for that frame:
// the glow around the moon flashed while the camera turned, in about 1% of frames (3 of 332 first passes; issue #42). Every registration that changes an ID's
// parameters counts (g_sregs), each bind records the count when it was made (mtl_samp_seq, hle_nvn.c), and a bind resolves its sampler to the newest version
// registered before it (vk_samp_at): SREG_OLD earlier versions are kept per ID. DM_NVN_SAMP_SNAP=0 (live, gfx_vk_exec.c): the newest, as before
enum { SREG_OLD = 3 };
typedef struct { samp_par p; uint64_t seq; } sreg_ver;
static uint64_t *g_sseq; static sreg_ver *g_sold; static uint64_t g_sregs;   // the current version's count, SREG_OLD older ones per ID (newest first)
uint64_t mtl_samp_seq(void) { return __atomic_load_n(&g_sregs, __ATOMIC_ACQUIRE); }
static pthread_mutex_t g_rmu = PTHREAD_MUTEX_INITIALIZER;
__attribute__((weak)) uint64_t nvn_jobs_queued(void) { return 0; }
__attribute__((weak)) uint64_t nvn_replaying_job(void) { return 0; }
void mtl_reg_tex(int tid, const tex_t *t, const view_t *v) {
    if (tid < 0) return;
    uint64_t seq = nvn_jobs_queued();
    pthread_mutex_lock(&g_rmu);
    if (tid >= g_ntreg) { int n = tid + 1024; g_treg = realloc(g_treg, n * sizeof *g_treg); memset(g_treg + g_ntreg, 0, (n - g_ntreg) * sizeof *g_treg); g_ntreg = n; }
    g_tex_gen++; treg_t *r = &g_treg[tid];
    if (r->cur.ok && seq) {   // keep the one replaced for the jobs queued before this registration
        if (!r->old) r->old = calloc(TREG_OLD, sizeof *r->old);
        if (r->old) { memmove(r->old + 1, r->old, sizeof *r->old * (TREG_OLD - 1)); r->old[0] = r->cur; }
    }
    r->cur.ok = t != NULL; if (t) r->cur.t = *t; r->cur.has_v = v != NULL; if (v) r->cur.v = *v; r->cur.seq = seq;
    pthread_mutex_unlock(&g_rmu);
}
void mtl_set_tex_pool_n(int n) { (void)n; }
static __thread treg_ver t_treg;   // the version a lookup found, copied (the table may be rewritten or grow meanwhile)
vkimg_t *vk_tex_by_id(int tid, const view_t **view_out, const tex_t **tex_out) {
    uint64_t job = nvn_replaying_job();
    pthread_mutex_lock(&g_rmu);
    const treg_ver *r = tid > 0 && tid < g_ntreg ? &g_treg[tid].cur : NULL;
    if (r && job && r->seq >= job && g_treg[tid].old)   // registered after this job was queued: the newest earlier one
        for (int k = 0; k < TREG_OLD; k++) { const treg_ver *o = &g_treg[tid].old[k]; if (!o->ok) break; r = o; if (o->seq < job) break; }
    int ok = r && r->ok; if (ok) t_treg = *r;
    pthread_mutex_unlock(&g_rmu);
    if (!ok) return NULL;
    if (view_out) *view_out = t_treg.has_v ? &t_treg.v : NULL; if (tex_out) *tex_out = &t_treg.t;
    return (vkimg_t *)1;   // presence only: the caller makes the view with vk_tex_view
}
static VkSamplerAddressMode wrap(int w) {
    switch (w) { case 1: return VK_SAMPLER_ADDRESS_MODE_REPEAT; case 6: return VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT; case 2: case 3: return VK_SAMPLER_ADDRESS_MODE_MIRROR_CLAMP_TO_EDGE;
                 case 4: case 5: return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER; default: return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE; }
}
static VkCompareOp cmp_op(int f) { return f >= 1 && f <= 8 ? (VkCompareOp)(f - 1) : VK_COMPARE_OP_ALWAYS; }   // NVN NEVER..ALWAYS = 1..8, Vulkan 0..7 in the same order
static VkSampler make_sampler(const samp_par *p) {
    VkSamplerCustomBorderColorCreateInfoEXT cb = {VK_STRUCTURE_TYPE_SAMPLER_CUSTOM_BORDER_COLOR_CREATE_INFO_EXT};
    VkSamplerReductionModeCreateInfo rd = {VK_STRUCTURE_TYPE_SAMPLER_REDUCTION_MODE_CREATE_INFO, NULL, p->reduction == 1 ? VK_SAMPLER_REDUCTION_MODE_MIN : p->reduction == 2 ? VK_SAMPLER_REDUCTION_MODE_MAX : VK_SAMPLER_REDUCTION_MODE_WEIGHTED_AVERAGE};
    VkSamplerCreateInfo ci = {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO, p->reduction ? &rd : NULL};
    ci.magFilter = p->magf ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    ci.minFilter = p->minf == 1 || p->minf == 3 || p->minf == 5 ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    ci.mipmapMode = p->minf == 4 || p->minf == 5 ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST;
    ci.addressModeU = wrap(p->ws); ci.addressModeV = wrap(p->wt); ci.addressModeW = wrap(p->wr);
    // Vulkan requires |mipLodBias| <= maxSamplerLodBias, maxLod >= minLod,
    // and the samplerAnisotropy feature for anisotropy (gated by V.max_aniso).
    // NVN's bias range is -16..15.99; no mipmap filter: level 0 only (GL's rule).
    float bias_limit = V.props.limits.maxSamplerLodBias;
    ci.mipLodBias = fminf(fminf(15.99f, bias_limit), fmaxf(fmaxf(-16, -bias_limit), p->lod_bias));
    ci.maxAnisotropy = fminf(V.max_aniso, fmaxf(1, floorf(p->aniso)));
    ci.anisotropyEnable = ci.maxAnisotropy > 1;
    ci.compareEnable = p->cmp_mode == 1; ci.compareOp = cmp_op(p->cmp_func);
    { static int lit = -1; if (lit < 0) { const char *e = getenv("DM_VK_X_SHADOWLIT"); lit = e && atoi(e); }   // DM_VK_X_SHADOWLIT=1 (start-up, A/B): every depth compare passes (no shadows)
      if (lit && ci.compareEnable) ci.compareOp = VK_COMPARE_OP_ALWAYS; }
    ci.minLod = p->minf >= 2 ? fmaxf(0, p->lod_min) : 0;
    ci.maxLod = p->minf >= 2 ? fmaxf(ci.minLod, p->lod_max) : 0.25f;
    // DM_VK_MIP_MAX=<level> (A/B): cap every sampler's chosen mip at this level (0 = always level 0). A ground plane seen at a shallow angle picks a very high mip;
    // if a material reads flat while its neighbours are detailed, this says whether the mip choice or the texture/UVs is at fault
    { static int mm = -2; if (mm < -1) { const char *e = getenv("DM_VK_MIP_MAX"); mm = e && *e ? atoi(e) : -1; }   // -2: not read, -1: unset
      if (mm >= 0) { if (ci.maxLod > (float)mm) ci.maxLod = (float)mm; if (ci.minLod > ci.maxLod) ci.minLod = ci.maxLod; if (ci.mipLodBias < 0) ci.mipLodBias = 0; } }   // (maxLod < minLod is invalid Vulkan usage)
    int border = ci.addressModeU == VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER || ci.addressModeV == VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER || ci.addressModeW == VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER;
    ci.borderColor = VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK;
    if (border) {
        const float *b = p->border;
        if (b[0] == 0 && b[1] == 0 && b[2] == 0 && b[3] == 1) ci.borderColor = VK_BORDER_COLOR_FLOAT_OPAQUE_BLACK;
        else if (b[0] == 1 && b[1] == 1 && b[2] == 1 && b[3] == 1) ci.borderColor = VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE;
        else if ((b[0] || b[1] || b[2] || b[3]) && V.has_custom_border) {
            ci.borderColor = VK_BORDER_COLOR_FLOAT_CUSTOM_EXT; memcpy(cb.customBorderColor.float32, b, 16); cb.format = VK_FORMAT_UNDEFINED;
            cb.pNext = (void *)ci.pNext; ci.pNext = &cb;
        }
    }
    VkSampler s; VkResult sr = vkCreateSampler(V.dev, &ci, NULL, &s);
    if (sr) {   // silent before: a sampler the driver refuses made the material that uses it sample with whatever the default binding gives (a flat colour)
        VKRED_ONCE(90, "vkCreateSampler failed (%d): filters %d/%d, mip %d, wrap %d/%d/%d, border %d, custom border %d, aniso %.1f (max %.1f), compare %d, lod %g..%g bias %g",
                   sr, ci.magFilter, ci.minFilter, ci.mipmapMode, ci.addressModeU, ci.addressModeV, ci.addressModeW, ci.borderColor, ci.pNext == &cb, p->aniso, V.max_aniso, ci.compareOp, ci.minLod, ci.maxLod, ci.mipLodBias);
        return VK_NULL_HANDLE; }
    return s;
}
volatile int g_vk_samp_log;   // DM_VK_SAMP_LOG=<n> (live, gfx_vk_exec.c x_read): the next n sampler registrations, in time order with the replay's lines
volatile int g_vk_samp_log_boot;   // the start-up value mtl_reg_samp took below, which x_read's first read must not arm a second time
void mtl_reg_samp(int sid, const samp_par *sp) {
    if (sid < 0) return;
    { static int once; if (!once) { once = 1; const char *e = getenv("DM_VK_SAMP_LOG"); if (e && atoi(e) > 0) g_vk_samp_log_boot = g_vk_samp_log = atoi(e); } }   // (games register samplers at start, before the replay's live switches are read)
    if (g_vk_samp_log > 0) { extern uint64_t g_tex_frame; g_vk_samp_log--; LOG("[vk] sampler registered: id %d lod %g..%g min %d wrap %d/%d/%d aniso %.1f compare %d border %.2f,%.2f,%.2f,%.2f (present %llu, thread %d)",
        sid, sp->lod_min, sp->lod_max, sp->minf, sp->ws, sp->wt, sp->wr, sp->aniso, sp->cmp_mode, sp->border[0], sp->border[1], sp->border[2], sp->border[3], (unsigned long long)g_tex_frame, (int)gettid()); }
    pthread_mutex_lock(&g_rmu);
    if (sid >= g_nsreg) { int n = sid + 256; g_sreg = realloc(g_sreg, n * sizeof *g_sreg); g_sreg_ok = realloc(g_sreg_ok, n); g_samp = realloc(g_samp, n * sizeof *g_samp);
        g_sseq = realloc(g_sseq, n * sizeof *g_sseq); g_sold = realloc(g_sold, (size_t)n * SREG_OLD * sizeof *g_sold);
        memset(g_sreg_ok + g_nsreg, 0, n - g_nsreg); memset(g_samp + g_nsreg, 0, (n - g_nsreg) * sizeof *g_samp); memset(g_sseq + g_nsreg, 0, (n - g_nsreg) * sizeof *g_sseq);
        memset(g_sold + (size_t)g_nsreg * SREG_OLD, 0, (size_t)(n - g_nsreg) * SREG_OLD * sizeof *g_sold); g_nsreg = n; }
    if (!g_sreg_ok[sid] || memcmp(&g_sreg[sid], sp, sizeof *sp)) {
        sreg_ver *o = g_sold + (size_t)sid * SREG_OLD;
        if (g_sreg_ok[sid]) { memmove(o + 1, o, sizeof *o * (SREG_OLD - 1)); o[0] = (sreg_ver){g_sreg[sid], g_sseq[sid]}; }
        g_sreg[sid] = *sp; g_sreg_ok[sid] = 1; g_samp[sid] = VK_NULL_HANDLE; g_sseq[sid] = __atomic_add_fetch(&g_sregs, 1, __ATOMIC_RELEASE); __atomic_fetch_add(&g_samp_gen, 1, __ATOMIC_RELEASE); }   // samplers are cached by parameters below
    pthread_mutex_unlock(&g_rmu);
}
static nvn_hmap g_samp_cache = {.klen = sizeof(samp_par)};   // samp_par → VkSampler (VkSamplers are never destroyed: few distinct parameter sets)
static const samp_par *samp_at(int sid, uint64_t seq);
void vk_samp_describe_at(int sid, uint64_t seq, char *out, size_t n) {   // the registered parameters a bind made after seq registrations sees (traces; 0: the newest)
    pthread_mutex_lock(&g_rmu);
    if (sid > 0 && sid < g_nsreg && g_sreg_ok[sid]) { const samp_par *p = samp_at(sid, seq); snprintf(out, n, "sampler %d: wrap %d %d %d min %d mag %d lod %g..%g bias %g aniso %g cmp %d/%d red %d border %g %g %g %g", sid, p->ws, p->wt, p->wr,
        p->minf, p->magf, p->lod_min, p->lod_max, p->lod_bias, p->aniso, p->cmp_mode, p->cmp_func, p->reduction, p->border[0], p->border[1], p->border[2], p->border[3]); }
    else snprintf(out, n, "sampler %d: not registered (dummy)", sid);
    pthread_mutex_unlock(&g_rmu);
}
void vk_samp_describe(int sid, char *out, size_t n) { vk_samp_describe_at(sid, 0, out, n); }
static const samp_par *samp_at(int sid, uint64_t seq) {   // under g_rmu: the version a bind made after seq registrations sees; NULL when not registered
    if (sid <= 0 || sid >= g_nsreg || !g_sreg_ok[sid]) return NULL;
    if (!seq || g_sseq[sid] <= seq) return &g_sreg[sid];
    const sreg_ver *o = g_sold + (size_t)sid * SREG_OLD;
    for (int k = 0; k < SREG_OLD; k++) if (o[k].seq && o[k].seq <= seq) return &o[k].p;
    return &g_sreg[sid];   // older than what is kept: the newest
}
VkSampler vk_samp_at(int sid, uint64_t seq, int nearest) {   // the sampler a bind made after seq registrations sees (gfx_vk_exec.c samp_for)
    pthread_mutex_lock(&g_rmu);
    VkSampler s = VK_NULL_HANDLE; const samp_par *q = samp_at(sid, seq);
    if (q) { samp_par p = *q;
        if (nearest) { p.magf = 0; p.minf = p.minf == 1 ? 0 : p.minf == 3 || p.minf == 4 || p.minf == 5 ? 2 : p.minf; p.aniso = 1; p.reduction = 0; }
        if (!(s = nvn_hm_get(&g_samp_cache, &p)) && (s = make_sampler(&p))) nvn_hm_put(&g_samp_cache, &p, s); }
    pthread_mutex_unlock(&g_rmu);
    return s;
}
VkSampler vk_samp_by_id(int sid) {
    pthread_mutex_lock(&g_rmu);
    VkSampler s = VK_NULL_HANDLE;
    if (sid > 0 && sid < g_nsreg && g_sreg_ok[sid]) {
        s = g_samp[sid];
        if (!s) { s = nvn_hm_get(&g_samp_cache, &g_sreg[sid]); if (!s) { s = make_sampler(&g_sreg[sid]); if (s) nvn_hm_put(&g_samp_cache, &g_sreg[sid], s); } g_samp[sid] = s; }
    }
    pthread_mutex_unlock(&g_rmu);
    return s;
}
// The same sampler without filtering, for integer views: Maxwell reads integer texels unfiltered whatever the sampler says, while Vulkan forbids linear filtering of
// formats without SAMPLED_IMAGE_FILTER_LINEAR (Pokémon Legends: Arceus samples R8_UINT and R32_UINT views with trilinear samplers; the validation layer named them)
VkSampler vk_samp_by_id_nearest(int sid) {   // cached by its parameters, as the samplers themselves
    pthread_mutex_lock(&g_rmu);
    VkSampler s = VK_NULL_HANDLE;
    if (sid > 0 && sid < g_nsreg && g_sreg_ok[sid]) {
        samp_par p = g_sreg[sid]; p.magf = 0; p.minf = p.minf == 1 ? 0 : p.minf == 3 || p.minf == 4 || p.minf == 5 ? 2 : p.minf; p.aniso = 1; p.reduction = 0;
        if (!(s = nvn_hm_get(&g_samp_cache, &p)) && (s = make_sampler(&p))) nvn_hm_put(&g_samp_cache, &p, s);
    }
    pthread_mutex_unlock(&g_rmu);
    return s;
}
VkSampler vk_dummy_sampler(void) {
    static VkSampler s; if (s) return s;
    samp_par p = {0}; p.magf = 1; p.minf = 1; p.lod_max = 1000; p.aniso = 1; s = make_sampler(&p); return s;
}
// ---------------- dummies: what an unbound slot reads (zeros) ----------------
// kind (VK_DUMMY_*): what the binding declares its texels to be, so the view matches the shader's image type: float (RGBA8), uint (RGBA8UI), sint (RGBA8I), or a depth
// format (D32F) for a binding a depth comparison reads (vk_spv_dref.h: OpImage*Dref* needs a view whose format has depth comparison; Vulkan leaves it undefined on a
// colour one). A depth dummy is 2D / 2D array / cube only (the dimensions a comparison can take on every device); others fall back to the float one
VkImageView vk_dummy_view(int dim, int arrayed, int ms, int storage, int kind) {
    static VkImageView cache[4][2][2][2][4]; static vkimg_t *imgs[4][2][2][4]; static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
    int d = dim == 0 ? 0 : dim == 2 ? 2 : dim == 3 ? 3 : 1; arrayed = !!arrayed; ms = !!ms && d == 1; storage = !!storage;
    if (kind < 0 || kind > VK_DUMMY_DEPTH || (kind == VK_DUMMY_DEPTH && (storage || ms || (d != 1 && d != 3)))) kind = VK_DUMMY_FLOAT;
    pthread_mutex_lock(&mu);
    VkImageView v = cache[d][arrayed][ms][storage][kind];
    if (!v) {
        vkimg_t **pi = &imgs[d][ms][storage][kind];
        if (!*pi) {
            tex_t t; memset(&t, 0, sizeof t); t.magic = MAGIC('T', 'E', 'X', 0); t.serial = 1;
            t.d.format = kind == VK_DUMMY_UINT ? 0x27 : kind == VK_DUMMY_SINT ? 0x28 : kind == VK_DUMMY_DEPTH ? 0x34 : 0x25;   // RGBA8, RGBA8UI, RGBA8I, DEPTH32F
            t.d.width = t.d.height = 1; t.d.depth = d == 3 ? 12 : 6; t.d.levels = 1; t.d.samples = ms ? 4 : 0;
            t.d.target = d == 0 ? 3 : d == 2 ? 2 : d == 3 ? 9 : ms ? 6 : 4; t.d.flags = storage ? NVN_TEXTURE_FLAGS_IMAGE : 0;
            if (d == 2) t.d.depth = 1;
            *pi = img_new(&t, vk_fmt(t.d.format));
            if (!*pi) { pthread_mutex_unlock(&mu); VKRED_ONCE(177, "dummy image (kind %d, dimension %d) could not be made: the float one", kind, d); return kind ? vk_dummy_view(dim, arrayed, ms, storage, VK_DUMMY_FLOAT) : VK_NULL_HANDLE; }
            VkCommandBuffer cb = vk_upload_cmd(); vk_tex_prepare(cb, *pi);   // (clears it to zeros: colour or depth)
            VkClearColorValue z = {{0}}; VkImageSubresourceRange rg = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, VK_REMAINING_ARRAY_LAYERS};
            if (!ms && kind != VK_DUMMY_DEPTH) vkCmdClearColorImage(cb, (*pi)->img, VK_IMAGE_LAYOUT_GENERAL, &z, 1, &rg);
        }
        vkimg_t *im = *pi;
        VkImageViewType type = d == 0 ? (arrayed ? VK_IMAGE_VIEW_TYPE_1D_ARRAY : VK_IMAGE_VIEW_TYPE_1D) : d == 2 ? VK_IMAGE_VIEW_TYPE_3D : d == 3 ? (arrayed ? VK_IMAGE_VIEW_TYPE_CUBE_ARRAY : VK_IMAGE_VIEW_TYPE_CUBE) : (arrayed ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D);
        uint32_t nly = type == VK_IMAGE_VIEW_TYPE_CUBE ? 6 : type == VK_IMAGE_VIEW_TYPE_CUBE_ARRAY ? 12 : arrayed ? im->layers : 1;
        VkImageViewCreateInfo ci = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, NULL, 0, im->img, type, im->fmt, {0}, {kind == VK_DUMMY_DEPTH ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, nly}};
        VKCHK(vkCreateImageView(V.dev, &ci, NULL, &v)); cache[d][arrayed][ms][storage][kind] = v;
    }
    pthread_mutex_unlock(&mu);
    return v;
}
// A colour texture that holds one value (vk_tex_value_bits), for a binding a depth comparison reads: refused when the texture has no guest storage, or the GPU wrote the image
// (im->gpu_w: the guest memory is not its content). gfx_vk_exec.c tex_desc_for
int vk_tex_one_value(const tex_t *t, const vkimg_t *im, float *out) {
    if (!t || !t->mem || !im || im->gpu_w) return 0;
    const vkfmt_t *f = vk_fmt(t->d.format);
    if (!f || f->compressed || f->dec || f->depth || f->stencil) return 0;
    return vk_tex_value_bits(&t->d, t->mem, t->L.size, f->vk, f->bpb, out);
}
// A depth view of one value v: what a depth comparison reads in place of a colour texture of one value (vk_depth_value_view's caller, tex_desc_for). The shapes are the depth dummy's
// (vk_dummy_view VK_DUMMY_DEPTH: dim 1, 2D / 2D array, or dim 3, cube / cube array, the same layer counts), but the D32F image is cleared to v instead of 0. Up to 16 (shape, value)
// views are kept for the life of the process (the games' defaults are a handful of values); beyond that, or for another dimension, VK_NULL_HANDLE
VkImageView vk_depth_value_view(int dim, int arrayed, float v) {
    static struct { int d, arrayed; uint32_t bits; VkImageView view; } cache[16]; static int n; static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
    if ((dim != 1 && dim != 3) || v != v) return VK_NULL_HANDLE;
    arrayed = !!arrayed; v = v < 0 ? 0 : v > 1 ? 1 : v; if (v == 0) v = 0;   // (-0 and 0 are one entry)
    uint32_t bits; memcpy(&bits, &v, 4);
    pthread_mutex_lock(&mu);
    for (int i = 0; i < n; i++) if (cache[i].d == dim && cache[i].arrayed == arrayed && cache[i].bits == bits) { VkImageView r = cache[i].view; pthread_mutex_unlock(&mu); return r; }
    if (n == 16) { pthread_mutex_unlock(&mu); return VK_NULL_HANDLE; }
    const vkfmt_t *f = vk_fmt(0x34);   // DEPTH32F
    tex_t t; memset(&t, 0, sizeof t); t.magic = MAGIC('T', 'E', 'X', 0); t.serial = 1;
    t.d.format = 0x34; t.d.width = t.d.height = 1; t.d.depth = dim == 3 ? 12 : 6; t.d.levels = 1; t.d.samples = 0; t.d.target = dim == 3 ? 9 : 4;
    vkimg_t *im = f ? img_new(&t, f) : NULL;
    if (!im) { pthread_mutex_unlock(&mu); return VK_NULL_HANDLE; }
    if (!(im->usage & VK_IMAGE_USAGE_TRANSFER_DST_BIT) || !(im->aspect & VK_IMAGE_ASPECT_DEPTH_BIT)) { vk_defer_free_image(im->img, im->mem); free(im); pthread_mutex_unlock(&mu); return VK_NULL_HANDLE; }
    VkCommandBuffer cb = vk_upload_cmd(); vk_tex_prepare(cb, im);   // (GENERAL, and cleared to 0 behind a barrier; the clear below follows it)
    VkClearDepthStencilValue cv = {v, 0}; VkImageSubresourceRange rg = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, VK_REMAINING_ARRAY_LAYERS};
    vkCmdClearDepthStencilImage(cb, im->img, VK_IMAGE_LAYOUT_GENERAL, &cv, 1, &rg);
    VkMemoryBarrier mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, NULL, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT};
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &mb, 0, NULL, 0, NULL);
    VkImageViewType type = dim == 3 ? (arrayed ? VK_IMAGE_VIEW_TYPE_CUBE_ARRAY : VK_IMAGE_VIEW_TYPE_CUBE) : (arrayed ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D);
    uint32_t nly = type == VK_IMAGE_VIEW_TYPE_CUBE ? 6 : type == VK_IMAGE_VIEW_TYPE_CUBE_ARRAY ? 12 : arrayed ? im->layers : 1;
    VkImageViewCreateInfo ci = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, NULL, 0, im->img, type, im->fmt, {0}, {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, nly}};
    VkImageView view = VK_NULL_HANDLE; VKCHK(vkCreateImageView(V.dev, &ci, NULL, &view));
    cache[n].d = dim; cache[n].arrayed = arrayed; cache[n].bits = bits; cache[n].view = view; n++;   // (one image a view: the image stays with its views for good, as the dummies')
    pthread_mutex_unlock(&mu);
    return view;
}
VkBufferView vk_dummy_tbuf(int storage) {
    static VkBufferView v[2]; static VkBuffer b; static VkDeviceMemory m; storage = !!storage;
    if (v[storage]) return v[storage];
    if (!b) {
        VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, NULL, 0, 65536, VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_TEXEL_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, VK_SHARING_MODE_EXCLUSIVE};
        VKCHK(vkCreateBuffer(V.dev, &bi, NULL, &b)); VkMemoryRequirements req; vkGetBufferMemoryRequirements(V.dev, b, &req);
        VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, req.size, vk_mem_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, 0)};
        VKCHK(vkAllocateMemory(V.dev, &ai, NULL, &m)); VKCHK(vkBindBufferMemory(V.dev, b, m, 0));
        void *p; VKCHK(vkMapMemory(V.dev, m, 0, VK_WHOLE_SIZE, 0, &p)); memset(p, 0, 65536);
    }
    VkBufferViewCreateInfo ci = {VK_STRUCTURE_TYPE_BUFFER_VIEW_CREATE_INFO, NULL, 0, b, VK_FORMAT_R32_UINT, 0, 65536};
    VKCHK(vkCreateBufferView(V.dev, &ci, NULL, &v[storage]));
    return v[storage];
}
// a buffer texture's texel buffer view over its pool (cached by texture contents: the registered copy).
// Vulkan 1.3 / VK_EXT_texel_buffer_alignment supports single-texel element alignment (uniform/storageTexelBufferOffsetSingleTexelAlignment),
// allowing buffer views to be created directly on the live GPU pool buffer (zero copy, same as Metal on iOS/macOS).
// Final Fantasy Resonance (Unreal Engine 5.6) binds its Niagara sprite particles' parameters (R32F, 44/36 elements: colours, sizes)
// at offsets 36 bytes past a multiple of Adreno's 64, computed by GPU compute shaders into the pool buffer.
// If the driver rejects the offset, a read-only view falls back to the CPU copy (vk_ubd_read) into aligned scratch, made per bind: it reads the bytes as last copied
// back, so parameters a compute shader wrote earlier in the same submission are stale there; a storage one keeps the dummy (its writes would go to the copy).
typedef struct { uint64_t mem, pool; uint32_t fmt, n; } tbkey;   // pool: the chunk's serial (vkpool_t.serial)
static nvn_hmap g_tbuf_cache = {.klen = sizeof(tbkey)}; static pthread_mutex_t g_tbuf_mu = PTHREAD_MUTEX_INITIALIZER;
// A pool chunk goes (gfx_vk_core.c mtl_pool_del): the views over its buffer leave the cache and are destroyed once the GPU is past the submission open or next (vk_defer_free_bview,
// listed before the buffer itself). Keyed by the serial they were never handed out again (a pool made at the same address has another serial), but never destroyed either: one
// VkBufferView and one entry per buffer texture bound from every pool ever made stayed for the life of the process (a game that makes and drops pools as it streams kept growing)
void vk_tbuf_drop_pool(uint64_t serial) {
    for (int n = 64; n == 64;) {   // 64 keys a pass (nvn_hm_del rehashes), the views destroyed outside the lock
        tbkey ks[64]; VkBufferView vs[64]; n = 0;
        pthread_mutex_lock(&g_tbuf_mu);
        for (uint32_t i = 0; i < g_tbuf_cache.cap && n < 64; i++) {
            if (!g_tbuf_cache.vals[i]) continue;
            memcpy(&ks[n], g_tbuf_cache.keys + (size_t)i * g_tbuf_cache.klen, sizeof ks[n]);
            if (ks[n].pool == serial) n++;
        }
        int nv = 0; for (int j = 0; j < n; j++) { VkBufferView v = nvn_hm_del(&g_tbuf_cache, &ks[j]); if (v) vs[nv++] = v; }
        pthread_mutex_unlock(&g_tbuf_mu);
        for (int j = 0; j < nv; j++) vk_defer_free_bview(vs[j]);
    }
}
// DM_VK_TBUF_FLOAT=1 (start-up; a game's android.tsv): a buffer texture of 32-bit integer texels (R32UI, R32I and their two-, three- and four-channel kinds) is viewed
// with the float format of the same layout. The translated shaders declare every texel buffer float and take its texels as their bits (the integer-texel variant,
// gfx_vk_shader.c spv_int_images, retypes the buffer and bitcasts each fetch and store), so a float view gives them the same words with no variant: no second shader
// module, no second pipeline part and no compile at the first draw for a shader whose buffers hold integers. FINAL FANTASY RESONANCE's particles (Niagara: R32UI and
// R32I parameter buffers) made 19 vertex, 27 fragment and 32 compute variants of that kind in five minutes, each a compile at its first draw. A fetch or a store of
// 32-bit float texels moves the words as they are (no filter, no conversion: texel buffers have neither), so what the shader reads and writes is unchanged
static int tbuf_float_on(void) {
    static int on = -1; if (on < 0) { const char *e = getenv("DM_VK_TBUF_FLOAT"); on = e && atoi(e) != 0; if (on) VKLOG("buffer textures of 32-bit integer texels are viewed as floats (DM_VK_TBUF_FLOAT): no integer-texel shader variants for them"); }
    return on;
}
static int tbuf_float_fmt(const vkfmt_t *f) { return f && f->vk >= VK_FORMAT_R32_UINT && f->vk <= VK_FORMAT_R32G32B32A32_SFLOAT && f->is_int; }   // 32-bit integer texels
static VkFormat tbuf_float_twin(VkFormat vk) {   // the float format of such a format's layout
    return vk <= VK_FORMAT_R32_SINT ? VK_FORMAT_R32_SFLOAT : vk <= VK_FORMAT_R32G32_SINT ? VK_FORMAT_R32G32_SFLOAT : vk <= VK_FORMAT_R32G32B32_SINT ? VK_FORMAT_R32G32B32_SFLOAT : VK_FORMAT_R32G32B32A32_SFLOAT;
}
int vk_tbuf_float(const tex_t *t) { return tbuf_float_on() && t && tbuf_float_fmt(vk_fmt(t->d.format)); }
static VkFormat tbuf_vkfmt(const tex_t *t, const vkfmt_t *f, int as_float) {   // the view's format: the float kind of the same layout where asked and vk_tbuf_float allows
    if (!as_float || !vk_tbuf_float(t)) return f->vk;
    return tbuf_float_twin(f->vk);
}
VkBufferView vk_tbuf_view_f(const tex_t *t, int storage, int as_float);
unsigned g_tbuf_copies;   // views over a per-bind copy in scratch memory (gfx_vk_exec.c stage_set: such a stage is not kept for later draws, rmemo)
VkBufferView vk_tbuf_view(const tex_t *t, int storage) { return vk_tbuf_view_f(t, storage, 0); }
// as_float: the float view of 32-bit integer texels (vk_tbuf_float; the caller asks for it only where the shader's binding declares no integer format)
VkBufferView vk_tbuf_view_f(const tex_t *t, int storage, int as_float) {
    // keyed by the pool too: a pool finalized and another made at the same address has a new VkBuffer, and the old one's memory is freed once the GPU is past it. Keyed by address
    // alone, the view over the old buffer was handed out again and shaders read and wrote freed memory, which the kernel gives to newer buffers (Xenoblade Chronicles 3: the
    // allocator kept inside one of its memory pools had its tree bins overwritten during the opening movie, and malloc crashed at the next scene)
    uint64_t addr = (uint64_t)(uintptr_t)t->mem;
    vkpool_t *pl = t->mem ? vk_pool_of(addr, 1) : NULL;
    if (!pl) {
        const vkfmt_t *f = vk_fmt(t->d.format);
        VkDeviceSize n = f && f->bpb ? (VkDeviceSize)t->d.width * f->bpb : 0;
        // the whole copy, not one byte: past the virtual pool vk_ubd_read would fall back to a plain memcpy of the reserved (no-access) range
        if (t->mem && n && nvn_sparse_address_pool(addr, n)) {
            if (storage) return vk_dummy_tbuf(storage);   // a sparse pool's physical buffer can go away; never cache a view over it
            VkDeviceSize so; VkBuffer b;
            VkDeviceSize al = V.props.limits.minTexelBufferOffsetAlignment;
            VkDeviceSize eu = V.tbuf_align_uniform ? V.tbuf_align_uniform : al;
            VkDeviceSize es = V.tbuf_align_storage ? V.tbuf_align_storage : al;
            VkDeviceSize sa = al; if (eu > sa) sa = eu; if (es > sa) sa = es;
            uint8_t *p = vk_scratch(n, sa, &b, &so); void vk_ubd_read(uint64_t a, uint64_t n, uint8_t *dst); vk_ubd_read(addr, n, p);
            VkBufferViewCreateInfo ci = {VK_STRUCTURE_TYPE_BUFFER_VIEW_CREATE_INFO, NULL, 0, b, tbuf_vkfmt(t, f, as_float), so, n}; VkBufferView v = VK_NULL_HANDLE;
            if (!vkCreateBufferView(V.dev, &ci, NULL, &v)) vk_defer_free_bview(v);
            return v;   // the per-bind copy is not cached: no live guest pool owns this view
        }
        if (t->mem) VKRED_ONCE(16, "buffer texture not in a pool (format %#x, %u elements)", t->d.format, t->d.width);
        return vk_dummy_tbuf(storage);
    }
    // its texels into the pool's next chunk: keyed by the bridge over the chunks (gfx_vk_core.c "Ranges across chunks"), whose buffer vk_buf_at gives the view below, and whose
    // views go with it (vk_tbuf_drop_pool of its serial). Looked up before the cache's lock is taken: making a bridge may give chunks their buffer and waits for its bind
    { const vkfmt_t *f = vk_fmt(t->d.format); uint64_t n = f && f->bpb ? (uint64_t)t->d.width * f->bpb : 0;
      if (n && addr + n > pl->hi && pl->hi < pl->end && addr + n <= pl->end) { vkpool_t *bp = vk_pool_bridge(addr, n); if (bp) pl = bp; } }
    tbkey k = {addr, pl->serial, (uint32_t)t->d.format | (as_float && vk_tbuf_float(t) ? 0x80000000u : 0), t->d.width};   // (the float view of integer texels is another view)
    pthread_mutex_lock(&g_tbuf_mu);
    VkBufferView v = nvn_hm_get(&g_tbuf_cache, &k);
    if (!v) {
        const vkfmt_t *f = vk_fmt(t->d.format); VkBuffer b; VkDeviceSize off = 0;
        VkDeviceSize al = V.props.limits.minTexelBufferOffsetAlignment;
        // The pool and scratch buffers carry both UNIFORM_TEXEL_BUFFER and STORAGE_TEXEL_BUFFER usage (POOL_USAGE), so both rules apply to every view
        // (VUID-VkBufferViewCreateInfo-buffer-02750 / -02751), whatever the descriptor kind; the cache key has no storage either, one view serves both kinds.
        // Single-texel alignment allows a multiple of min(alignment, texel size); without it only a multiple of the alignment itself. Take the stricter of the two.
        VkDeviceSize eu = V.tbuf_align_uniform ? V.tbuf_align_uniform : al;
        VkDeviceSize es = V.tbuf_align_storage ? V.tbuf_align_storage : al;
        VkDeviceSize sa = al; if (eu > sa) sa = eu; if (es > sa) sa = es;   // scratch copies satisfy both rules too
        int in = f && t->mem && vk_buf_at((uint64_t)(uintptr_t)t->mem, (uint64_t)t->d.width * f->bpb, &b, &off);
        if (in && f->bpb) {
            VkDeviceSize need_u = V.tbuf_single_uniform && f->bpb < eu ? f->bpb : eu;
            VkDeviceSize need_s = V.tbuf_single_storage && f->bpb < es ? f->bpb : es;
            VkDeviceSize need = need_u > need_s ? need_u : need_s;
            int ok_align = (off % need == 0);
            if (ok_align) {
                VkBufferViewCreateInfo ci = {VK_STRUCTURE_TYPE_BUFFER_VIEW_CREATE_INFO, NULL, 0, b, tbuf_vkfmt(t, f, as_float), off, (VkDeviceSize)t->d.width * f->bpb};
                if (!vkCreateBufferView(V.dev, &ci, NULL, &v)) {
                    nvn_hm_put(&g_tbuf_cache, &k, v);
                    if (off % al != 0) {
                        static unsigned nc; if (nc++ < 4) VKLOG("buffer texture at a misaligned offset (%llu, not a multiple of %llu; format %#x, %u elements): direct GPU buffer view created", (unsigned long long)off, (unsigned long long)al, t->d.format, t->d.width);
                    }
                } else {
                    v = VK_NULL_HANDLE;
                }
            }
        }
        if (!v && in && !storage) {
            // The bind is already inside a render pass (prepare_draw begins it before stage_set): record no copy there, as Vulkan forbids it. The CPU copy the host used
            // before the direct views is what is left for a driver that does not allow this offset.
            VkDeviceSize n = (VkDeviceSize)t->d.width * f->bpb, so; VkBuffer sb; void vk_ubd_read(uint64_t a, uint64_t n, uint8_t *dst);
            uint8_t *p = vk_scratch(n, sa, &sb, &so); vk_ubd_read((uint64_t)(uintptr_t)t->mem, n, p);
            VkBufferViewCreateInfo ci = {VK_STRUCTURE_TYPE_BUFFER_VIEW_CREATE_INFO, NULL, 0, sb, tbuf_vkfmt(t, f, as_float), so, n};
            if (vkCreateBufferView(V.dev, &ci, NULL, &v)) v = VK_NULL_HANDLE; else { vk_defer_free_bview(v); g_tbuf_copies++; }
            static unsigned nc; if (nc++ < 4) VKLOG("buffer texture at a misaligned offset (%llu, not a multiple of %llu; format %#x, %u elements): read from a copy", (unsigned long long)off, (unsigned long long)sa, t->d.format, t->d.width);
            pthread_mutex_unlock(&g_tbuf_mu); return v;   // (not cached: a copy of this bind's bytes)
        } else if (!v && in) VKRED_ONCE(16, "storage buffer texture at a misaligned offset: %llu, not a multiple of %llu (format %#x, %u elements): zeros", (unsigned long long)off, (unsigned long long)sa, t->d.format, t->d.width);
        else if (!in) VKRED_ONCE(16, "buffer texture not in a pool (format %#x, %u elements)", t->d.format, t->d.width);
    }
    pthread_mutex_unlock(&g_tbuf_mu);
    return v;
}
// Profile android_tbuf_2d_row on (game.tsv, default off): a 2D texture bound in a slot translated as a texture buffer is read as its row 0 (level 0, layer 0), what the slot's 1D integer fetch
// read as 2D rows before (x < 16384: row 0). The row is copied from guest memory (vk_ubd_read, block-linear or pitch-linear) into scratch for this bind, so the stage is
// not kept for later draws (g_tbuf_copies). Fate/Samurai Remnant's skinning vertex shaders read the bone matrices in slots 0-3 from texture buffers for some characters and
// from 2D textures for others: with the slots answered as buffers (shader_facts_manual.tsv) the second kind read zeros, and those bodies collapsed (a floating head)
VkBufferView vk_tex_row_view(const tex_t *t) {
    const vkfmt_t *f = vk_fmt(t->d.format);
    uint32_t row_bytes, rows, slices, bpb; uint64_t base; unsigned th, td; int linear = (t->d.flags & 0x10) != 0;
    static unsigned nr;
#define ROW_NO(why) do { if (nr++ < 16) VKLOG("[RED] 2D texture %ux%u format %#x flags %#x samples %u in a texture buffer slot: not read as a row (%s): zeros", t->d.width, t->d.height, t->d.format, t->d.flags, t->d.samples, why); return VK_NULL_HANDLE; } while (0)
    if (!f || !f->bpb) ROW_NO("no host format");
    if (!t->mem || t->d.target != 1 || t->d.samples > 1) ROW_NO("no memory, not 2D or multisampled");
    int bw, bh, gb = nvn_fmt_bpb(t->d.format, &bw, &bh); if (gb != (int)f->bpb || bw != 1 || bh != 1) ROW_NO("compressed or host texel size differs");   // plain texels only
    uint32_t w = t->d.width > 16384 ? 16384 : t->d.width;
    VkDeviceSize n = (VkDeviceSize)w * f->bpb;
    if (!linear && nvn_deswizzle_geom(&t->d, 0, 0, &row_bytes, &rows, &slices, &base, &th, &td, &bpb)) ROW_NO("no block-linear geometry");
    VkDeviceSize al = V.props.limits.minTexelBufferOffsetAlignment;
    VkDeviceSize eu = V.tbuf_align_uniform ? V.tbuf_align_uniform : al, es = V.tbuf_align_storage ? V.tbuf_align_storage : al;
    VkDeviceSize sa = al; if (eu > sa) sa = eu; if (es > sa) sa = es;
    VkBuffer sb; VkDeviceSize so; uint8_t *p = vk_scratch(n, sa, &sb, &so); void vk_ubd_read(uint64_t a, uint64_t n, uint8_t *dst);
    uint64_t a0 = (uint64_t)(uintptr_t)t->mem;
    if (linear) vk_ubd_read(a0, n, p);
    else {   // row 0 of a GOB is four 16-byte runs (nvn_deswizzle.c gob_off): copy them run by run; a GOB row's bytes past the texture's own are left out
        uint8_t tmp[16];
        for (uint32_t x = 0; x < n; x += 16) {
            uint32_t k = n - x < 16 ? (uint32_t)(n - x) : 16;
            vk_ubd_read(a0 + base + nvn_bl_offset(x, 0, 0, row_bytes, rows, th, td), 16, tmp); memcpy(p + x, tmp, k);
        }
    }
    VkBufferViewCreateInfo ci = {VK_STRUCTURE_TYPE_BUFFER_VIEW_CREATE_INFO, NULL, 0, sb, f->vk, so, n}; VkBufferView v;
    if (vkCreateBufferView(V.dev, &ci, NULL, &v)) ROW_NO("buffer view creation failed");
#undef ROW_NO
    vk_defer_free_bview(v); g_tbuf_copies++;
    static unsigned nc; if (nc++ < 4) VKLOG("2D texture %ux%u format %#x flags %#x (%s) bound in a texture buffer slot: row 0 read as %u texels (android_tbuf_2d_row)",
                                            t->d.width, t->d.height, t->d.format, t->d.flags, linear ? "pitch-linear" : "block-linear", w);
    return v;
}
// ---- texel buffer reads of textures ----
// A shader that declares a texel buffer over a 1D or 2D texture. Romance of the Three Kingdoms XIV's vertex shaders ae839f0c53f1f54c and 737a550eaf55c74e read slot 3 as a
// texel buffer in the game's own reflection (samplerBuffer / isamplerBuffer: the facts' "buffer", shader_glslc_reflection), and in some draws the game binds a 2D texture
// there (nvn target 1; most likely its small neutral one, as for the wind volumes above). Vulkan has no texel buffer view of an image, so the binding took the dummy of
// zeros ([RED] "reads texture slot 3 as a texel buffer ... a texture of target 1 is bound there: it reads zeros", 8 lines in a 16-minute session). On the Switch the
// texture's header decides how a fetch addresses the texels: an integer 1D fetch (TLDS 1D, how a buffer is read) through a 2D header most likely reads texel (x, 0), row
// 0 of level 0, and one past the row's end zeros, as any fetch outside a texture (an assumption from how the texture unit takes the header: not measured on the hardware).
// So such a binding now reads a buffer of TB2D_BYTES that holds a copy of that row (vkCmdCopyImageToBuffer of a width x 1 region) followed by zeros, through a texel
// buffer view in the format a buffer texture of the texture's format is viewed in (tbuf_vkfmt: its own, or with DM_VK_TBUF_FLOAT the float one of 32-bit integer
// texels where the binding declares no integer format), so the shader variant follows the view's class as for a buffer texture (gfx_vk_exec.c tbuf_desc_for). The row
// is copied in the image's format, so the view's format must have its texel size (a view of the texture in another format of the same size reads the same bytes, as on
// the Switch). The copy is made at the binding's first read and freed with the texture's image (img_drop: an eviction, its pool's end, the idle trim); it is recorded in
// the upload command buffer behind a full barrier, and copied again when the texture's content can have changed, as the 3D copies above (after a fill on the CPU's side,
// cgen, at the next read; for a texture the GPU writes once a present while it is read so).
// Romance of the Three Kingdoms 8 Remake's vertex shader d07ed992f95ff00f declares slots 0-3 as samplerBuffer and meets more kinds there, each [RED] before; now read the same way:
// - a 3D texture, a 2D array, a cube or a cube array (slot 2: a 1x1 RGBA8 3D one): row 0 of level 0 of slice 0 / layer 0 / face 0 (vk_tex_row_kind), the same copy of a w x 1 x 1
//   region at layer 0 and depth 0;
// - a colour texture whose channels are mapped (slot 3: a 4x4 RGBA8 one with a texture or view swizzle), which a texel buffer view cannot apply: where the GPU has not written its
//   image, its guest storage is its content on the Switch and here, so row 0 is read on the CPU from that storage (vk_tex_swz_row0: no deswizzle of the level), the mapping applied
//   texel by texel into four-component texels of its component type (formats whose channels are all of one size, in R, G, B, A order), and uploaded as the block-compressed rows are;
//   read again after a CPU-side fill (cgen), as those. A mapping that moves nothing once a read fills a format's missing components (R32F under R, 0, 0, 1) needs none. One whose
//   content is only on the GPU's side (the GPU writes it, or its storage is none the CPU reads: in battle the game leaves a 1024x1024 RGBA8 one with a mapping there, build
//   1.0.1-17) has its row copied as the image holds it and mapped on the GPU ("channel mappings on the GPU" above: the same moves of the same bits), copied again as a GPU copy is
//   (after a CPU-side fill, and once a present while the GPU writes it);
// - a depth texture (slots 0 and 1: the 1280x720 DEPTH24_STENCIL8 depth buffer): row 0 of level 0 of its depth aspect as floats ("depth texels as floats": D16 through an R16_UNORM
//   view, D32F through R32_SFLOAT, D24 made floats by d24float.comp, through R32_SFLOAT), so a fetch reads (d, 0, 0, 1), as a depth texture read without a comparison; copied again
//   once a present while the GPU writes it, as a colour one. A stencil texture, a view of a combined one's stencil, and a depth texture with a mapping keep the dummy.
// One copy holds one kind of content (key): a row as the image holds it, or one mapping's; an image read both ways in one upload command buffer gets a [RED] line, as only the last
// fill reaches both. Single-sample only, a row of up to TB2D_BYTES, and only for sampled bindings (a storage one's writes would go to the copy): otherwise, or where the device has
// no texel buffer of the format, the dummy and the [RED] line as before, which names the reason. DM_VK_TBUF_2D_COPY=0 (live, gfx_vk_exec.c tbuf_desc_for): the dummy for all of them.
// A copy holds its row and then zeros: its buffer is the row's bytes and a tail of at least TB2D_TAIL zeros, rounded up to TB2D_TAIL (4 KB, a page), at most TB2D_BYTES, and its
// views cover the whole buffer, so a fetch up to the tail's end reads zeros as before (a 4x4 RGBA8 texture: 1024 texels, then out of the view; a fetch past a view's range is the
// device's: the Adreno texture unit bounds a buffer fetch by the view's element count, as the 64 KB copies were bounded at 64 KB; not measured past them). A view of a wider texel
// than the copy was made for (a channel-mapped row of four-component texels) makes the copy again, larger. The game cycles textures through its vertex-stage slots: with 64 copies of
// 64 KB at most, d07ed992f95ff00f's slots met "64 copies are alive already" within 3 minutes of play (640x360 R8, 4x4 RGBA8, 1x1 R32F, 1x1 RGBA32F). Now the least recently read copy
// goes (its image keeps none: a read makes it again) once TB2D_COUNT copies or TB2D_BUDGET bytes are alive, through the deferred frees, so a submission that read it keeps it.
// Least recently read by its reads here (used): a draw whose stage takes its descriptor set from the set memo (gfx_vk_exec.c set_memo_get, rmemo_take) does not come here, so its
// copies keep the tick of their read when the set was collected. The memo holds within one submission, and the first draw to collect that set in it read them here, so a copy read
// in a submission is newer than every copy not read in it, which go first; a memoized set's copy evicted in the same submission keeps its buffer until the GPU is past it
// (the deferred frees), and its content of that submission's fill.
// A copy's buffer takes a slot of the image blocks (gfx_vk_core.c vk_image_memory: 8 to 64 KB, in blocks of 2 MB and more shared with the small images), so 256 copies are a few
// driver allocations, not 256 (each one a mapping of the process on Adreno, as the images'); its slot is freed with its buffer through the deferred frees. A device whose
// bufferImageGranularity is over 4 KB (a buffer beside an image in a block would need more room between them) gives each its own memory, as before
enum { TB2D_BYTES = 64 << 10, TB2D_TAIL = 4 << 10, TB2D_COUNT = 256, TB2D_BUDGET = 8 << 20 };   // a copy at most (16384 RGBA8 texels); its zero tail at least, and its rounding; copies and their memory alive at most
uint64_t g_tb2d_made, g_tb2d_copies, g_tb2d_binds, g_tb2d_evicted;   // (gfx_vk.h)
static uint64_t g_tb2d_tick;   // reads of copies so far (a copy's used: the replay thread's)
uint64_t g_tb2d_bc_rows, g_tb2d_swz_rows, g_tb2d_depth_rows, g_tb2d_swz_gpu_rows;   // of the copies: rows of a block-compressed texture decoded on the CPU, rows mapped on the CPU, rows of a depth texture's depth, rows mapped on the GPU
__thread uint32_t vk_tb2d_texels; __thread int vk_tb2d_vkfmt, vk_tb2d_how, vk_tb2d_sw[4];   // the last vk_tbuf_view_2d's row: its texels, the view's VkFormat, how it is filled (TB2D_GPU ..., gfx_vk.h), and its mapping
static const char *const tb2d_why[] = {NULL, "its row is over 64 KB", "its buffer could not be made", "its block-compressed row cannot be decoded (its storage or blocks refused)",
                                       "its channels are swizzled and its row cannot be read from its guest storage (refused)",
                                       "its channels are swizzled and the channel-mapping compute pipeline could not be made (shaders/swzrow.comp)"};   // (im->tb2d_no: refused once, not tried at every read)
static int swz_plain_in(VkComponentMapping s, VkFormat vk) { int sw[4] = {(int)s.r, (int)s.g, (int)s.b, (int)s.a}; return vk_swz_plain(sw, vk_swz_comps(vk)); }   // (a texel buffer view has no mapping)
// the buffer of a copy whose row is row bytes: the row and at least TB2D_TAIL zeros, rounded up to TB2D_TAIL, at most TB2D_BYTES (above)
static uint64_t tb2d_size(uint64_t row) { uint64_t n = (row + 2 * (uint64_t)TB2D_TAIL - 1) / TB2D_TAIL * TB2D_TAIL; return n < TB2D_BYTES ? n : TB2D_BYTES; }
// Room for a copy of bytes: the least recently read copies go (not keep's: the image being bound) while TB2D_COUNT copies or TB2D_BUDGET bytes would be passed. Each goes as at its
// image's end (tb2d_free: its views and buffer once the GPU is past this submission, which may have read it already); its image is left without one
static void tb2d_room(uint64_t bytes, const vkimg_t *keep) {
    for (;;) {
        pthread_mutex_lock(&g_tb2d_mu);
        struct vk_tb2d *v = NULL;
        if (g_tb2d_live >= TB2D_COUNT || g_tb2d_mem + bytes > TB2D_BUDGET) for (struct vk_tb2d *c = g_tb2d_head; c; c = c->next) if (c->owner != keep && (!v || c->used < v->used)) v = c;
        if (v) { v->owner->tb2d = NULL; tb2d_unlink(v); g_tb2d_evicted++; }
        pthread_mutex_unlock(&g_tb2d_mu);
        if (!v) return;
        tb2d_free(v);
    }
}
// A copy's buffer of size bytes, device-local in a slot of the image blocks (above; memory of its own where the device's granularity is over 4 KB, or vk_image_memory gives it
// that), its views made apart (vk_tbuf_view_2d), in the list of live copies as im's; NULL where it cannot be made
static struct vk_tb2d *tb2d_new(vkimg_t *im, uint64_t size) {
    struct vk_tb2d *c = calloc(1, sizeof *c); if (!c) return NULL;
    VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, NULL, 0, size, VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, VK_SHARING_MODE_EXCLUSIVE};
    if (vkCreateBuffer(V.dev, &bi, NULL, &c->buf)) { free(c); return NULL; }
    VkMemoryRequirements req; vkGetBufferMemoryRequirements(V.dev, c->buf, &req);
    uint32_t ty = vk_mem_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT); VkDeviceSize off = 0;
    if (ty == UINT32_MAX) { vkDestroyBuffer(V.dev, c->buf, NULL); free(c); return NULL; }
    if (V.props.limits.bufferImageGranularity <= 4096) c->mem = vk_image_memory(&req, ty, &off, &c->sub);
    else { VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, req.size, ty}; if (vkAllocateMemory(V.dev, &ai, NULL, &c->mem)) c->mem = VK_NULL_HANDLE; }
    if (!c->mem) { vkDestroyBuffer(V.dev, c->buf, NULL); free(c); return NULL; }
    if (vkBindBufferMemory(V.dev, c->buf, c->mem, off)) {   // (a slot goes back as at a copy's end: no commands name the buffer)
        if (c->sub) vk_defer_free_buffer_sub(c->buf, c->sub); else { vkDestroyBuffer(V.dev, c->buf, NULL); vkFreeMemory(V.dev, c->mem, NULL); }
        free(c); return NULL; }
    c->bytes = req.size; c->size = size; c->owner = im;
    pthread_mutex_lock(&g_tb2d_mu); tb2d_link(c); im->tb2d = c; pthread_mutex_unlock(&g_tb2d_mu);
    return c;
}
// c is about to hold content of key (0 a row as the image holds it, else a mapped row): where it held another kind, zeros over it again first (a shorter row leaves none of the
// longer one past it), and a [RED] line where the other kind was filled in this upload command buffer (its reads see this fill too). Called after vk_upload_cmd (g_up_gen is its)
static void tb2d_rekey(struct vk_tb2d *c, const vkimg_t *im, uint64_t key) {
    if (c->key == key || !c->cgen) return;
    if (c->up == g_up_gen)
        VKRED_ONCE(179, "an image of %ux%u (nvn format %#x) is read as a texel buffer with two channel mappings (or with and without one) in one upload command buffer: its one row copy holds the last for both",
                   im->w, im->h, im->nvn_format);
    c->zeroed = 0;
}
// im's row 0 of level 0 (layer 0, slice 0; a depth image's depth aspect) into c's buffer, in the upload command buffer (as3d_copy above): zeros over the whole buffer the first time,
// then the row over its start; conv: a D24 depth aspect, made floats on the way (stage_image, then a copy out of its buffer). While im has no content yet (never prepared) the buffer
// keeps its zeros, and is copied at the next read. 0: the depth could not be converted (nothing copied)
static int tb2d_copy(struct vk_tb2d *c, const vkimg_t *im, int conv) {
    VkCommandBuffer cb = vk_upload_cmd();
    tb2d_rekey(c, im, 0);
    vk_img_barrier_all(cb);   // after im's upload or clear in this buffer, and after the earlier submissions' reads of the buffer (and of the scratch buffer)
    if (!c->zeroed) { vkCmdFillBuffer(cb, c->buf, 0, VK_WHOLE_SIZE, 0); c->zeroed = 1; if (im->layout == VK_IMAGE_LAYOUT_GENERAL) vk_img_barrier_all(cb); }   // (the row's copy writes over the fill)
    if (im->layout != VK_IMAGE_LAYOUT_GENERAL) return 1;
    VkImageAspectFlags as = im->aspect == VK_IMAGE_ASPECT_COLOR_BIT ? VK_IMAGE_ASPECT_COLOR_BIT : VK_IMAGE_ASPECT_DEPTH_BIT;
    VkBufferImageCopy r = {0, 0, 0, {as, 0, 0, 1}, {0, 0, 0}, {im->w, 1, 1}};   // (tightly packed: the row's texels from the buffer's start)
    if (!conv) vkCmdCopyImageToBuffer(cb, im->img, VK_IMAGE_LAYOUT_GENERAL, c->buf, 1, &r);
    else {
        VkBuffer sb = stage_image(cb, im, &r, 1, (VkDeviceSize)im->w * 4, 1); if (!sb) return 0;
        VkBufferCopy k = {0, 0, (VkDeviceSize)im->w * 4}; vkCmdCopyBuffer(cb, sb, c->buf, 1, &k);
    }
    c->cgen = im->cgen + 1; c->frame = g_tex_frame + 1; c->up = g_up_gen; c->key = 0; g_tb2d_copies++; g_tb2d_depth_rows += as != VK_IMAGE_ASPECT_COLOR_BIT;
    return 1;
}
// texels of bpt bytes made on the CPU (row, n of them) uploaded over the start of c's buffer through scratch memory, as the content of key; same ordering as tb2d_copy (a barrier first;
// zeros over the whole buffer the first time)
static void tb2d_put(struct vk_tb2d *c, const vkimg_t *im, const uint8_t *row, uint32_t n, unsigned bpt, uint64_t key) {
    VkBuffer sb; VkDeviceSize so; uint8_t *p = vk_scratch((VkDeviceSize)n * bpt, 16, &sb, &so); memcpy(p, row, (size_t)n * bpt);
    VkCommandBuffer cb = vk_upload_cmd();
    tb2d_rekey(c, im, key);
    vk_img_barrier_all(cb);
    if (!c->zeroed) { vkCmdFillBuffer(cb, c->buf, 0, VK_WHOLE_SIZE, 0); c->zeroed = 1; vk_img_barrier_all(cb); }   // (the row's copy writes over the fill)
    VkBufferCopy r = {so, 0, (VkDeviceSize)n * bpt}; vkCmdCopyBuffer(cb, sb, c->buf, 1, &r);
    c->cgen = im->cgen + 1; c->frame = g_tex_frame + 1; c->up = g_up_gen; c->key = key; g_tb2d_copies++;
}
// A block-compressed texture's row 0 of level 0, decoded on the CPU (vk_tex_bc_row0: at most cap bytes of texels) and uploaded (tb2d_put): Romance of the Three Kingdoms 8 Remake's
// vertex shader d07ed992f95ff00f fetches two values from slot 3, where the game binds BC7 2D textures (nvn format 0x4d), and a GPU image to buffer copy cannot read blocks as texels.
// sw: where not NULL, the decoded texels (of format in: the decoder's, RGBA8 sRGB for an sRGB view's bytes) mapped by it into their four-component format (vk_swz_texels: an sRGB
// view's as linear halves), the content of key. The same game reads a 4096x2048 BC3 texture through a BC3 sRGB view (0x48 over 0x44) there: the sampler would return linear values
static int tb2d_bc_fill(struct vk_tb2d *c, const tex_t *t, const vkimg_t *im, VkFormat in, const int *sw, uint64_t key, size_t cap, uint32_t *ntex, const char **why) {
    uint8_t *row = malloc(TB2D_BYTES); VkFormat vkf; unsigned bpt; uint32_t n = 0;
    if (!row) { *why = "out of memory"; return 0; }
    if (!vk_tex_bc_row0(&t->d, t->mem, t->L.size, row, cap < TB2D_BYTES ? cap : TB2D_BYTES, &n, &vkf, &bpt, why)) { free(row); return 0; }
    if (sw) {
        VkFormat of; unsigned ob; uint8_t *m = vk_swz_fmt(in, &of, &ob) ? malloc((size_t)n * ob) : NULL;
        if (!m || !vk_swz_texels(in, sw, row, n, m)) { free(m); free(row); *why = "its decoded texels cannot be mapped (out of memory, or a format the CPU does not map)"; return 0; }
        tb2d_put(c, im, m, n, ob, key); free(m);
    } else tb2d_put(c, im, row, n, bpt, 0);
    free(row);
    g_tb2d_bc_rows++; *ntex = n;
    return 1;
}
// A colour texture's row 0 of level 0 with its channel mapping sw applied, read on the CPU from its guest storage in format vk of bpb bytes (vk_tex_swz_row0) and uploaded (tb2d_put)
static int tb2d_swz_fill(struct vk_tb2d *c, const tex_t *t, const vkimg_t *im, VkFormat vk, unsigned bpb, const int sw[4], uint64_t key, uint32_t *ntex, const char **why) {
    uint8_t *row = malloc(TB2D_BYTES); VkFormat vkf; unsigned bpt; uint32_t n = 0;
    if (!row) { *why = "out of memory"; return 0; }
    if (!vk_tex_swz_row0(&t->d, t->mem, t->L.size, vk, bpb, sw, row, TB2D_BYTES, &n, &vkf, &bpt, why)) { free(row); return 0; }
    tb2d_put(c, im, row, n, bpt, key); free(row);
    g_tb2d_swz_rows++; *ntex = n;
    return 1;
}
// A colour texture's row 0 of level 0 with its channel mapping sw applied on the GPU, its image's texels read in format vk (stage_swz: the row as the image holds it, then
// shaders/swzrow.comp), for an image whose content the CPU cannot map from guest storage; same ordering as tb2d_copy (a barrier first; zeros over the whole buffer the first time),
// then the mapped texels over the buffer's start. While im has no content yet (never prepared) the buffer keeps its zeros, and is filled at the next read. 0: the scratch buffer
// or the pipeline could not be had (nothing copied)
static int tb2d_swz_gpu(struct vk_tb2d *c, const vkimg_t *im, VkFormat vk, const int sw[4], uint64_t key) {
    unsigned nc, cbytes; uint32_t one, codes;
    if (!vk_swz_codes(vk, sw, &nc, &cbytes, &one, &codes)) return 0;
    VkCommandBuffer cb = vk_upload_cmd();
    tb2d_rekey(c, im, key);
    vk_img_barrier_all(cb);   // after im's upload or clear in this buffer, and after the earlier submissions' reads of the buffer (and of the scratch buffer)
    if (!c->zeroed) { vkCmdFillBuffer(cb, c->buf, 0, VK_WHOLE_SIZE, 0); c->zeroed = 1; if (im->layout == VK_IMAGE_LAYOUT_GENERAL) vk_img_barrier_all(cb); }   // (the row's copy writes over the fill)
    if (im->layout != VK_IMAGE_LAYOUT_GENERAL) return 1;
    int srgb = vk_swz_srgb(vk); VkDeviceSize off = 0; VkBuffer sb = stage_swz(cb, im, im->w, nc, cbytes, one, codes, srgb, &off);
    if (!sb) return 0;
    VkBufferCopy k = {off, 0, (VkDeviceSize)im->w * 4 * (srgb ? 2 : cbytes)}; vkCmdCopyBuffer(cb, sb, c->buf, 1, &k);
    c->cgen = im->cgen + 1; c->frame = g_tex_frame + 1; c->up = g_up_gen; c->key = key; g_tb2d_copies++; g_tb2d_swz_gpu_rows++;
    return 1;
}
VkBufferView vk_tbuf_view_2d(const tex_t *t, const view_t *vw, int as_float, int *cls, const char **why) {   // (gfx_vk.h)
    *cls = 0; *why = NULL; vk_tb2d_how = TB2D_GPU; vk_tb2d_vkfmt = 0; vk_tb2d_texels = 0; memset(vk_tb2d_sw, 0, sizeof vk_tb2d_sw);
    static const char *const kind = "multisampled, or of a target with no row 0 to read", *form = "its format is not an uncompressed colour or depth format of its image's texel size";
    static const char *const swzd = "its channels are swizzled (a texel buffer view has no channel mapping)";
    if (!vk_sub_open()) { *why = "outside a submission"; return VK_NULL_HANDLE; }
    // what the registration says first: a texture the copy cannot take gets no image made or uploaded for this binding (vk_tex)
    if (!vk_tex_row_kind(&t->d)) { *why = kind; return VK_NULL_HANDLE; }
    const vkfmt_t *f = vk_fmt(vw && vw->set_format ? vw->format : t->d.format), *tf = vk_fmt(t->d.format);
    if (!f || !tf) { *why = form; return VK_NULL_HANDLE; }
    // a block-compressed texture (or one the device decodes on the CPU): its row 0 of level 0 is decoded on the CPU into texels in the decoder's format (vk_tex_bc_row0)
    int bc = tf->compressed || tf->dec, dep = !bc && tf->depth; VkFormat bcvf = VK_FORMAT_UNDEFINED; unsigned bcbpt = 0;
    if (bc) { if (!(f->compressed || f->dec) || !vk_tex_bc_row_check(&t->d, &bcvf, &bcbpt, why)) { if (!*why) *why = form; return VK_NULL_HANDLE; }
              // the view decides how the decoded bytes read: an sRGB BC view's as sRGB (its sampler returns linear values), a UNORM one's as UNORM, whatever the texture's own format
              int vn = vw && vw->set_format ? vw->format : t->d.format, vsrgb = vn == 0x45 || vn == 0x46 || vn == 0x47 || vn == 0x48 || vn == 0x4e;
              if (vsrgb && bcvf == VK_FORMAT_R8G8B8A8_UNORM) bcvf = VK_FORMAT_R8G8B8A8_SRGB; else if (!vsrgb && bcvf == VK_FORMAT_R8G8B8A8_SRGB) bcvf = VK_FORMAT_R8G8B8A8_UNORM; }
    else if (dep) {   // a depth texture: its depth, unless the texture or its view reads the stencil of a combined one
        if (!f->depth) { *why = form; return VK_NULL_HANDLE; }
        if (t->stencil || (vw && vw->set_dsmode && vw->dsmode == 1)) { *why = "it is read through its stencil (a texel buffer row holds a depth texture's depth)"; return VK_NULL_HANDLE; }
    } else if (tf->stencil) { *why = "a stencil texture (a texel buffer row holds a depth texture's depth)"; return VK_NULL_HANDLE; }
    else if (f->compressed || f->dec || f->depth || f->stencil || f->bpb != tf->bpb || !f->bpb) { *why = form; return VK_NULL_HANDLE; }
    VkComponentMapping sm = sample_swizzle(&f->swz, t, vw, 0); int sw[4] = {(int)sm.r, (int)sm.g, (int)sm.b, (int)sm.a};
    memcpy(vk_tb2d_sw, sw, sizeof sw);
    // a decoded row with a mapping, or of sRGB bytes: mapped on the CPU after the decode (vk_swz_texels) into its four-component format, sRGB bytes as linear halves (RGBA16F)
    int bcmap = bc && (!swz_plain_in(sm, bcvf) || vk_swz_srgb(bcvf)); VkFormat bmvf = VK_FORMAT_UNDEFINED; unsigned bmbpt = 0;
    if (bcmap && !vk_swz_fmt(bcvf, &bmvf, &bmbpt)) { *why = swzd; return VK_NULL_HANDLE; }
    // a mapping a colour texture's view cannot apply: its row read and mapped on the CPU from its guest storage (above) where that is its content, else mapped on the GPU from its
    // image (tb2d_swz_gpu); either in the formats vk_swz_fmt maps
    VkFormat dvf = VK_FORMAT_UNDEFINED, swvf = VK_FORMAT_UNDEFINED; unsigned dbytes = 0, swbpt = 0; int dconv = 0;
    int swz = !bc && (!swz_plain_in(sm, dep ? VK_FORMAT_R32_SFLOAT : f->vk) || vk_swz_srgb(f->vk));   // (a depth row is read through a one-component view; an sRGB one is mapped into linear values)
    if (swz && dep) { *why = "its channels are swizzled (a texel buffer view has no channel mapping) and its depth is only on the GPU"; return VK_NULL_HANDLE; }
    if (swz && !vk_swz_fmt(f->vk, &swvf, &swbpt)) { *why = "its channels are swizzled (a texel buffer view has no channel mapping) and its format is not one whose channels the CPU maps"; return VK_NULL_HANDLE; }
    // on the CPU where it reads the storage (not linear or sparse), while the GPU has not written the image (below)
    int swz_cpu = swz && t->mem && !sparse_tex(t) && !(t->d.flags & (NVN_TEXTURE_FLAGS_LINEAR | NVN_TEXTURE_FLAGS_LINEAR_RENDER_TARGET | NVN_TEXTURE_FLAGS_SPARSE));
    if (bc && (!t->mem || sparse_tex(t))) { *why = "its storage is none the CPU reads (no memory, or a sparse pool's)"; return VK_NULL_HANDLE; }
    vkimg_t *im = vk_tex(t);
    if (!im) { *why = "the texture has no image"; return VK_NULL_HANDLE; }
    if (im->novl) alias_check(im);
    if ((im->vtype != VK_IMAGE_VIEW_TYPE_1D && im->vtype != VK_IMAGE_VIEW_TYPE_1D_ARRAY && im->vtype != VK_IMAGE_VIEW_TYPE_2D && im->vtype != VK_IMAGE_VIEW_TYPE_2D_ARRAY &&
         im->vtype != VK_IMAGE_VIEW_TYPE_3D && im->vtype != VK_IMAGE_VIEW_TYPE_CUBE && im->vtype != VK_IMAGE_VIEW_TYPE_CUBE_ARRAY) || im->samples > 1) { *why = kind; return VK_NULL_HANDLE; }
    if (dep ? !(im->aspect & VK_IMAGE_ASPECT_DEPTH_BIT) : im->aspect != VK_IMAGE_ASPECT_COLOR_BIT) { *why = form; return VK_NULL_HANDLE; }
    if (swz && im->gpu_w) swz_cpu = 0;   // (the GPU writes it: its guest storage is not its content, its image is)
    if (!bc && !swz_cpu && !(im->usage & VK_IMAGE_USAGE_TRANSFER_SRC_BIT)) { *why = "its image cannot be copied from"; return VK_NULL_HANDLE; }
    const vkfmt_t *imf = vk_fmt(im->nvn_format);   // (the image's own: the row is copied in its texel layout)
    if (!bc && !dep && (!imf || imf->compressed || imf->dec || imf->bpb != f->bpb)) { *why = form; return VK_NULL_HANDLE; }
    if (dep && !vk_depth_float_fmt(im->fmt, &dvf, &dbytes, &dconv)) { *why = form; return VK_NULL_HANDLE; }
    if (im->tb2d_no) { *why = tb2d_why[im->tb2d_no]; return VK_NULL_HANDLE; }
    if (swz && !swz_cpu && !swz_init()) { im->tb2d_no = 5; *why = tb2d_why[5]; return VK_NULL_HANDLE; }
    int fl = !bc && !dep && as_float && tbuf_float_on() && tbuf_float_fmt(f);   // (tbuf_vkfmt's rule, for the view's format)
    VkFormat vf = bc ? (bcmap ? bmvf : bcvf) : dep ? dvf : swz ? (fl ? tbuf_float_twin(swvf) : swvf) : fl ? tbuf_float_twin(f->vk) : f->vk;
    unsigned vbpb = bc ? (bcmap ? bmbpt : bcbpt) : dep ? dbytes : swz ? swbpt : f->bpb;   // the view's texel size
    if (!bc && (uint64_t)im->w * vbpb > TB2D_BYTES) { if (!swz && !im->tb2d) im->tb2d_no = 1; *why = tb2d_why[1]; return VK_NULL_HANDLE; }   // (a BC row is capped at what the buffer holds)
    uint64_t need = tb2d_size(bc ? (uint64_t)(t->d.width < TB2D_BYTES / vbpb ? t->d.width : TB2D_BYTES / vbpb) * vbpb : (uint64_t)im->w * vbpb);   // (this view's row, and its zero tail)
    if (im->tb2d && im->tb2d->size < need) tb2d_drop(im);   // (made for a narrower texel: made again, larger)
    struct vk_tb2d *c = im->tb2d; int k = 0;
    if (c) while (k < 2 && c->v[k] && c->vf[k] != vf) k++;
    if (!c || k == 2 || !c->v[k]) {   // a view in a format it has none in yet (and the copy itself, the first time)
        if (k == 2) { *why = "its copy has views in two other formats already"; return VK_NULL_HANDLE; }
        VkFormatProperties fp; vkGetPhysicalDeviceFormatProperties(V.pd, vf, &fp);
        if (!(fp.bufferFeatures & VK_FORMAT_FEATURE_UNIFORM_TEXEL_BUFFER_BIT)) { *why = "the device has no texel buffer of its format"; return VK_NULL_HANDLE; }
        if (!c) {
            tb2d_room(need, im);   // (the least recently read copies go beyond the count or the budget)
            if (!(c = tb2d_new(im, need))) { im->tb2d_no = 2; *why = tb2d_why[2]; return VK_NULL_HANDLE; }
            g_tb2d_made++;
        }
        uint64_t n = c->size / vbpb; if (n > V.props.limits.maxTexelBufferElements) n = V.props.limits.maxTexelBufferElements;   // (65536 at least: never here)
        VkBufferViewCreateInfo ci = {VK_STRUCTURE_TYPE_BUFFER_VIEW_CREATE_INFO, NULL, 0, c->buf, vf, 0, n * vbpb};
        if (vkCreateBufferView(V.dev, &ci, NULL, &c->v[k])) { c->v[k] = VK_NULL_HANDLE; *why = "its texel buffer view could not be made"; return VK_NULL_HANDLE; }
        c->vf[k] = vf;
    }
    vk_tb2d_vkfmt = (int)vf;
    if (bc) {   // decoded again when the image's content changed (its cgen: a CPU fill of its storage), as tb2d_copy's rule; a block-compressed image is never written by the GPU
        uint32_t nt = 0, cap = TB2D_BYTES / vbpb;   // (texels: the view's row of them fits the buffer)
        uint64_t key = bcmap ? 1 | (uint64_t)(sw[0] & 7) << 1 | (uint64_t)(sw[1] & 7) << 4 | (uint64_t)(sw[2] & 7) << 7 | (uint64_t)(sw[3] & 7) << 10 | (uint64_t)(uint32_t)bcvf << 16 : 0;
        if ((c->key != key || c->cgen != im->cgen + 1) && !tb2d_bc_fill(c, t, im, bcvf, bcmap ? sw : NULL, key, (size_t)cap * bcbpt, &nt, why)) { im->tb2d_no = 3; return VK_NULL_HANDLE; }
        vk_tb2d_how = TB2D_BC; vk_tb2d_texels = nt ? nt : (uint32_t)(t->d.width < cap ? t->d.width : cap);
        g_tb2d_binds++; c->used = ++g_tb2d_tick; *cls = 0;   // (decoded texels are float / unorm)
        return c->v[k];
    }
    if (swz) {   // one mapping's content (key), the same from the CPU or the GPU
        uint64_t key = 1 | (uint64_t)(sw[0] & 7) << 1 | (uint64_t)(sw[1] & 7) << 4 | (uint64_t)(sw[2] & 7) << 7 | (uint64_t)(sw[3] & 7) << 10 | (uint64_t)(uint32_t)f->vk << 16;
        uint32_t nt = 0;
        if (swz_cpu) {   // read and mapped again when the image's content changed (cgen), or the copy holds another kind of content: the GPU does not write this image (above)
            if ((c->key != key || c->cgen != im->cgen + 1) && !tb2d_swz_fill(c, t, im, f->vk, f->bpb, sw, key, &nt, why)) { im->tb2d_no = 4; return VK_NULL_HANDLE; }
            vk_tb2d_how = TB2D_SWZ; vk_tb2d_texels = nt ? nt : (uint32_t)(t->d.width < TB2D_BYTES / swbpt ? t->d.width : TB2D_BYTES / swbpt);
        } else {   // mapped on the GPU again as a GPU copy is copied: after a CPU-side fill (cgen), once a present while the GPU writes it, and over another kind of content
            if ((c->key != key || c->cgen != im->cgen + 1 || (im->gpu_w && c->frame != g_tex_frame + 1)) && !tb2d_swz_gpu(c, im, f->vk, sw, key)) {
                *why = "its channels are swizzled and its row could not be staged for the mapping on the GPU (no scratch buffer for it)"; return VK_NULL_HANDLE; }   // (tried again at the next read)
            vk_tb2d_how = TB2D_SWZ_GPU; vk_tb2d_texels = im->w;
        }
        g_tb2d_binds++; c->used = ++g_tb2d_tick; *cls = fl || !f->is_int ? 0 : f->is_sint ? 2 : 1;
        return c->v[k];
    }
    if ((c->key || c->cgen != im->cgen + 1 || (im->gpu_w && c->frame != g_tex_frame + 1)) && !tb2d_copy(c, im, dep && dconv)) {
        *why = "its depth could not be made floats (no scratch buffer for it)"; return VK_NULL_HANDLE; }   // (tried again at the next read)
    vk_tb2d_how = dep ? TB2D_DEPTH : TB2D_GPU; vk_tb2d_texels = im->w;
    g_tb2d_binds++; c->used = ++g_tb2d_tick; *cls = dep || fl || !f->is_int ? 0 : f->is_sint ? 2 : 1;   // (a depth row is floats)
    return c->v[k];
}
// A depth / stencil image read back by the CPU (mtl_read_texels) is copied aspect by aspect: a buffer copy of the depth aspect holds 2 bytes a texel (D16) or 4 (D32F; D24
// in the low 24 bits of 4) and one of the stencil aspect 1, tightly packed, whatever the combined texel's size. The guest's texels (bpb bytes each) are rebuilt from them:
// DEPTH32F_STENCIL8 the float, then the stencil byte, then 3 zero bytes (Maxwell's ZF32_X24S8); DEPTH24_STENCIL8 the depth's low 24 bits with the stencil in the top byte
// (the depth where the copy puts it, as before); STENCIL8 the stencil alone (also where it is kept in a combined image); DEPTH24 kept as D32F (a device without X8_D24
// attachments) back to 24-bit unorm; DEPTH16 and DEPTH32F as copied. Before, the depth aspect alone was copied at the guest's pitch: DEPTH32F_STENCIL8's 8-byte rows over
// 4-byte texels misread every row after the first (the rest stale scratch bytes), and STENCIL8 in a combined image read depth
static void ds_texels(int nvn_format, VkFormat host, const uint8_t *dep, const uint8_t *sten, size_t n, uint8_t *out) {
    for (size_t i = 0; i < n; i++) {
        uint32_t d = 0; if (dep) memcpy(&d, dep + (host == VK_FORMAT_D16_UNORM ? 2 : 4) * i, host == VK_FORMAT_D16_UNORM ? 2 : 4);
        uint8_t st = sten ? sten[i] : 0;
        switch (nvn_format) {
        case 0x31: out[i] = st; break;   // STENCIL8
        case 0x32: memcpy(out + 2 * i, &d, 2); break;   // DEPTH16
        case 0x33: if (host == VK_FORMAT_D32_SFLOAT) { float x; memcpy(&x, &d, 4); d = x <= 0 || x != x ? 0 : x >= 1 ? 0xffffffu : (uint32_t)(x * 16777215.0f + 0.5f); }   // DEPTH24
                   d &= 0xffffffu; memcpy(out + 4 * i, &d, 4); break;
        case 0x35: d = (d & 0xffffffu) | (uint32_t)st << 24; memcpy(out + 4 * i, &d, 4); break;   // DEPTH24_STENCIL8
        case 0x36: memcpy(out + 8 * i, &d, 4); out[8 * i + 4] = st; memset(out + 8 * i + 5, 0, 3); break;   // DEPTH32F_STENCIL8
        default: memcpy(out + 4 * i, &d, 4); break;   // DEPTH32F
        }
    }
}
// CPU readback of texels (ReadTexels): the image copied to scratch memory by a submission of its own, waited for
void mtl_read_texels(const tex_t *t, unsigned level, unsigned layer0, const NVNcopyRegion *r, uint8_t *dst, size_t row, size_t img) {
    void mtl_sub_begin(void); uint64_t mtl_sub_commit(void); int mtl_wait(uint64_t, uint64_t);
    mtl_sub_begin();
    vkimg_t *im = vk_tex(t); const vkfmt_t *f = vk_fmt(t->d.format);
    size_t depth = r->depth ? r->depth : 1;
    if (!im || !f) { mtl_sub_commit(); for (size_t z = 0; z < depth; z++) for (int y = 0; y < r->height; y++) memset(dst + z * img + (size_t)y * row, 0, row); return; }
    if (f->dec) { VKRED_ONCE(17, "ReadTexels of a BC texture decoded on the CPU: zeros returned"); mtl_sub_commit(); for (size_t z = 0; z < depth; z++) for (int y = 0; y < (r->height + 3) / 4; y++) memset(dst + z * img + (size_t)y * row, 0, row); return; }
    unsigned bw = f->bw ? f->bw : 1, bh = f->bh ? f->bh : 1;
    size_t pitch = (size_t)((r->width + bw - 1) / bw) * f->bpb, rows = (r->height + bh - 1) / bh;
    int is3d = im->d > 1;
    if (!(im->aspect & VK_IMAGE_ASPECT_COLOR_BIT)) {   // depth / stencil: each aspect copied apart, then the guest's texels (ds_texels above)
        size_t n = (size_t)r->width * rows * depth, db = im->fmt == VK_FORMAT_D16_UNORM ? 2 : 4;
        int want_d = (im->aspect & VK_IMAGE_ASPECT_DEPTH_BIT) && t->d.format != 0x31, want_s = (im->aspect & VK_IMAGE_ASPECT_STENCIL_BIT) && (t->d.format == 0x31 || t->d.format == 0x35 || t->d.format == 0x36);
        VkBuffer db_b = VK_NULL_HANDLE, sb_b = VK_NULL_HANDLE; VkDeviceSize db_o = 0, sb_o = 0; uint8_t *dp = NULL, *sp = NULL;
        if (want_d) dp = vk_scratch(n * db, 16, &db_b, &db_o);
        if (want_s) sp = vk_scratch(n, 16, &sb_b, &sb_o);
        VkCommandBuffer cb = vk_cmd(); vk_tex_prepare(cb, im); vk_img_barrier_all(cb);
        for (int a = 0; a < 2; a++) { if (!(a ? sp : dp)) continue;
            VkBufferImageCopy c = {a ? sb_o : db_o, 0, 0, {a ? VK_IMAGE_ASPECT_STENCIL_BIT : VK_IMAGE_ASPECT_DEPTH_BIT, level, is3d ? 0 : layer0 + (uint32_t)r->zoffset, is3d ? 1 : (uint32_t)depth},
                                   {r->xoffset, r->yoffset, is3d ? r->zoffset : 0}, {(uint32_t)r->width, (uint32_t)r->height, is3d ? (uint32_t)depth : 1}};
            vkCmdCopyImageToBuffer(cb, im->img, VK_IMAGE_LAYOUT_GENERAL, a ? sb_b : db_b, 1, &c); }
        mtl_wait(mtl_sub_commit(), ~0ull);
        uint8_t *line = malloc(pitch); if (!line) { for (size_t z = 0; z < depth; z++) for (size_t y = 0; y < rows; y++) memset(dst + z * img + y * row, 0, row); return; }
        for (size_t z = 0; z < depth; z++) for (size_t y = 0; y < rows; y++) { size_t k = (z * rows + y) * (size_t)r->width;
            ds_texels(t->d.format, im->fmt, dp ? dp + k * db : NULL, sp ? sp + k : NULL, (size_t)r->width, line); memcpy(dst + z * img + y * row, line, pitch < row ? pitch : row); }
        free(line); return;
    }
    VkBuffer sb; VkDeviceSize so; uint8_t *p = vk_scratch(pitch * rows * depth, 16, &sb, &so);
    VkCommandBuffer cb = vk_cmd(); vk_tex_prepare(cb, im); vk_img_barrier_all(cb);
    VkBufferImageCopy c = {so, 0, 0, {VK_IMAGE_ASPECT_COLOR_BIT, level, is3d ? 0 : layer0 + (uint32_t)r->zoffset, is3d ? 1 : (uint32_t)depth},
                           {r->xoffset, r->yoffset, is3d ? r->zoffset : 0}, {(uint32_t)r->width, (uint32_t)r->height, is3d ? (uint32_t)depth : 1}};
    vkCmdCopyImageToBuffer(cb, im->img, VK_IMAGE_LAYOUT_GENERAL, sb, 1, &c);
    mtl_wait(mtl_sub_commit(), ~0ull);
    for (size_t z = 0; z < depth; z++) for (size_t y = 0; y < rows; y++) memcpy(dst + z * img + y * row, p + (z * rows + y) * pitch, pitch < row ? pitch : row);
}
