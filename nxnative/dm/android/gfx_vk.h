// Android port: the Vulkan backend behind the replay interface of nvn_mtl.h (what nvn_mtl.m implements on Metal).
// Files: gfx_vk_core.c (device, memory pools, submissions, completion), gfx_vk_tex.c (formats, textures, samplers, registration tables),
// gfx_vk_shader.c (shader bundle, modules, layouts), gfx_vk_exec.c (command replay: passes, pipelines, descriptors, draws, copies; one file a section, gfx_vk_exec_<section>.inc), gfx_vk_present.c (window, swapchain),
// gfx_vk_quirks.c (the GPU driver and its quirk table).
// Version 1 is correct-first: whole-pipeline barriers between passes, full pipelines with a small dynamic state set, descriptor sets per draw.
#pragma once
#define VK_NO_PROTOTYPES
#define VK_USE_PLATFORM_ANDROID_KHR
#include <android/hardware_buffer.h>
#include <android/native_window.h>
#include <vulkan/vulkan.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include "dm.h"
#include "nvn_obj.h"
#include "nvn_mtl.h"

#define VKLOG(...) LOG("[vk] " __VA_ARGS__)
#define VKRED_ONCE(id, ...) do { static int once_##id; if (!once_##id++) LOG("[RED] [vk] " __VA_ARGS__); } while (0)
#define VKCHK(x) do { VkResult r_ = (x); if (r_ < 0) die("[vk] %s failed: %d", #x, r_); } while (0)

// ---- Vulkan entry points (loaded from libvulkan.so) ----
#define VK_FNS(X) \
    X(vkCreateInstance) X(vkEnumeratePhysicalDevices) X(vkGetPhysicalDeviceProperties) X(vkGetPhysicalDeviceProperties2) X(vkGetPhysicalDeviceFeatures2) \
    X(vkGetPhysicalDeviceMemoryProperties) X(vkGetPhysicalDeviceQueueFamilyProperties) X(vkGetPhysicalDeviceFormatProperties) X(vkGetPhysicalDeviceImageFormatProperties) X(vkCreateDevice) X(vkGetDeviceProcAddr) \
    X(vkEnumerateDeviceExtensionProperties) X(vkGetPhysicalDeviceSurfaceCapabilitiesKHR) X(vkGetPhysicalDeviceSurfaceFormatsKHR) X(vkGetPhysicalDeviceSurfacePresentModesKHR) \
    X(vkCreateAndroidSurfaceKHR) X(vkDestroySurfaceKHR) X(vkGetPhysicalDeviceSurfaceSupportKHR)
#define VK_DEV_FNS(X) \
    X(vkGetDeviceQueue) X(vkCreateBuffer) X(vkDestroyBuffer) X(vkAllocateMemory) X(vkFreeMemory) X(vkBindBufferMemory) X(vkBindImageMemory) X(vkGetBufferMemoryRequirements) \
    X(vkGetImageMemoryRequirements) X(vkCreateImage) X(vkDestroyImage) X(vkCreateImageView) X(vkDestroyImageView) X(vkCreateSampler) X(vkDestroySampler) X(vkMapMemory) X(vkFlushMappedMemoryRanges) X(vkInvalidateMappedMemoryRanges) \
    X(vkCreateCommandPool) X(vkResetCommandPool) X(vkResetCommandBuffer) X(vkAllocateCommandBuffers) X(vkBeginCommandBuffer) X(vkEndCommandBuffer) X(vkQueueSubmit) X(vkQueueWaitIdle) X(vkDeviceWaitIdle) \
    X(vkCreateSemaphore) X(vkWaitSemaphores) X(vkGetSemaphoreCounterValue) X(vkCreateFence) X(vkWaitForFences) X(vkResetFences) X(vkDestroyFence) \
    X(vkCmdPipelineBarrier) X(vkCmdCopyBuffer) X(vkCmdCopyBufferToImage) X(vkCmdCopyImageToBuffer) X(vkCmdCopyImage) X(vkCmdBlitImage) X(vkCmdFillBuffer) X(vkCmdUpdateBuffer) \
    X(vkCmdClearColorImage) X(vkCmdClearDepthStencilImage) X(vkCmdClearAttachments) X(vkCmdResolveImage) \
    X(vkCreateRenderPass) X(vkCreateRenderPass2) X(vkDestroyRenderPass) X(vkCreateFramebuffer) X(vkDestroyFramebuffer) X(vkCmdBeginRenderPass) X(vkCmdEndRenderPass) X(vkCmdBeginRendering) X(vkCmdEndRendering) X(vkCmdBindPipeline) X(vkCmdBindDescriptorSets) X(vkCmdBindVertexBuffers) X(vkCmdBindIndexBuffer) \
    X(vkCmdSetViewport) X(vkCmdSetScissor) X(vkCmdSetBlendConstants) X(vkCmdSetStencilReference) X(vkCmdSetStencilCompareMask) X(vkCmdSetStencilWriteMask) \
    X(vkCmdSetDepthBias) X(vkCmdSetLineWidth) X(vkCmdDraw) X(vkCmdPushConstants) X(vkCmdDrawIndexed) X(vkCmdDrawIndirect) X(vkCmdDrawIndexedIndirect) X(vkCmdDispatch) X(vkCmdDispatchIndirect) \
    X(vkCreateShaderModule) X(vkDestroyShaderModule) X(vkCreateDescriptorSetLayout) X(vkCreatePipelineLayout) X(vkCreateGraphicsPipelines) X(vkDestroyPipeline) X(vkCreateComputePipelines) X(vkCreatePipelineCache) X(vkDestroyPipelineCache) \
    X(vkGetPipelineCacheData) X(vkCreateDescriptorPool) X(vkResetDescriptorPool) X(vkAllocateDescriptorSets) X(vkUpdateDescriptorSets) \
    X(vkCreateBufferView) X(vkDestroyBufferView) X(vkGetAndroidHardwareBufferPropertiesANDROID) \
    X(vkCreateQueryPool) X(vkCmdResetQueryPool) X(vkCmdWriteTimestamp) X(vkGetQueryPoolResults) X(vkCmdBeginQuery) X(vkCmdEndQuery) X(vkResetQueryPool) \
    X(vkCreateSwapchainKHR) X(vkDestroySwapchainKHR) X(vkGetSwapchainImagesKHR) X(vkAcquireNextImageKHR) X(vkQueuePresentKHR) \
    X(vkCmdBindTransformFeedbackBuffersEXT) X(vkCmdBeginTransformFeedbackEXT) X(vkCmdEndTransformFeedbackEXT) X(vkCmdDrawIndirectByteCountEXT) X(vkCmdDrawIndirectCount) X(vkCmdDrawIndexedIndirectCount) \
    X(vkGetRefreshCycleDurationGOOGLE) X(vkGetPastPresentationTimingGOOGLE) \
    X(vkCmdSetCullMode) X(vkCmdSetFrontFace) X(vkCmdSetDepthTestEnable) X(vkCmdSetDepthWriteEnable) X(vkCmdSetDepthCompareOp) X(vkCmdSetStencilTestEnable) X(vkCmdSetStencilOp) \
    X(vkCmdSetDepthBiasEnable) X(vkCmdSetDepthClampEnableEXT) X(vkCmdSetPolygonModeEXT) X(vkCmdSetDepthClipNegativeOneToOneEXT)
#define VK_DECL(f) extern PFN_##f f;
VK_FNS(VK_DECL) VK_DEV_FNS(VK_DECL)

// ---- device ----
typedef struct {
    VkInstance inst; VkPhysicalDevice pd; VkDevice dev; VkQueue q; uint32_t qf;
    VkPhysicalDeviceProperties props; VkPhysicalDeviceMemoryProperties mem;
    VkPipelineCache pcache;
    int has_bc, has_astc, has_gs, has_gs_pointsize, has_depth_clip_ctl, has_custom_border, has_robust2, has_xfb, has_imageless, has_dtiming, has_dynrender, has_timeline, has_draw_count;
    // DM_VK_GPL (vk_init; gfx_vk_exec.c gpl_*): pipelines from VK_EXT_graphics_pipeline_library parts, fast-linked at a draw (no draw left out, no driver compile of a whole pipeline
    // on the replay thread); gpl_eds3: the VK_EXT_extended_dynamic_state3 states its pre-rasterization parts leave dynamic (1 depth clamp, 2 polygon mode, 4 depth clip -1..1), the
    // others go into their key; gpl_interp: graphicsPipelineLibraryIndependentInterpolationDecoration
    int gpl, gpl_eds3, gpl_interp;
    int has_nu_img;   // shaderSampledImageArrayNonUniformIndexing (Vulkan 1.2): run-time indexed texture arrays are decorated NonUniform (vk_spv_nonuniform.h)
    int has_oq_precise, has_hqr;   // occlusionQueryPrecise; hostQueryReset with vkResetQueryPool loaded (gfx_vk_core.c occlusion queries)
    int has_fault;   // VK_EXT_device_fault enabled: the driver's own report of a device lost (gfx_vk_core.c vk_device_lost)
    int has_divisor;       // vertexAttributeInstanceRateDivisor (VK_EXT_vertex_attribute_divisor or the KHR one): streams stepping per N instances (build_pipeline)
    float max_aniso;
    // subgroups (vk_init): VkPhysicalDeviceSubgroupProperties' size, stages, operations and quadOperationsInAllStages; VkPhysicalDeviceSubgroupSizeControlProperties'
    // range and maxComputeWorkgroupSubgroups; DM_VK_SUBGROUP_PIN's required size (sg_pin) and the stages it is given to (vk_sg_pin)
    uint32_t sg_size, sg_stages, sg_ops, sg_quad_all, sg_min, sg_max, sg_maxwgs, sg_pin_stages; VkPipelineShaderStageRequiredSubgroupSizeCreateInfo sg_pin;
    VkDeviceSize tbuf_align_uniform, tbuf_align_storage;
    int tbuf_single_uniform, tbuf_single_storage;
} vkdev_t;
extern vkdev_t V;
extern char g_vk_driver[32];   // the driver in use for the frame rate counter's driver row: "TURNIP 27.0.0", "QCOM 512.676.53" (set at init, gfx_vk_core.c)
const void *vk_sg_pin(VkShaderStageFlagBits stage, const uint32_t *local);   // DM_VK_SUBGROUP_PIN: a game pipeline stage's pNext, NULL when the driver picks its size (local: a compute shader's workgroup size)
// gfx_vk_subgroup.c (no Vulkan): the module as subgroups of one invocation when it uses a subgroup class not in ops (its stage's; 0 when the device has none there).
// NULL when there is nothing the stage lacks (why empty) or it uses something not covered (why names it); the module then stays as it is
uint32_t *spv_one_lane(const uint32_t *w, uint32_t nw, uint32_t ops, uint32_t *onw, char *why, size_t nwhy);
// gfx_vk_ubo_comp.c (no Vulkan): uniform buffer loads of a vector component at a run-time index as a load of the vector and OpVectorExtractDynamic
// (DM_VK_UBO_COMPONENT); NULL when there is none
uint32_t *spv_ubo_component(const uint32_t *w, uint32_t nw, uint32_t *onw, uint32_t *nsites);
uint32_t *spv_gs_split(const uint32_t *w, uint32_t nw, int mode, uint32_t *onw, char *why, size_t nwhy);
uint32_t vk_mem_type(uint32_t bits, VkMemoryPropertyFlags want, VkMemoryPropertyFlags avoid);
void vk_init(void);   // once, from mtl_init or the first use

// ---- memory pools (gfx_vk_core.c): the guest's pool memory is GPU memory (AHardwareBuffer mapped over it) ----
typedef struct { uint64_t lo, hi; VkBuffer buf; VkDeviceMemory mem; void *ahb; int zero_copy, noncoherent; uint8_t *shadow, *baseline; uint64_t serial, base, end; int flags, synced, baseline_complete; uint64_t stamp, stamp0; const void *span; uint64_t boff; void *slab; uint32_t slot; int used, lazy; uint32_t lazy_n; uint64_t lazy_at, left; int has_inner; } vkpool_t;   // used: vk_pool_of has found it (DM_VK_MEMLOG); lazy: 1, no buffer until the GPU first uses it (pool_back), 2, that failed for good; lazy_n, lazy_at: failed tries, no try before (pool_ns); left: a length from lo that covers the pages a failed try left on a buffer it dropped (copied back when the pool is removed, unless a later try covered them); has_inner: another (smaller) pool was made over memory inside it, so an address in it may be that pool's (sticky; pool_find answers it only from the locked search); boff: [lo, hi) is at this offset of buf (a slab slot; 0 otherwise); serial: unique per pool made (caches of views over a pool's buffer key on it); [base, end): the game's pool, of which [lo, hi) is one chunk (ZC_CHUNK); flags: the NVN pool's (vk_pool_set_flags); baseline: last synchronized GPU-copy contents; baseline_complete: refreshed by a full completion merge, consumed by the next sync; synced, stamp, stamp0, span: a copied pool's incremental sync
vkpool_t *vk_pool_of(uint64_t addr, uint64_t len);   // the pool containing [addr, addr+len), NULL if none
vkpool_t *vk_pool_bridge(uint64_t addr, uint64_t len);   // as vk_pool_of, for a range its caller found across chunks of a pool and counts itself (gfx_vk_core.c "Ranges across chunks")
int vk_buf_at(uint64_t addr, uint64_t len, VkBuffer *buf, VkDeviceSize *off);   // GPU buffer + offset of a pool address range
// Pools that could not be made zero-copy keep a GPU copy refreshed before each submission (vk_pools_sync, called from mtl_sub_begin)
void vk_pools_sync(VkCommandBuffer cb);

// ---- submissions (gfx_vk_core.c) ----
typedef struct vksub vksub_t;
VkCommandBuffer vk_cmd(void);          // the current submission's main command buffer (recording)
int vk_readback_ranges(void);
void vk_readback_unknown(void);   // force full cached-pool merge for this submission
const void *nvn_sparse_address_pool(uint64_t addr, uint64_t len);   // sparse virtual pool containing a guest address range, or NULL
uint64_t nvn_sparse_gen(void);   // mapping generation shared by the sparse pools (a remap changes it)
int nvn_sparse_address_translate(uint64_t addr, uint64_t len, uint64_t *physical);   // a contiguous mapped guest range → its physical pool address
uint64_t nvn_sparse_address_copy(uint64_t addr, void *dst, uint64_t len);   // copy sparse guest bytes through the page table; unmapped pages read as zero
int vk_sub_open(void);                 // a submission is being recorded
VkCommandBuffer vk_upload_cmd(void);   // the current submission's upload command buffer (runs before the main one)
void *vk_scratch(VkDeviceSize n, VkDeviceSize align, VkBuffer *buf, VkDeviceSize *off);   // host-visible memory that lives until this submission completes
void vk_defer_free_buffer(VkBuffer b, VkDeviceMemory m);   // destroyed once the GPU has passed the current submission
void vk_defer_free_image(VkImage i, VkDeviceMemory m);
VkDeviceMemory vk_image_memory(const VkMemoryRequirements *req, uint32_t type, VkDeviceSize *off, void **sub);   // NULL on failure; *sub: a slot of a shared block, or NULL (memory of its own)
void vk_defer_free_image_sub(VkImage i, void *sub);
void vk_defer_free_buffer_sub(VkBuffer b, void *sub);   // a buffer bound in a slot of a shared block (vk_image_memory's *sub): destroyed, then its slot freed, once the GPU has passed the current submission
void vk_defer_free_view(VkImageView v);
void vk_defer_free_bview(VkBufferView v);   // a texel buffer view, destroyed when this submission completes
VkDescriptorSet vk_alloc_set(VkDescriptorSetLayout l);    // from this submission's descriptor pools
uint64_t vk_fence_done(void);   // the highest submission fence the GPU has completed
// A device lost (VK_ERROR_DEVICE_LOST) is reported once, with what led to it, and the process stops: the submissions the GPU had not finished, the recent events of
// vk_ev, the driver's fault report (VK_EXT_device_fault) and the crumbs (DM_VK_CRUMBS=1). Any thread that meets one calls it; the others wait for the first
__attribute__((noreturn)) void vk_device_lost(const char *where, int result);
enum { VKEV_LINK, VKEV_TAKEOVER, VKEV_POOL_ADD, VKEV_POOL_DEL, VKEV_XFREE, VKEV_IMG_DROP, VKEV_RECYCLE_FREE, VKEV_EVICT };
void vk_ev(int kind, uint64_t a, uint64_t b, uint64_t c);   // a recent event for vk_device_lost's report (any thread, lock-free)
extern uint32_t g_sub_draws, g_sub_fast_draws, g_sub_links, g_sub_takeovers;   // this submission's draws, those with a linked pipeline, pipelines linked and whole ones that took over (gfx_vk_exec.c; replay thread)

// ---- formats and textures (gfx_vk_tex.c) ----
// dec: a BC format the device lacks, decoded on the CPU (gfx_vk_tex.c bc_decode) into vk, dbpp bytes a texel; bw, bh and bpb stay the guest's blocks
typedef struct { VkFormat vk; VkComponentMapping swz; uint8_t kind; uint8_t depth, stencil, compressed, is_int, is_sint, bw, bh, bpb, dec, dbpp; } vkfmt_t;
const vkfmt_t *vk_fmt(int nvn_format);   // NULL when the format has no Vulkan counterpart on this device
void vk_bc_decode(const vkfmt_t *f, const uint8_t *src, size_t pitch, uint32_t w, uint32_t h, uint32_t z, uint8_t *dst);   // (f->dec) gfx_vk_tex.c bc_decode
typedef struct vkimg vkimg_t;
struct vkimg {
    VkImageUsageFlags usage; VkImageCreateFlags cflags;   // as created (an imageless framebuffer names them)
    VkImage img; VkDeviceMemory mem; void *sub; VkFormat fmt; VkImageViewType vtype; VkImageAspectFlags aspect;
    uint32_t w, h, d, layers, levels, samples; int target, nvn_format;
    VkImageLayout layout;           // version 1 keeps every image in GENERAL after its first use
    uint8_t family_formats, family_closed;   // logical family members already shared; packaged metadata prevents adding new formats
    int packaged;                   // filled from guest memory (deswizzled upload), re-uploaded when its pages change
    uint64_t pkg_stamp; const void *pkg_span; uint64_t pkg_seen;
    uint64_t pkg_hash;              // hash of the guest bytes it was last uploaded from: pages written around it with its own bytes unchanged keep what the GPU wrote (gfx_vk_tex.c vk_tex)
    const uint8_t *pkg_mem; size_t pkg_len; uint64_t pkg_used; int pkg_released;   // its storage, the present it was last drawn at, protection given up (vk_tex_sweep)
    uint64_t pkg_vgen; int pkg_sparse;   // a texture of a sparse virtual pool (read through its page table, nvn_sparse_copy): the mapping generation at its upload
    uint64_t used;                  // the present it was last looked up at (vk_tex: evict_overlaps)
    int looked;                     // looked up inside a submission once (vk_tex: its first use, when its content is decided; a lookup outside one records nothing)
    uint64_t img_look;              // a texture of the IMAGE first-use path (gfx_vk_tex.c cpu_image_first_use): the present + 1 its storage was last looked at (cpu_content_ask), 0 never
    uint64_t rt_last, rt_frames;     // as an attachment: 1 + the present it was last drawn in, and in how many presents in a row up to it (gfx_vk_exec.c async_pipe)
    int rt_left_out;                 // 1: draws into it while young went to the background threads (DM_VK_SYNC_PIPE_MS); 2: drawn in 3 presents in a row since (logged)
    uint64_t fdz_frame;             // depth images: 1 + the present at which a fragment shader that replaces depth last wrote it (gfx_vk_exec.c fdz)
    int gpu_w;                      // the GPU wrote it: an attachment, a storage image, a copy or clear destination (gfx_vk_exec.c); lin_copy keeps that until the CPU writes its storage
    uint64_t lin_stamp; const void *lin_span; const uint8_t *lin_mem; size_t lin_len;   // lin_copy: the storage watched since the GPU wrote it
    uint64_t hf_gen, hf_seen, hf_serial;   // host movie frames (gfx_vk_tex.c): the frame it holds, the host frame sequence its texture last looked at, and for which texture serial
    uint64_t lin_gen;               // linear textures: the upload command buffer (g_up_gen) that last copied it from its pool (vk_tex: lin_copy)
    uint64_t depth_sub;   // the submission (gfx_vk_exec.c g_set_epoch) whose passes last used it as their depth attachment
    uint64_t depth_cut;   // and the command buffer within it (gfx_vk_exec.c g_cuts)
    int fixed_fmt;   // created with a format list (DM_VK_UBWC): views only in its format or its sRGB twin
    VkFormat fmt2;   // with fixed_fmt: the other format of its list (its sRGB twin), VK_FORMAT_UNDEFINED when the list is its format alone
    VkFormat fmt_cls[2];   // with fixed_fmt, an image flag and an uncompressed colour format: the uint and the sint format of its texel size, in its list (storage views: vk_tex_view_as)
    VkImageView full;              // a view of the whole image as created
    VkBufferView tbuf;              // buffer textures: a texel buffer view of the pool
    uint64_t last_use;              // submission fence of the last use
    vkimg_t *bc_draw;               // a block-compressed image drawn into through an uncompressed view: the image in that format, its size in blocks, that the passes
                                    // draw into in its place (gfx_vk_tex.c vk_tex_view_as), copied into it at each pass's end (gfx_vk_exec.c bc_draw_back)
    vkimg_t *bc_of;                 // such a stand-in: the block-compressed image it is drawn for
    uint32_t bc_lv, bc_ly, bc_nly;  // and the level and the layers (depth slices) of its last attachment view
    int bc_tried;                   // a block-compressed image: a stand-in was tried for it (one attempt: one log line, no image made at every pass)
    uint64_t pool; int64_t off, size; int flags;   // its storage (pool, offset, layout size) and NVN texture flags: images over the same memory find each other
    uint64_t key[8];                  // an image with a storage key: that key's bytes as put into g_by_key (gfx_vk_tex.c akey, 64 bytes), so one found through ovl can be deleted there (evict_rt_variants)
    struct vkimg *ovl[8]; int novl;   // the other images over some of the same memory (a texture of another description over it: on the Switch it sees these texels)
    uint64_t wseq, rseen;             // when it was last rendered to (gfx_vk_tex.c g_wseq); the newest overlapping write already reported
    uint64_t vk_bytes;                // its memory as the driver sized it (gfx_vk_tex.c vk_tex_mem: the [mem] line)
    uint64_t cp_bytes;                // the memory of the copies it is read through (as3d, shp, tb2d below), as the driver sized it: added to and taken from atomically as they come and go
                                      // (gfx_vk_tex.c cp_bytes), so vk_tex_mem and the histogram read a number under g_img_mu while the replay thread makes or evicts copies without it
    uint64_t cgen;                    // its content's generation: one more at each fill recorded on the CPU's side (an upload, a linear copy, a movie frame, the first-use clear; gfx_vk_tex.c)
    vkimg_t *as3d;                    // a 1D, 2D or cube image (or an array of them) a shader declares a 3D image over: its copy, one layer of it as a 3D image of depth 1 (gfx_vk_tex.c "3D reads of 2D textures"; a depth image's in a colour format of its depth), freed with it
    uint64_t as3d_cgen, as3d_frame, as3d_up;   // such a copy: its image's cgen + 1, the present + 1 and the upload command buffer (g_up_gen) at its last copy into it (0: never copied)
    uint32_t as3d_layer, as3d_base, as3d_down;   // and the layer of its image it holds, the first of its image's levels (a texture larger than the device's 3D images or the cap: from the first level one holds,
                                      // as3d_new; 0 all), and how many times that level was halved on the CPU where none fits (as3d_down_fill; 0 none: copied by the GPU or decoded)
    int as3d_no;                      // why the image has no such copy (gfx_vk_tex.c as3d_why), 0 none refused
    vkimg_t *shp[5];                  // an image a sampled binding of another kind reads where Vulkan has no view of it (a 2D one over a 3D or 1D image, a 1D one over a 2D, 3D or cube one, a cube one over a
                                      // square 2D one): its copy in each shape it is read in, by shape (gfx_vk_tex.c "reads in another shape": SHP_*, [0] none; kept, none replaced), freed with it
    uint8_t shp_no[5];                // why the image has no copy in each shape (gfx_vk_tex.c shp_why), 0 none refused
    struct vk_tb2d *tb2d;             // an image a shader reads as a texel buffer: its row 0 of level 0 in a buffer (gfx_vk_tex.c "texel buffer reads of textures"), freed with it
    int tb2d_no;                      // why the image has no such copy (gfx_vk_tex.c tb2d_why), 0 none refused
};
vkimg_t *vk_tex(const tex_t *t);                                 // the image of a texture object (created, uploaded or refreshed as needed)
// Memory (gfx_vk_core.c, "memory: what the backend holds"): vk_mem_low asks the replay for a trim at its next submission (Android's onLowMemory, front_android.c);
// vk_mem_tick runs there, and gives memory back only under memory pressure
void vk_mem_low(void); void vk_mem_tick(void);
long long vk_mem_avail_mb(void);                                 // MemAvailable in MB, -1 when unknown
long long vk_mem_floor_mb(void);                                 // DM_MEM_FLOOR_MB: MemAvailable under it is memory pressure (0: never)
void vk_defer_free_pipeline(VkPipeline p);                       // destroyed once the GPU has passed the open submission
uint64_t vk_pipes_drop_idle(uint64_t idle); uint64_t vk_pipes_live(void);   // gfx_vk_exec.c: graphics pipelines not drawn with for idle presents under pressure go (how many); live ones
uint64_t vk_tex_drop_idle(uint64_t idle, uint64_t *n);           // the replay thread: uploaded images not looked up for idle presents go (bytes freed; gfx_vk_tex.c)
void vk_tex_mem(uint64_t idle, uint64_t *n, uint64_t *bytes, uint64_t *n_idle, uint64_t *idle_bytes);   // live images and their memory, and those vk_tex_drop_idle would take
void vk_tex_hist_log(void);                                      // DM_VK_IMG_HIST: the live images by kind and their largest groups, logged (gfx_vk_tex.c)
void vk_lrz_forget(vkimg_t *im);                                 // an image is being dropped: the pass code forgets it (gfx_vk_exec.c)
int vk_window_bottom_up(void);                                   // the game draws in lower-left origin mode: its window image is stored bottom-up (gfx_vk_exec.c)
VkImageView vk_tex_view(const tex_t *t, const view_t *v, int dim, int arrayed, int as_attachment, vkimg_t **img_out);   // a view for sampling / storage / rendering
VkImageView vk_tex_view_as(const tex_t *t, const view_t *v, int dim, int arrayed, int as_attachment, vkimg_t **img_out, VkFormat want);   // the same, in the format want (a storage view of the shader's integer class; 0: the texture's own)
VkImageView vk_tex_view_3d(const tex_t *t, const view_t *v, vkimg_t **img_out);   // a sampled binding that declares a 3D image: vk_tex_view's, a 2D texture's (a 2D array's view's first layer) through its 3D copy of depth 1 (*img_out the copy; a depth texture's: its depth in a colour format)
extern uint64_t g_as3d_made, g_as3d_copies, g_as3d_binds, g_as3d_bytes;   // such copies made, copies into them recorded, views of them handed out, and the bytes those copies wrote (gfx_vk_exec.c tex_desc_for's lines)
VkImageView vk_tex_view_shaped(const tex_t *t, const view_t *v, int dim, int arrayed, vkimg_t **img_out);   // a sampled 1D, 2D or cube binding (or array): vk_tex_view's, a texture of another kind read through its copy in the declared shape where Vulkan has no view of it (*img_out the copy)
extern uint64_t g_shp_made, g_shp_copies, g_shp_binds;   // such copies made, copies into them recorded, views of them handed out (gfx_vk_exec.c tex_desc_for's lines)
extern __thread const char *vk_view_shp, *vk_view_noshp;   // the last vk_tex_view_shaped: the shape of the copy it read or tried (NULL: none), and why it has none (NULL: it has one, or none was tried)
// a sampled texel buffer binding over a texture (1D, 2D, 3D, an array or a cube; colour or depth): a view of its row 0 of level 0 through a copy in a buffer (gfx_vk_tex.c "texel
// buffer reads of textures"); as_float: the binding declares no integer format (DM_VK_TBUF_FLOAT may view 32-bit integer texels as floats); *cls the view's class for the shader
// variants (0 float, 1 uint, 2 sint). VK_NULL_HANDLE where there is none, and *why says why
VkBufferView vk_tbuf_view_2d(const tex_t *t, const view_t *v, int as_float, int *cls, const char **why);
extern uint64_t g_tb2d_made, g_tb2d_copies, g_tb2d_binds, g_tb2d_evicted;   // such copies made, copies into them recorded, views of them handed out, and copies evicted for room (gfx_vk_exec.c tbuf_desc_for's lines)
extern uint64_t g_tb2d_bc_rows, g_tb2d_swz_rows, g_tb2d_depth_rows, g_tb2d_swz_gpu_rows;   // of the copies: rows of block-compressed textures decoded on the CPU, rows channel-mapped on the CPU, rows of a depth texture's depth, rows channel-mapped on the GPU
enum { TB2D_GPU, TB2D_BC, TB2D_SWZ, TB2D_DEPTH, TB2D_SWZ_GPU };   // how vk_tbuf_view_2d's row is filled: copied by the GPU, decoded from blocks on the CPU, read and channel-mapped on the CPU, a depth texture's depth as floats, copied and channel-mapped on the GPU
extern __thread uint32_t vk_tb2d_texels; extern __thread int vk_tb2d_vkfmt, vk_tb2d_how;   // the last vk_tbuf_view_2d's row: its texels, the view's VkFormat (0: no view) and how it is filled (TB2D_*)
extern __thread int vk_tb2d_sw[4];   // and the mapping it reads the texture's channels by (VK_COMPONENT_SWIZZLE_*; all IDENTITY before it is known): tbuf_desc_for's [RED] line names it
VkFormat vk_int_fmt(uint32_t bytes, int sint);   // the uint (or sint) format of a texel size (1, 2, 4, 8, 16 bytes) that can be stored into; VK_FORMAT_UNDEFINED when none (gfx_vk_tex.c)
void vk_watch(const vkimg_t *im, const char *what);   // DM_VK_WATCH (gfx_vk_exec.c)
vkimg_t *vk_tex_by_id(int tid, const view_t **view_out, const tex_t **tex_out);   // registered texture ID → image (NULL if none)
VkSampler vk_samp_by_id(int sid);
extern __thread VkFormat vk_view_fmt; extern __thread uint32_t vk_view_layers; extern __thread VkImageUsageFlags vk_view_usage;   // the format, layer count and inherited usage of the view vk_tex_view last returned on this thread
extern __thread VkImageViewType vk_view_type; extern __thread VkImageAspectFlags vk_view_aspect; extern __thread uint32_t vk_view_samples; extern __thread int vk_view_of3d;   // and its type, aspect, the image's samples, and whether it is a 2D (array) view of a 3D image
extern __thread const char *vk_view_no3d;   // vk_tex_view_3d: why a 2D texture it was given has no 3D copy (over the size cap, multisampled, a stencil read, ...), NULL otherwise
enum { VK_DUMMY_FLOAT, VK_DUMMY_UINT, VK_DUMMY_SINT, VK_DUMMY_DEPTH };   // vk_dummy_view kind: the texels the binding declares (a depth comparison: a depth format)
VkImageView vk_dummy_view(int dim, int arrayed, int ms, int storage, int kind);
// A depth comparison over a colour texture of one value (gfx_vk_tex.c; tex_desc_for): vk_tex_one_value says whether the texture is one (its first component, in [0, 1]) and
// vk_depth_value_view gives a depth view of that value in the shapes of the depth dummy (VK_NULL_HANDLE for another dimension, or past 16 views)
int vk_tex_one_value(const tex_t *t, const vkimg_t *im, float *out);
VkImageView vk_depth_value_view(int dim, int arrayed, float v);
VkSampler vk_dummy_sampler(void);
VkBufferView vk_dummy_tbuf(int storage);
void vk_end_pass_land(void);   // vk_end_pass, then the deferred uniform updates land (before copies, dispatches, the submission's end)
void vk_img_barrier_all(VkCommandBuffer cb);   // version 1: one global memory barrier (all images stay in GENERAL)
void vk_tex_prepare(VkCommandBuffer cb, vkimg_t *im);   // first use: transition from UNDEFINED to GENERAL (and upload a packaged texture)

// ---- shaders (gfx_vk_shader.c) ----
enum { RK_SUPPORT, RK_CBUF, RK_C1, RK_DRV, RK_SBUF, RK_UBO_PTR, RK_SBUF_UBO, RK_TEX, RK_TBUF, RK_IMG, RK_IMG_TBUF, RK_TEX_C2A, RK_TEX_UBO, RK_TBUF_UBO, RK_IMG_UBO, RK_TEXD, RK_SAMPD, RK_UNKNOWN = 255 };
enum { RD_UBO, RD_SSBO, RD_SAMPLED, RD_STORAGE, RD_TBUF, RD_STORAGE_TBUF, RD_IMAGE, RD_SAMPLER };
enum { RS_NONE, RS_TEX, RS_SLOT, RS_ID, RS_UBO };
typedef struct __attribute__((packed)) { uint8_t kind, desc, dim, flags; uint16_t binding, count; int16_t reg; uint8_t samp, fmt; int32_t off, samp_arg; } dmsv_bind;
_Static_assert(sizeof(dmsv_bind) == 20, "dmsv_bind");
typedef struct {
    uint64_t key; int stage;          // NVN stage: 0 vertex 1 fragment 2 geometry 3 tess control 4 tess eval 5 compute
    VkShaderModule mod;
    VkDescriptorSetLayout dsl; int set;   // the set this stage's bindings were moved to (vertex 0, fragment 1, geometry 2, compute 0)
    int nbind; const dmsv_bind *b;
    const uint8_t *c1; uint32_t c1_len; VkBuffer c1_buf; VkDeviceSize c1_off;
    uint32_t local[3];
    uint8_t dyn[96]; int ndyn;          // bindings of uniform buffers bound with a dynamic offset (gfx_vk_exec.c stage_set), and their count
    int xfb; uint32_t xfb_stride[4];    // a vertex shader that captures transform feedback (its SPIR-V has the Xfb execution mode), and each buffer's stride
    uint32_t *spv, nspv;                // its SPIR-V as the module was made from it, for the variants below
    struct { uint64_t um, im; uint32_t xo; int fd; VkShaderModule mod; uint64_t vi; } var[16]; int nvar;   // variants whose sampled bindings (bit = index in b) of an integer view read uint (um) / int (im) texels,
                                                                                    // that declare the vec4 outputs xo (bit = location) the next stage reads, and (fd, vk_shader_module) that write gl_FragDepth = gl_FragCoord.z, take the dual-source output, test alpha;
                                                                                    // vi: the vertex inputs read with the other integer signedness
    int depth_repl;                     // a fragment shader that writes gl_FragDepth (DepthReplacing / DepthGreater / DepthLess)
    uint32_t in_locs, out_locs;         // the vec4 (or per-vertex vec4) inputs and outputs it declares, by location
    uint32_t fout_locs;                 // a fragment shader's 32-bit float outputs, by location (vk_spv_fragout.h spv_float_out_locs: an integer target takes their integer variant)
    int int_writer;                     // a fragment shader that writes its float outputs as integers (vk_spv_fragout.h spv_int_writer): the preparation makes its integer output part
    uint64_t dref_bind;                 // its sampled bindings (bit = index in b) that a depth comparison reads (vk_spv_dref.h): never retyped to integer texels; an integer view there takes a float dummy
    int setmemo;                        // gfx_vk_exec.c stage_set: 1 its set may be memoized per stage, 2 not (it reads handles or addresses from uniform buffer memory), 0 not known yet
    int cpuready;                       // gfx_vk_exec.c shader_cpu_ready: 1 it reads nothing from uniform buffer memory on the CPU, 2 it does, 0 not known yet
    int wmem;                           // gfx_vk_exec.c shader_wmem: 1 it writes memory (stores to storage buffers or images, atomics), 2 not, 0 not known yet
    int gs_split; VkShaderModule gs_mod[2]; // 1: effects/raster modules ready, 2: cannot safely separate, 0: not checked
    uint8_t gs_acc_ready; uint8_t gs_acc[96]; // per-binding GS_ACC_* buffer access flags (gfx_vk_gs_batch.h)
} vkshader_t;
vkshader_t *vk_shader(uint64_t key, int stage);   // NULL when the bundle has no such shader
int vk_dyn_ubo_mode(void);   // DM_VK_DYN_UBO: 0 no dynamic uniform buffers, 1 (default) only the vertex stage's with graphics pipeline libraries, 2 every stage's (gfx_vk_shader.c)
vkshader_t *vk_shader_gs_topo(vkshader_t *gs, VkPrimitiveTopology topo);   // the geometry shader translated for the draw's input primitive (shader_vk.py gs_variant_key); gs when there is none
VkShaderModule vk_shader_module(vkshader_t *s, uint64_t um, uint64_t im, uint32_t xo, int fd, uint64_t vi);   // the module, or its variant (integer views; extra outputs; fd: bit 0 fragment depth
                                                                                                              // written, bit 1 dual source, bits 4-7 the NVN alpha function tested, its reference the push constant below; vi: vertex inputs' signedness)
#define VK_ALPHA_PC_OFF 0u          // an alpha test variant's reference: the float at this offset of the fragment stage's push constants (spv_alpha_test)
#define VK_GFX_PC_SIZE 4u           // every graphics pipeline layout's push constant range (fragment stage, offset 0: the alpha reference)
int vk_shader_alpha_ok(vkshader_t *s);   // a fragment shader that takes the alpha test variant (the preparation's GREATER parts)
int vk_shader_gs_split_ready(vkshader_t *s); // both modules exist before either pass may be recorded
void vk_shaders_open(const char *path);
VkBuffer vk_support_buffer(void);
VkBuffer vk_zero_buffer(void);
VkBuffer vk_default_attribute_buffer(void);

// ---- replay (gfx_vk_exec.c) ----
void vk_exec_reset(void);
void vk_exec_resume(void);   // new internal segment, retaining conditional state
extern int g_vk_cpu_ready;   // live diagnostic switch; default on
void vk_cpu_ready(uint64_t addr, uint64_t size);
int vk_ubd_overlaps(uint64_t addr, uint64_t size);
void vk_sub_resume(void);   // per submission
void vk_end_pass(void);     // close an open render pass

// ---- presentation (gfx_vk_present.c) ----
void vk_present_init(void);
uint64_t vk_present(const tex_t *t, double period, const int crop[4]);
enum { PT_DISPATCH = 0xd15 };   // vk_pass_ts: a dispatch timed as a pass (its format field)


// Mark driver cache updates, including same-sized payload changes.
void vk_pipeline_cache_changed(void);

#include "gfx_vk_quirks.h"   // the GPU driver quirk table (vk_quirk)
