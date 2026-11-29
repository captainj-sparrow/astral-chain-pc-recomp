// Apple MetalFX frame interpolation (frame_generation with the MetalFX method, vk_dlssg.c): MTLFXFrameInterpolator over
// MoltenVK (VK_EXT_metal_objects), as vk_metalfx.mm runs the MetalFX upscaler. Compiled only on macOS, with ARC.
//
// The interpolator reads Metal textures: the frame's HUD-less picture and the previous one, the scene depth, the
// temporal upscaler's motion vectors and the HUD, and writes the frame between the previous game frame and this one.
// Per evaluation, all on the present thread inside the blit that shows that frame (gfx_present.c):
// - one compute pass of ours (shaders/mfxfg_prep.comp), recorded into the blit's command buffer, writes the inputs
//   MetalFX takes that frame generation does not already hold in a form it reads: the HUD-less picture into this
//   frame's colour image (two, in turn: this frame's and the previous one's), the HUD alone (the picture's pixels where
//   it differs from the HUD-less one, alpha 1 there; MetalFX lays it over the frame it makes, so the HUD is not moved
//   with the scene), the depth aspect as R32F, and the game's motion vectors checked against the two pictures as FSR 3's
//   frame generation checks them (a vector the picture does not follow, such as the road's under the motorbike's rear
//   light glow, gives way to none: the shader says why). Each of these images is made exportable, and so is the output
//   (vk_dlssg.c), so MetalFX reads and writes them in place;
// - the blit's command buffer is split there (vk_present_split): its first part signals a timeline semaphore backed by
//   an MTLSharedEvent; an MTLCommandBuffer on MoltenVK's own MTLCommandQueue waits for that value, runs the
//   interpolator and signals the next one, which the blit's second part waits for before it shows the frame made.
// The replay of the game's next frame waits for the whole blit to be submitted (vk_present_drain), so it is queued after
// the interpolator in the same queue and cannot change the motion vectors or the depth under it.
//
// MetalFX makes one frame between two (2x), at the middle. The depth is 0 near .. 1 far (not reversed), the motion
// vectors are in render pixels pointing to where a pixel was (MetalFX's own convention: scale 1), the jitter the
// upscaler's. A new history (a cut, frame generation starting again) resets the interpolator; that frame is shown alone.
#ifdef __APPLE__

#import <Metal/Metal.h>
#import <MetalFX/MetalFX.h>
#include <vulkan/vulkan.h>
#include <vulkan/vulkan_metal.h>
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wnullability-completeness"
#include "vk_mem_alloc.h"
#pragma clang diagnostic pop

#include <math.h>
#include <string.h>

extern "C" {
#include "host.h"
#include "vk.h"
#include "vk_mfxfg.h"
#include "platform/platform.h"
}
#include "vk_metalfx.h"
#include "mfxfg_prep_spv.h"

#define HUD_THRESHOLD (2.5f / 255.0f)   // a channel differing by more than this between the two pictures is HUD
// The motion vector check (shaders/mfxfg_prep.comp): explained within CHECK_EPS, off by at least CHECK_OFF, vectors from
// CHECK_FROM scene pixels, a pixel given another vector going back by CHECK_BACK in view space. FSR 3's values
// (vk_ffxfg.c CHECK_*, measured there on the same motorway) but CHECK_EPS: FSR 3 takes 6 of 255 for the optical flow's
// vector, and a fraction of the game's explains less of the road: on the dumped motorway frame 6, 12, 24 and 32 replaced
// 20, 49, 71 and 76 % of the road's vectors beside the bike, none on the billboards or the sky at any of them.
#define CHECK_EPS (24.0f / 255.0f)
#define CHECK_OFF (6.0f / 255.0f)
#define CHECK_FROM 8.0f
#define CHECK_BACK 1.5f

struct MfxImg {
    VkImage img;
    VmaAllocation mem;
    VkImageView view;
    id<MTLTexture> tex;
};

static struct {
    int tried, ok;                  // vk_mfxfg_supported ran, and its answer
    int set_up;                     // the semaphore and the prep pass exist
    volatile int32_t failed;
    // the split's timeline semaphore, exported as an MTLSharedEvent
    VkSemaphore sem;
    id<MTLSharedEvent> event;
    uint64_t sem_val;
    // the prep pass (push descriptors)
    PFN_vkCmdPushDescriptorSetKHR push;
    VkSampler nearest, linear;
    VkDescriptorSetLayout dsl;
    VkPipelineLayout layout;
    VkPipeline pipe;
    // the interpolator and its images, for these sizes and this format
    id interp;                      // id<MTLFXFrameInterpolator> (macOS 26)
    uint32_t w, h, rw, rh;
    VkFormat fmt;
    MfxImg color[2], ui, z, mv;
    int cur;                        // color[cur] is this frame's HUD-less picture, color[cur ^ 1] the previous one's
    int primed;                     // color[cur ^ 1] holds the previous frame (a history to interpolate from)
    // MTLTextures of the images frame generation passes in (its output): looked up once each
    VkImage known[4];
    id<MTLTexture> known_tex[4];
    uint64_t evals;
    // GPU time, logged every TIME_EVALS evaluations: the interpolator's (its MTLCommandBuffer's GPUStartTime to
    // GPUEndTime, summed on Metal's completion thread) and the prep pass's (timestamps, read TS_SLOTS - 1 evaluations
    // later, when the blit that wrote them has long finished)
    volatile int64_t gpu_ns, gpu_n;
    VkQueryPool ts;
    double ts_period_ms, prep_ms;
    uint32_t ts_next, prep_n;
} F;

#define TIME_EVALS 600
#define TS_SLOTS 8   // the present's blits in flight with frame generation (gfx_present.c FRAMES)

static const VkExportMetalObjectCreateInfoEXT EXPORT_TEX = {VK_STRUCTURE_TYPE_EXPORT_METAL_OBJECT_CREATE_INFO_EXT, NULL,
                                                            VK_EXPORT_METAL_OBJECT_TYPE_METAL_TEXTURE_BIT_EXT};

extern "C" const void *vk_mfxfg_image_export(void) { return &EXPORT_TEX; }

extern "C" int vk_mfxfg_failed(void) { return plat_cas32(&F.failed, 0, 0) != 0; }

static void fail_run(const char *why) {
    if (plat_xchg32(&F.failed, 1)) return;
    rt_log("mfxfg: %s: MetalFX frame interpolation off for this run", why);
}

extern "C" int vk_mfxfg_supported(void) {
    if (F.tried) return F.ok;
    F.tried = 1;
    id<MTLDevice> dev = vk_metalfx_device();
    const char *why = NULL;
    if (!dev || !vk_metalfx_queue()) {
        why = "no Metal device exported from MoltenVK (vk_metalfx.mm logged why)";
    } else if (@available(macOS 26.0, *)) {
        if (![MTLFXFrameInterpolatorDescriptor supportsDevice:dev])
            why = "MTLFXFrameInterpolator does not run on this GPU";
    } else {
        why = "MTLFXFrameInterpolator needs macOS 26 or newer";
    }
    F.ok = !why;
    if (why) rt_log("mfxfg: MetalFX frame interpolation not offered: %s", why);
    else rt_log("mfxfg: MetalFX frame interpolation offered on %s", dev.name ? dev.name.UTF8String : "the GPU");
    return F.ok;
}

// ---------------------------------------------------------------- set-up: the semaphore and the prep pass
// shaders/mfxfg_prep.comp: its bindings (3, 4, 5 and 8 storage images, the rest sampled) and push constants
enum { PREP_BINDINGS = 10 };
static int storage_binding(uint32_t i) { return i == 3 || i == 4 || i == 5 || i == 8; }
typedef struct {
    int32_t size[2], rsize[2];
    float k[4];
    float threshold, zinf;
    int32_t check;
} PrepConsts;

static int set_up(void) {
    if (F.set_up) return 1;
    const VkCtx *c = vk_ctx();
    VkExportMetalObjectCreateInfoEXT em = {VK_STRUCTURE_TYPE_EXPORT_METAL_OBJECT_CREATE_INFO_EXT, NULL,
                                           VK_EXPORT_METAL_OBJECT_TYPE_METAL_SHARED_EVENT_BIT_EXT};
    VkSemaphoreTypeCreateInfo st = {VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO, &em, VK_SEMAPHORE_TYPE_TIMELINE, 0};
    VkSemaphoreCreateInfo si = {VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, &st, 0};
    if (vkCreateSemaphore(c->device, &si, NULL, &F.sem) != VK_SUCCESS) {
        F.sem = VK_NULL_HANDLE;
        fail_run("its timeline semaphore could not be made");
        return 0;
    }
    PFN_vkExportMetalObjectsEXT exp =
        (PFN_vkExportMetalObjectsEXT)vkGetDeviceProcAddr(c->device, "vkExportMetalObjectsEXT");
    VkExportMetalSharedEventInfoEXT ei = {};
    ei.sType = VK_STRUCTURE_TYPE_EXPORT_METAL_SHARED_EVENT_INFO_EXT;
    ei.semaphore = F.sem;
    VkExportMetalObjectsInfoEXT oi = {VK_STRUCTURE_TYPE_EXPORT_METAL_OBJECTS_INFO_EXT, &ei};
    if (exp) exp(c->device, &oi);
    F.event = ei.mtlSharedEvent;
    if (!F.event) {
        fail_run("its timeline semaphore could not be exported as an MTLSharedEvent");
        return 0;
    }
    F.push = (PFN_vkCmdPushDescriptorSetKHR)vkGetDeviceProcAddr(c->device, "vkCmdPushDescriptorSetKHR");
    VkSamplerCreateInfo smp = {};
    smp.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    smp.magFilter = smp.minFilter = VK_FILTER_NEAREST;
    smp.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    smp.addressModeU = smp.addressModeV = smp.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    VkSamplerCreateInfo lin = smp;
    lin.magFilter = lin.minFilter = VK_FILTER_LINEAR;
    VkDescriptorSetLayoutBinding b[PREP_BINDINGS];
    for (uint32_t i = 0; i < PREP_BINDINGS; i++)
        b[i] = {i, storage_binding(i) ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE : VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1,
                VK_SHADER_STAGE_COMPUTE_BIT, NULL};
    VkDescriptorSetLayoutCreateInfo dci = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, NULL,
                                           VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR, PREP_BINDINGS, b};
    VkPushConstantRange pr = {VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(PrepConsts)};
    VkShaderModuleCreateInfo mi = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, sizeof mfxfg_prep_spv,
                                   mfxfg_prep_spv};
    VkShaderModule m = VK_NULL_HANDLE;
    VkResult r = VK_ERROR_INITIALIZATION_FAILED;
    if (F.push && vkCreateSampler(c->device, &smp, NULL, &F.nearest) == VK_SUCCESS &&
        vkCreateSampler(c->device, &lin, NULL, &F.linear) == VK_SUCCESS &&
        vkCreateDescriptorSetLayout(c->device, &dci, NULL, &F.dsl) == VK_SUCCESS) {
        VkPipelineLayoutCreateInfo li = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, NULL, 0, 1, &F.dsl, 1, &pr};
        if (vkCreatePipelineLayout(c->device, &li, NULL, &F.layout) == VK_SUCCESS &&
            vkCreateShaderModule(c->device, &mi, NULL, &m) == VK_SUCCESS) {
            VkComputePipelineCreateInfo ci = {};
            ci.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
            ci.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
            ci.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
            ci.stage.module = m;
            ci.stage.pName = "main";
            ci.layout = F.layout;
            r = vkCreateComputePipelines(c->device, VK_NULL_HANDLE, 1, &ci, NULL, &F.pipe);
            vkDestroyShaderModule(c->device, m, NULL);
        }
    }
    if (r != VK_SUCCESS) {
        fail_run("its input pass could not be made");
        return 0;
    }
    if (c->props.limits.timestampComputeAndGraphics && c->props.limits.timestampPeriod > 0) {
        VkQueryPoolCreateInfo qi = {};
        qi.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO;
        qi.queryType = VK_QUERY_TYPE_TIMESTAMP;
        qi.queryCount = TS_SLOTS * 2;
        if (vkCreateQueryPool(c->device, &qi, NULL, &F.ts) != VK_SUCCESS) F.ts = VK_NULL_HANDLE;
        F.ts_period_ms = c->props.limits.timestampPeriod / 1e6;
    }
    F.set_up = 1;
    return 1;
}

// ---------------------------------------------------------------- the interpolator and its images
static void img_free(MfxImg *i) {
    const VkCtx *c = vk_ctx();
    i->tex = nil;
    if (i->view) vkDestroyImageView(c->device, i->view, NULL);
    if (i->img) vmaDestroyImage(c->vma, i->img, i->mem);
    memset((void *)i, 0, sizeof *i);
}

static int img_make(VkCommandBuffer cb, MfxImg *i, uint32_t w, uint32_t h, VkFormat f) {
    const VkCtx *c = vk_ctx();
    VkImageCreateInfo ii = {};
    ii.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    ii.pNext = &EXPORT_TEX;
    ii.imageType = VK_IMAGE_TYPE_2D;
    ii.format = f;
    ii.extent = {w, h, 1};
    ii.mipLevels = ii.arrayLayers = 1;
    ii.samples = VK_SAMPLE_COUNT_1_BIT;
    ii.tiling = VK_IMAGE_TILING_OPTIMAL;
    ii.usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
               VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    ii.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    VmaAllocationCreateInfo ai = {};
    ai.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
    if (vmaCreateImage(c->vma, &ii, &ai, &i->img, &i->mem, NULL) != VK_SUCCESS) return i->img = VK_NULL_HANDLE, 0;
    VkImageViewCreateInfo vi = {};
    vi.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    vi.image = i->img;
    vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
    vi.format = f;
    vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    if (vkCreateImageView(c->device, &vi, NULL, &i->view) != VK_SUCCESS || !(i->tex = vk_metalfx_texture(i->img))) {
        img_free(i);
        return 0;
    }
    VkImageMemoryBarrier2 b = {};
    b.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2;
    b.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    b.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
    b.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    b.newLayout = VK_IMAGE_LAYOUT_GENERAL;
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = i->img;
    b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    VkDependencyInfo di = {};
    di.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
    di.imageMemoryBarrierCount = 1;
    di.pImageMemoryBarriers = &b;
    vkCmdPipelineBarrier2(cb, &di);
    return 1;
}

static void images_free(void) {
    F.interp = nil;
    img_free(&F.color[0]), img_free(&F.color[1]), img_free(&F.ui), img_free(&F.z), img_free(&F.mv);
    for (int i = 0; i < 4; i++) F.known[i] = VK_NULL_HANDLE, F.known_tex[i] = nil;
    F.w = F.h = F.rw = F.rh = 0;
    F.fmt = VK_FORMAT_UNDEFINED;
    F.primed = 0;
}

// The MTLTexture of an image frame generation passes in, looked up once
static id<MTLTexture> known(VkImage img) {
    for (int i = 0; i < 4; i++)
        if (F.known[i] == img) return F.known_tex[i];
    id<MTLTexture> t = vk_metalfx_texture(img);
    if (!t) return nil;
    memmove(F.known + 1, F.known, 3 * sizeof *F.known);
    for (int i = 3; i > 0; i--) F.known_tex[i] = F.known_tex[i - 1];
    F.known[0] = img, F.known_tex[0] = t;
    return t;
}

static const char *usage_lacks(id<MTLTexture> t, MTLTextureUsage need, const char *name) {
    return (t.usage & need) == need ? NULL : name;
}

// The images and the interpolator for e's sizes and format, made in cb when missing. 1: ready.
static int ensure(VkCommandBuffer cb, const MfxFgEval *e, id<MTLTexture> out) {
    if (F.interp && F.w == e->w && F.h == e->h && F.rw == e->rw && F.rh == e->rh && F.fmt == e->format) return 1;
    if (F.interp || F.color[0].img) {   // another size or format: rare (a resize, HDR output switched)
        vk_queue_lock();
        vkDeviceWaitIdle(vk_ctx()->device);
        vk_queue_unlock();
        images_free();
    }
    uint64_t t0 = plat_now_ns();
    if (!img_make(cb, &F.color[0], e->w, e->h, e->format) || !img_make(cb, &F.color[1], e->w, e->h, e->format) ||
        !img_make(cb, &F.ui, e->w, e->h, e->format) || !img_make(cb, &F.z, e->rw, e->rh, VK_FORMAT_R32_SFLOAT) ||
        !img_make(cb, &F.mv, e->rw, e->rh, VK_FORMAT_R16G16_SFLOAT)) {
        images_free();
        fail_run("its images could not be made");
        return 0;
    }
    id interp = nil;
    const char *lacks = NULL;
    if (@available(macOS 26.0, *)) {
        @autoreleasepool {
            MTLFXFrameInterpolatorDescriptor *d = [[MTLFXFrameInterpolatorDescriptor alloc] init];
            d.colorTextureFormat = F.color[0].tex.pixelFormat;
            d.outputTextureFormat = out.pixelFormat;
            d.depthTextureFormat = F.z.tex.pixelFormat;
            d.motionTextureFormat = F.mv.tex.pixelFormat;
            d.uiTextureFormat = F.ui.tex.pixelFormat;
            d.inputWidth = e->rw;
            d.inputHeight = e->rh;
            d.outputWidth = e->w;
            d.outputHeight = e->h;
            id<MTLFXFrameInterpolator> fi = [d newFrameInterpolatorWithDevice:vk_metalfx_device()];
            if (fi) {
                lacks = usage_lacks(F.color[0].tex, fi.colorTextureUsage, "colour");
                if (!lacks) lacks = usage_lacks(out, fi.outputTextureUsage, "output");
                if (!lacks) lacks = usage_lacks(F.z.tex, fi.depthTextureUsage, "depth");
                if (!lacks) lacks = usage_lacks(F.mv.tex, fi.motionTextureUsage, "motion");
                if (!lacks) lacks = usage_lacks(F.ui.tex, fi.uiTextureUsage, "HUD");
                if (!lacks) lacks = out.storageMode == MTLStorageModePrivate ? NULL : "output (private storage)";
            }
            interp = fi;
        }
    }
    if (!interp || lacks) {
        rt_log("mfxfg: %s for %ux%u from a %ux%u scene (colour format %d)",
               lacks ? "the interpolator needs another use of a texture" : "the interpolator could not be made",
               e->w, e->h, e->rw, e->rh, (int)e->format);
        if (lacks) rt_log("mfxfg: the %s texture's use does not cover what the interpolator asks for", lacks);
        images_free();
        fail_run(lacks ? "a texture it reads or writes cannot be used for it" : "the interpolator could not be made");
        return 0;
    }
    F.interp = interp;
    F.w = e->w, F.h = e->h, F.rw = e->rw, F.rh = e->rh, F.fmt = e->format;
    F.cur = 0, F.primed = 0;
    rt_log("mfxfg: frame interpolator %ux%u from a %ux%u scene (colour format %d) made in %.1f ms", e->w, e->h, e->rw,
           e->rh, (int)e->format, (double)(plat_now_ns() - t0) / 1e6);
    return 1;
}

static void barrier(VkCommandBuffer cb) {
    VkMemoryBarrier2 mb = {};
    mb.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2;
    mb.srcStageMask = mb.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    mb.srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT;
    mb.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
    VkDependencyInfo di = {};
    di.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
    di.memoryBarrierCount = 1;
    di.pMemoryBarriers = &mb;
    vkCmdPipelineBarrier2(cb, &di);
}

// ---------------------------------------------------------------- the evaluation
// The prep pass's timestamps: stamp 0 before it (reading the slot about to be reused into the mean first), 1 after
static void timing(VkCommandBuffer cb, int stamp) {
    if (!F.ts) return;
    uint32_t slot = F.ts_next % TS_SLOTS;
    if (stamp == 0) {
        uint64_t old[2];
        if (F.ts_next >= TS_SLOTS &&
            vkGetQueryPoolResults(vk_ctx()->device, F.ts, slot * 2, 2, sizeof old, old, sizeof old[0],
                                  VK_QUERY_RESULT_64_BIT) == VK_SUCCESS && old[1] >= old[0])
            F.prep_ms += (double)(old[1] - old[0]) * F.ts_period_ms, F.prep_n++;
        vkCmdResetQueryPool(cb, F.ts, slot * 2, 2);
    }
    vkCmdWriteTimestamp2(cb, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, F.ts, slot * 2 + (uint32_t)stamp);
    if (stamp == 1) F.ts_next++;
}

static void prep(VkCommandBuffer cb, const MfxFgEval *e, int check) {
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, F.pipe);
    // the depth of a point at infinity for a projection to 0 near .. 1 far: far / (far - near)
    float zinf = e->far_z > e->near_z && e->near_z > 0 ? e->far_z / (e->far_z - e->near_z) : 1.0f;
    PrepConsts pc = {{(int32_t)e->w, (int32_t)e->h}, {(int32_t)e->rw, (int32_t)e->rh},
                     {CHECK_EPS, CHECK_OFF, 1.0f / CHECK_BACK, CHECK_FROM}, HUD_THRESHOLD, zinf, check};
    vkCmdPushConstants(cb, F.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof pc, &pc);
    VkDescriptorImageInfo ii[PREP_BINDINGS] = {{F.nearest, e->back_view, VK_IMAGE_LAYOUT_GENERAL},
                                               {F.nearest, e->hudless_view, VK_IMAGE_LAYOUT_GENERAL},
                                               {F.nearest, e->depth, VK_IMAGE_LAYOUT_GENERAL},
                                               {VK_NULL_HANDLE, F.color[F.cur].view, VK_IMAGE_LAYOUT_GENERAL},
                                               {VK_NULL_HANDLE, F.ui.view, VK_IMAGE_LAYOUT_GENERAL},
                                               {VK_NULL_HANDLE, F.z.view, VK_IMAGE_LAYOUT_GENERAL},
                                               {F.nearest, e->mv, VK_IMAGE_LAYOUT_GENERAL},
                                               {F.linear, F.color[F.cur ^ 1].view, VK_IMAGE_LAYOUT_GENERAL},
                                               {VK_NULL_HANDLE, F.mv.view, VK_IMAGE_LAYOUT_GENERAL},
                                               {F.linear, e->hudless_view, VK_IMAGE_LAYOUT_GENERAL}};
    VkWriteDescriptorSet wr[PREP_BINDINGS] = {};
    for (uint32_t i = 0; i < PREP_BINDINGS; i++) {
        wr[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        wr[i].dstBinding = i;
        wr[i].descriptorCount = 1;
        wr[i].descriptorType = storage_binding(i) ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE
                                                  : VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        wr[i].pImageInfo = &ii[i];
    }
    F.push(cb, VK_PIPELINE_BIND_POINT_COMPUTE, F.layout, 0, PREP_BINDINGS, wr);
    uint32_t gw = e->w > e->rw ? e->w : e->rw, gh = e->h > e->rh ? e->h : e->rh;
    vkCmdDispatch(cb, (gw + 7) / 8, (gh + 7) / 8, 1);
    barrier(cb);   // its writes before MetalFX (the split's semaphore) and the rest of the blit
}


extern "C" int vk_mfxfg_evaluate(VkCommandBuffer *cb, unsigned slot, const MfxFgEval *e) {
    if (vk_mfxfg_failed() || !vk_mfxfg_supported() || !set_up()) return 0;
    id<MTLTexture> out = known(e->out);
    if (!out) {
        fail_run("the output is not exportable to Metal");
        return 0;
    }
    if (!ensure(*cb, e, out)) return 0;
    int reset = e->reset || !F.primed;
    timing(*cb, 0);
    prep(*cb, e, !reset);
    timing(*cb, 1);
    vk_queue_lock();   // the split's first part, then the interpolator, in this order on the queue
    uint64_t sig = ++F.sem_val, wait = ++F.sem_val;
    *cb = vk_present_split(*cb, slot, F.sem, sig, wait);
    int ok = 0;
    if (@available(macOS 26.0, *)) {
        @autoreleasepool {
            id<MTLCommandBuffer> mcb = [vk_metalfx_queue() commandBuffer];
            if (mcb) {
                [mcb encodeWaitForEvent:F.event value:sig];
                id<MTLFXFrameInterpolator> fi = F.interp;
                fi.colorTexture = F.color[F.cur].tex;
                fi.prevColorTexture = F.color[F.cur ^ 1].tex;
                fi.depthTexture = F.z.tex;
                fi.motionTexture = F.mv.tex;
                fi.uiTexture = F.ui.tex;
                fi.outputTexture = out;
                fi.motionVectorScaleX = 1.0f;
                fi.motionVectorScaleY = 1.0f;
                fi.deltaTime = e->dt_ms / 1000.0f;
                fi.nearPlane = e->near_z;
                fi.farPlane = e->far_z;
                fi.fieldOfView = e->fov_y * (float)(180.0 / M_PI);
                fi.aspectRatio = (float)e->rw / (float)e->rh;
                fi.jitterOffsetX = e->jitter[0];
                fi.jitterOffsetY = e->jitter[1];
                fi.uiTextureComposited = NO;
                fi.depthReversed = NO;
                fi.shouldResetHistory = reset ? YES : NO;
                [fi encodeToCommandBuffer:mcb];
                [mcb encodeSignalEvent:F.event value:wait];
                [mcb addCompletedHandler:^(id<MTLCommandBuffer> done) {
                    double t = done.GPUEndTime - done.GPUStartTime;
                    if (t > 0 && t < 1.0) {
                        __atomic_add_fetch(&F.gpu_ns, (int64_t)(t * 1e9), __ATOMIC_RELAXED);
                        __atomic_add_fetch(&F.gpu_n, 1, __ATOMIC_RELAXED);
                    }
                }];
                [mcb commit];
                ok = 1;
            }
        }
    }
    if (!ok) F.event.signaledValue = wait;   // the blit's second part waits for it: never left waiting
    vk_queue_unlock();
    if (!ok) {
        fail_run("no MTLCommandBuffer for the interpolator");
        return 0;
    }
    F.cur ^= 1;
    F.primed = 1;
    if (++F.evals == 1) rt_log("mfxfg: first frame interpolated (%ux%u, %s)", e->w, e->h, reset ? "reset" : "history");
    if (F.evals % TIME_EVALS == 0) {
        int64_t ns = __atomic_exchange_n(&F.gpu_ns, 0, __ATOMIC_RELAXED);
        int64_t n = __atomic_exchange_n(&F.gpu_n, 0, __ATOMIC_RELAXED);
        double fx = n ? (double)ns / 1e6 / (double)n : 0, pp = F.prep_n ? F.prep_ms / F.prep_n : 0;
        if (n) rt_log("mfxfg: GPU time per frame made, mean of %lld: %.2f ms (MetalFX's interpolator %.2f ms, our inputs "
                      "and the vector check %.2f ms) at %ux%u, scene %ux%u", (long long)n, fx + pp, fx, pp, e->w, e->h,
                      e->rw, e->rh);
        F.prep_ms = 0, F.prep_n = 0;
    }
    return 1;
}

extern "C" void vk_mfxfg_release(void) { images_free(); }

extern "C" void vk_mfxfg_shutdown(void) {
    images_free();
    const VkCtx *c = vk_ctx();
    if (c && c->device) {
        if (F.pipe) vkDestroyPipeline(c->device, F.pipe, NULL);
        if (F.layout) vkDestroyPipelineLayout(c->device, F.layout, NULL);
        if (F.dsl) vkDestroyDescriptorSetLayout(c->device, F.dsl, NULL);
        if (F.nearest) vkDestroySampler(c->device, F.nearest, NULL);
        if (F.linear) vkDestroySampler(c->device, F.linear, NULL);
        if (F.sem) vkDestroySemaphore(c->device, F.sem, NULL);
        if (F.ts) vkDestroyQueryPool(c->device, F.ts, NULL);
    }
    F.ts = VK_NULL_HANDLE, F.ts_next = 0, F.prep_ms = 0, F.prep_n = 0;
    F.pipe = VK_NULL_HANDLE, F.layout = VK_NULL_HANDLE, F.dsl = VK_NULL_HANDLE;
    F.nearest = VK_NULL_HANDLE, F.linear = VK_NULL_HANDLE;
    F.sem = VK_NULL_HANDLE, F.event = nil, F.sem_val = 0, F.set_up = 0;
}

#endif // __APPLE__
