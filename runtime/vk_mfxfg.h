// Apple MetalFX frame interpolation (vk_mfxfg.mm): MTLFXFrameInterpolator (macOS 26 or newer) makes one frame between
// two of the game's on the Mac's GPU, over MoltenVK's VK_EXT_metal_objects as the MetalFX upscaler does (vk_metalfx.mm).
// vk_dlssg.c picks it as frame generation's method (frame_generation_method = metalfx, or auto on a Mac) and calls
// vk_mfxfg_evaluate where it would have called NGX: at the start of the first generated frame's blit, on the present
// thread.
#pragma once
#include "vk.h"

typedef struct {
    VkImage back, hudless, out;        // the frame with its HUD, the same without it, the frame made between: w x h
    VkImageView back_view, hudless_view;   // sampled; out is exportable to Metal (vk_mfxfg_image_export)
    VkFormat format;                   // of all three: the window texture's (RGBA8), or with HDR output A2B10G10R10
    uint32_t w, h;
    VkImageView depth, mv;             // the scene depth (depth aspect, 0 near .. 1 far) and the temporal upscaler's
    uint32_t rw, rh;                   // motion vectors (RG16F render pixels, last frame's position minus this one's)
    float jitter[2];                   // the scene's jitter, render pixels, as the upscalers get it
    float near_z, far_z, fov_y;        // the camera: near and far plane, vertical field of view (radians)
    float dt_ms;                       // the game's frame period
    int reset;                         // a new history: nothing to interpolate from (a cut, a size change, a gap)
} MfxFgEval;

#ifdef __APPLE__
#ifdef __cplusplus
extern "C" {
#endif
// Whether MetalFX frame interpolation runs here (the Metal device exported, MTLFXFrameInterpolator supported): any
// thread once the device exists; the reason it does not is logged once.
int vk_mfxfg_supported(void);
int vk_mfxfg_failed(void);   // set-up or a frame failed: MetalFX frame interpolation is off for the run
// For vk_dlssg.c's images: the create info that makes an image exportable as an MTLTexture (VK_EXT_metal_objects),
// to chain into VkImageCreateInfo.pNext.
const void *vk_mfxfg_image_export(void);
// Records the interpolator's inputs into *cb (no render pass open, every image in GENERAL before and after), splits the
// present's blit there (vk_present_split, slot its command buffer slot), encodes MTLFXFrameInterpolator onto MoltenVK's
// MTLCommandQueue between the two parts, and leaves *cb the second part. The frame between is in e->out after it; with
// e->reset the interpolator only starts its history. 0: it failed and is off for the rest of the run (logged); *cb is
// still one to record into.
int vk_mfxfg_evaluate(VkCommandBuffer *cb, unsigned slot, const MfxFgEval *e);
void vk_mfxfg_release(void);    // its images and interpolator go (the device idle); the next evaluation makes them again
void vk_mfxfg_shutdown(void);   // the device idle: every object goes
#ifdef __cplusplus
}
#endif
#else
static inline int vk_mfxfg_supported(void) { return 0; }
static inline int vk_mfxfg_failed(void) { return 1; }
static inline const void *vk_mfxfg_image_export(void) { return NULL; }
static inline int vk_mfxfg_evaluate(VkCommandBuffer *cb, unsigned slot, const MfxFgEval *e) {
    (void)cb, (void)slot, (void)e;
    return 0;
}
static inline void vk_mfxfg_release(void) {}
static inline void vk_mfxfg_shutdown(void) {}
#endif
