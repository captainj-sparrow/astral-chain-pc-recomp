// Screen-space ambient occlusion (AC_AO = off, low, high or gi). Astral Chain renders forward and
// has no ambient occlusion of its own: every surface takes the same ambient light however enclosed it is. This pass
// darkens the scene light where the depth buffer shows nearby geometry hiding part of the sky above a surface:
// creases, corners, the ground under characters and objects.
//
// Where it runs: Astral Chain's frame (vk_dlaa.c describes it) first draws into its light target (R11G11B10F, RGBA16F
// in a few places) with the scene depth (D32F with stencil), then turns that depth into an R32F linear depth in a pass
// of its own, with no depth target, and some passes later draws the opaque world into the light target with the same
// depth. The first light-target pass with that depth after the linear depth pass is the opaque lighting; when the next
// pass with other targets begins, or a dispatch or copy comes first, the steps run (runtime/shaders): ao_prep.comp takes
// the scene depth to a view z at the occlusion's resolution and builds a 4-level depth-aware MIP pyramid in shared
// memory in the same dispatch, ao_src.comp (and ao_mip.comp for tail levels 4-5) takes the light target to the light
// the surfaces send out at half that resolution with coarser levels built on compute (no blits), ao.comp computes the
// occlusion (sampling mip 0 near and coarser view-z mips for far samples), ao_blur.comp averages the noise pattern out
// through a shared-memory tile and turns the visibility into the factor on the light, and ao_apply.frag scales the
// result up and multiplies the light target by it through a blend. Compute passes synchronize with narrow compute
// barriers instead of full ALL_COMMANDS barriers.
// Transparent surfaces, particles, the bloom, the tonemap and the HUD come after, untouched. The
// frame state starts over at each present (vk_ao_frame).
//
// The camera is the vertex stage's c3 block of the scene's draws (256 bytes, row-major vec4 rows: view, projection,
// view-projection, inverse view; vk_dlaa.c mv_pass): the one most draws with the scene depth bound this frame. View z
// comes from the depth through the inverse of its projection, made here in double precision, with the depth mode of
// DeviceSetDepthMode (0..1 or -1..1); view x and y come from z through the projection's scales. The scene targets are
// made at their own size whatever the output resolution or upscaling mode (resolution.c), so the pass works at the size
// of the targets it finds, ultrawide ones included: every length on screen is counted in heights of the target, and
// where aspect = wide stretches an ultrawide view over a 16:9 target, ao.comp steps by the texel's shape in view space.
// The occlusion is computed at half the target's resolution by default with a pattern that stays put, with a temporal
// upscaler too. Measured with FSR 3 in its quality mode (a 1696x954 scene for 2560x1440, a street at rest, the mean
// change of the picture from one frame to the next): 2.3 without occlusion, 2.2 at half resolution with the pattern
// fixed, 2.5 when the pattern turns every frame, 2.4 and 3.4 for the same two at the scene's full resolution, which
// also costs 2.5 ms in place of 0.9. The upscaler does not average a turning pattern out, and the blur already does.
//
// How dark it gets is fixed (AO_OPEN, AO_POWER, AO_MULTIBOUNCE, AO_THIN), the same for every player: no setting. The
// measured visibility of a surface in a street is seldom 1 (a wall 20 m away with pipes and ledges within the radius
// reads about 0.85, and a plain power of it darkened the whole picture by a fifth), so visibilities from AO_OPEN up
// count as open and stay untouched, and the rest falls off with AO_POWER: contacts and corners go dark, open walls and
// ground keep the game's light.
// The darkening was then softened, players finding it too strong where no direct light falls. Measured offline on
// three captured frames of Harmony Square: 88 to 96% of the pixels whose factor fell under 0.5 hold less light than the
// ambient bound below explains (a surface in the sun's shadow, where the game's scenery shader has already cut its
// ambient light by the sun mask, or of dark albedo), so the whole pixel takes the occlusion there, against about a
// third of it in the sun. Three changes, judged in play in Harmony Square and simulated on captured frames:
//  - AO_POWER 1.5 in place of 2: closer to the plain cosine-weighted visibility.
//  - AO_MULTIBOUNCE: ao_blur.comp lifts what is left of the ambient light by the multi-bounce fit of Jimenez et al.
//    2016 with an albedo of 0.3. The surfaces that hide the sky send some of it back even when they are darker than
//    the ambient light, which the credit of ao.comp counts as black (55 to 63% of the obstacles at the darkest pixels
//    were under the ambient light, their median at 0.84 to 0.93 of it). With the power: the pixels under 0.5 went
//    from 15.2% to 9.6% of the picture at high (9.6% to 5.8% at gi), and contacts kept 76 to 79% of their darkening.
//  - AO_THIN: ao.comp adds 4 times the square of a sample's offset along the view direction to its squared distance,
//    so that component counts sqrt(5) times its length, towards or away from the camera (1.5 m of reach become 0.67 m
//    straight along the view). The depth buffer
//    holds no thickness, so a thin open shape in front of the ground (the metal cage around a Harmony Square tree)
//    hid the sky of the grass behind it, within the whole radius, like a wall: a dark halo of 1.5 m, black where the
//    game's own foliage shadow had left the grass readable. On one captured frame there, that grass kept 89% of its
//    light at high before, 92% with the power and the multi-bounce, 97% with AO_THIN too (101% at gi), while the
//    barrier's foot along the walkway kept its darkening within a point and a seated character's contacts 96%. It
//    also weakens the darkening of a ground 0.25 to 0.75 m from a wall seen face on, by 35 to 45%. Penalising only the
//    samples on the camera's side gave the same picture (left out).
// Left out after those measurements: a plain lower strength or a floor on the factor (both took half the contacts'
// darkening for the same gain), a shorter radius (0.75 m gave the cage's halo nearly the same as AO_THIN but shortens
// the reach under cars and along walls everywhere), a raised cap on the gi bounce (g passes 1 on 2 to 25% of the
// pixels within 0.5 m of a strong source and on 4% or fewer beyond 1 m: no visible gain, and the shimmer of the probes
// gathers near light sources), the light of an obstacle under the ambient light given back to its arc (close to the
// credit counted from zero, rejected below).
//
// The fog keeps its light. The game's opaque fragment shaders end with their distance fog (ao_blur.comp has the
// formula): a colour read from a small cube map along the view direction, mixed in by the distance to the camera. That
// light is scattered in front of the surface, and it can be nearly all of a pixel: in a misty street (measured 20 m
// away) the surface gives 1.5 and the fog 16 of the pixel's 17.5. Multiplied whole, such pixels lost up to nine tenths
// of their light (38% of the picture lost more than 5%), and every distant object stood in a dark, blurred, shimmering
// stain where the mist should have been even. The fog's parameters are the fragment stage's c5 block (row 2: start, 1 /
// range, exponent, colour scale; row 4: .y and .z, a luminance threshold and the fog's factor on bright surfaces) and
// its cube map the fragment texture slot 12, the same in every opaque shader of the game: vk_ao_draw takes the pair
// most colour-writing draws of the opaque lighting bound, and ao_blur.comp computes the same fog per occlusion texel
// and applies the occlusion to the rest of the pixel only. Without a usable pair (no such block, a cube map the view
// cannot read as it is) the whole pixel is multiplied, as before.
// Live: the setting is read again whenever cfg_version moves, so the menu switches it on and off at once.
// AC_AO_DEBUG=1 (no settings row) shows the factor on the light in place of the light; AC_AO_DEBUG=2 multiplies the
// light by the share of it the occlusion acts on alone, which shows the scene with the fog computed here taken out and
// the light beyond what the sky gives too (a check of both: no mist should remain, lamps and signs should go, and
// nothing should go black); AC_AO_DEBUG=3 multiplies the whole pixel, fog
// included, to compare a scene with and without the fog kept. AC_GPU_PASSES times the pass on a row of its own ("ao").
//
// The occlusion takes only the light the sky gives, and gives back the light of what hides it. The port sees more of
// a pixel than its depth: the inputs of the game's opaque shaders, which vk_ao_draw takes from the opaque lighting's
// draws along with the fog. Their fragment stage lights a surface with
//   mask x albedo x ambient(N) + local lights + reflections + what the surface emits
// where ambient(N) is the ambient cube map (fragment texture slot 5) read along the normal near its smallest levels
// times row 1 .w of the c5 block over pi (mask is the screen-space sun mask). ao_blur.comp bounds what the sky gives a
// pixel by 0.9 x ambient(N), no albedo being higher, and takes the occlusion on that part of the pixel alone, so a lit
// sign or a surface under a lamp keeps the rest. And ao.comp gives each hidden arc back in proportion to the light of
// what hides it (ao_src.comp: the light target without the fog) over the ambient light, per colour channel, from the
// ambient light's own level up and whole at three times it (AO_CREDIT_LO, AO_CREDIT_HI): the fairing above a lit line
// on the ground keeps that line's light and colour, and the plain contact under a car stays. Counting from zero gave
// most of every contact back (the bike's underside lost its occlusion): an obstacle lit by the same sky is seen from
// its lit side, not from the side the surface faces.
// A frame without those inputs (no ambient factor in the c5 block, no ambient cube map a plain view reads) multiplies
// the whole surface instead and lets go of what glows (ao_meter.comp reads the light target's typical brightness, and
// light from AO_GLOW_LO times it up loses its occlusion), with a log line, a few times.
// Measured on an Arc 140T before AO_POWER 1.5, AO_MULTIBOUNCE and AO_THIN: 0.52 ms low and 0.72 ms high on a 1472x828
// scene (FSR 3 balanced for 2560x1440), 1.45 ms low at 2560x1440, where the whole surface multiplied took 0.36, 0.46 and
// 1.06; the light sent out is 0.15 ms of it at 1472x828. Since those three, a single run at 1472x828 under XeSS
// balanced gave 0.81 ms at high, all steps with the apply. The
// picture's change from one frame to the next in free play (Harmony Square at rest, FSR 3, three runs each) stays the
// same, 1.46 and 1.47.
// Left out after trials in play: the sun mask in the bound (it is 0 all over the game's characters, which shadow
// themselves in the shadow map and keep their ambient light regardless, so it took the occlusion off every character;
// on the ground alone it took the contact off a car in its own shadow); the light target of the frame before as the
// light sent out (it holds the neon tubes and LED panels the game draws later, but the holographic HUD too, a frame
// late); the ambient light read along the open direction (0.06 ms for no visible change in Harmony Square).
//
// The gi level runs the occlusion as high and, before its blur, the radiance cascades of vk_rc.c on the same view z and
// light sent out: the light the visible surfaces send each other at long range, g, which ao_blur.comp adds to the factor
// on the light (it can then exceed 1). Only with the game's ambient light (a frame without it is high alone, with a log
// line, a few times). vk_rc.c describes the debug views and knobs (AC_RC_LIGHT, AC_RC_APPLY, AC_RC_DEBUG). At gi only,
// ao_apply.frag also searches the 4x4 texels around a pixel whose four texels all lie on another surface, within the
// bounce's fade distance (its header says why); the other levels keep its path unchanged.
#include "vk.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ao_apply_spv.h"
#include "ao_blur_spv.h"
#include "ao_meter_spv.h"
#include "ao_mip_spv.h"
#include "ao_prep_spv.h"
#include "ao_spv.h"
#include "ao_src_spv.h"
#include "cfg.h"
#include "hdr_fullscreen_spv.h"
#include "host.h"
#include "nvn_api.h"
#include "vk_exec.h"
#include "vk_rc.h"

#define CAM_BYTES 256u        // the c3 camera block: vec4 rows 0-15
#define Z_FORMAT VK_FORMAT_R32_SFLOAT   // ao_prep.comp: view z (storage support is mandatory)
#define Z_LEVELS 4u           // mip levels of view z (ao_prep.comp builds 0..3 in one dispatch)
#define AO_RADIUS 1.5f        // world radius of the search, metres: reaches under cars and along walls
#define AO_REACH 4.0f         // the search covers at most 1/AO_REACH of the picture's height: close surfaces, close-ups
#define AO_GLOW_LO 6.0f       // without the game's ambient light: light this many times the picture's typical
#define AO_GLOW_HI 24.0f      // brightness starts to lose its occlusion, and this many times has none (ao_blur.comp)
#define AO_OPEN 0.90f         // visibility from which a surface counts as open: no darkening (ao_apply.frag)
#define AO_POWER 1.5f         // the remaining visibility to this power is the factor on the light
#define AO_MULTIBOUNCE 0.3f   // albedo of the multi-bounce fit on what is left of the ambient light (ao_blur.comp)
#define AO_THIN 4.0f          // this many times the squared offset along the view adds to a sample's squared distance
#define AO_FADE 120.0f        // the occlusion fades out between half this view distance and this one
#define MAX_APPLY 4           // apply pipelines: light target format x debug
#define N_IM 5                // view z, the occlusion, the factor, the 1x1 brightness, the stand-in cube map
#define K_FORMAT VK_FORMAT_R16G16B16A16_SFLOAT   // ao_blur.comp: the factor per channel and view z (storage mandatory)
#define FOG_BANK 5            // the fragment stage's constant bank with the fog's parameters (c5)
#define FOG_SLOT 12           // the fragment stage's texture slot of the fog's cube map
#define FOG_BYTES 80u         // rows 0-4 of the fog block (row 1 .w: the ambient light's factor times pi)
#define AMB_SLOT 5            // the fragment stage's texture slot of the ambient cube map
#define AMB_DOWN 1u           // the ambient cube map's level read, counted from its smallest (1: 2x2 texels a face)
#define SRC_LEVELS 6u         // levels of the light sent out, at most: the last one stands for 32 texels
#define AO_CREDIT_LO 1.0f     // the light of what hides a surface's sky, over the ambient light, from which the hidden
#define AO_CREDIT_HI 3.0f     // arc is given back, and from which it is given back whole (ao.comp)

struct Cam {
    uint64_t addr;
    uint32_t n;
    int have;
    float block[CAM_BYTES / 4];
};

// The fog block and cube map the opaque lighting's draws bind (vk_ao_draw).
struct Fog {
    uint64_t addr, cube;       // the block's address, the combined texture handle
    uint32_t n;
    int have;
    float block[FOG_BYTES / 4];
};

// An ambient cube map the opaque lighting's draws bind (vk_ao_draw).
struct Amb {
    uint64_t amb;              // the combined texture handle
    uint32_t n;
};

static struct {
    // settings
    uint32_t scale;            // light-target pixels per occlusion texel, each way
    int level;                 // 0 off, 1 low, 2 high, 3 gi (high and the radiance cascades, vk_rc.c)
    int debug;                 // AC_AO_DEBUG: 1 the factor alone, 2 the surface's share alone, 3 no fog kept
    int rc_view, rc_cascade;   // AC_RC_DEBUG (RC_VIEW_*), AC_RC_DEBUG_CASCADE (-1: all of them)
    int rc_light, rc_apply;    // AC_RC_LIGHT (RC_LIGHT_*), AC_RC_APPLY (0: the cascades run, nothing applied)
    int rc_temporal;           // AC_RC_TEMPORAL: g blended with last frame's (vk_rc.c); on unless set to 0
    unsigned cfg_seen;
    int cfg_read;
    // pipelines
    int tried, ok;
    VkSampler nearest, linear, trilinear;
    VkDescriptorSetLayout dsl_c, dsl_prep, dsl_src, dsl_mip, dsl_b, dsl_a;
    VkPipelineLayout lay_c, lay_prep, lay_src, lay_mip, lay_b, lay_a;
    VkPipeline comp[4];        // ao_prep, ao_meter, ao_src, ao_mip
    VkPipeline gather[2][2], blurp[2];   // ao.comp and ao_blur.comp, [1] with the game's ambient light (LIT)
    struct { VkFormat fmt; int debug; VkPipeline p; } apply[MAX_APPLY];
    int napply;
    // the images at the occlusion's resolution: view z (with Z_LEVELS mips), the occlusion, the factor on the light;
    // the 1x1 brightness; and a 1x1 cube map bound in the fog's or the ambient light's place when the frame has none
    struct { VkImage img; VmaAllocation mem; VkImageView view; } im[N_IM];
    VkImageView z_mip[Z_LEVELS];   // per-mip 1-level storage views of im[0] for ao_prep.comp
    uint32_t z_levels;
    uint32_t iw, ih;
    // the light sent out (ao_src.comp) at half the occlusion's resolution, with its levels and per-mip views
    VkImage src;
    VmaAllocation src_mem;
    VkImageView src_view, src_mip[SRC_LEVELS];
    uint32_t src_levels;
    // this frame
    VkExecTarget light, depth;  // the light target and scene depth of the last light-target pass
    int have, lin, armed, done;
    int wrote;                  // a draw of the armed pass writes colour: it is the opaque lighting (vk_ao_draw)
    struct Cam cams[4];
    struct Fog fogs[4];
    struct Amb ambs[4];
    int logged, no_cam_logs, fmt_logs;
    int fog_state, fog_logs;    // 1 with the fog kept, 2 without: a change is logged, a few times
    int light_state, light_logs;   // 1 with the game's ambient light, 2 without: alike
    int rc_state, rc_logs;      // at the gi level, 1 with the cascades, 2 high alone (no ambient light): alike
} A;

// ---------------------------------------------------------------- settings
static void read_settings(void) {
    unsigned v = cfg_version();
    if (A.cfg_read && v == A.cfg_seen) return;
    A.cfg_read = 1, A.cfg_seen = v;
    uint32_t scale = !strcmp(cfg_value("AC_AO_RESOLUTION"), "third") ? 3u : 2u;
    if (scale != A.scale) A.logged = 0;
    A.scale = scale;
    const char *q = cfg_value("AC_AO");
    int level = !strcmp(q, "gi") ? 3 : !strcmp(q, "high") ? 2 : !strcmp(q, "low") ? 1 : 0;
    const char *e = cfg_get("AC_AO_DEBUG");   // diagnostic: no settings row
    int debug = e && *e && strcmp(e, "0") ? (!strcmp(e, "2") ? 2 : !strcmp(e, "3") ? 3 : 1) : 0;
    const char *rv = cfg_get("AC_RC_DEBUG"), *rcas = cfg_get("AC_RC_DEBUG_CASCADE");   // diagnostics: no settings row
    int rc_view = !rv ? RC_VIEW_NONE : !strcmp(rv, "g") ? RC_VIEW_G : !strcmp(rv, "open") ? RC_VIEW_OPEN : RC_VIEW_NONE;
    int rc_cascade = rcas && *rcas >= '0' && *rcas <= '9' ? (int)strtol(rcas, NULL, 10) : -1;
    const char *rl = cfg_get("AC_RC_LIGHT"), *ra = cfg_get("AC_RC_APPLY");   // diagnostics: no settings row
    // zero stays as a debug knob: validate.py compares that variant (light counted from zero) with the oracle
    int rc_light = rl && !strcmp(rl, "zero") ? RC_LIGHT_ZERO : RC_LIGHT_ABOVE, rc_apply = !(ra && !strcmp(ra, "0"));
    if (level == 3 && (level != A.level || rc_light != A.rc_light || rc_apply != A.rc_apply))
        rt_log("vk: ambient occlusion gi: the bounce %s, the samples' light %s", rc_apply ? "applied" : "not applied",
               rc_light == RC_LIGHT_ZERO ? "counted from zero" : "above the sky they hide");
    if (level != 3) A.rc_state = 0;   // a later frame at gi starts its log over
    const char *rt = cfg_get("AC_RC_TEMPORAL");   // debug switch, no settings row: 0 turns the history off
    int rc_temporal = !(rt && !strcmp(rt, "0"));
    if (level == 3 && (level != A.level || rc_temporal != A.rc_temporal))
        rt_log("vk: ambient occlusion gi: the bounce %s", rc_temporal ? "blended with the last frame's" : "of this frame alone");
    A.rc_temporal = rc_temporal;
    if (level != A.level || debug != A.debug || rc_view != A.rc_view || rc_cascade != A.rc_cascade)
        rt_log("vk: ambient occlusion %s%s%s", level == 3 ? "gi" : level == 2 ? "high" : level ? "low" : "off",
               debug == 3 ? " (the fog multiplied too)" : debug == 2 ? " (debug view: the surface's share)"
                                                                      : debug ? " (debug view)" : "",
               level != 3 || !rc_view ? ""
               : rc_view == RC_VIEW_G ? (rc_cascade >= 0 ? " (debug view: g of one cascade)" : " (debug view: g)")
               : rc_cascade >= 0      ? " (debug view: the open share of one cascade)"
                                      : " (debug view: the open share)");
    A.level = level, A.debug = debug, A.rc_view = rc_view, A.rc_cascade = rc_cascade, A.rc_light = rc_light,
    A.rc_apply = rc_apply;
}

// ---------------------------------------------------------------- pipelines
static VkShaderModule module(VkDevice d, const uint32_t *code, size_t size) {
    VkShaderModuleCreateInfo mi = {.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = size, .pCode = code};
    VkShaderModule m = VK_NULL_HANDLE;
    return vkCreateShaderModule(d, &mi, NULL, &m) == VK_SUCCESS ? m : VK_NULL_HANDLE;
}

static VkDescriptorSetLayout set_layout(VkDevice d, const VkDescriptorType *types, uint32_t n, VkShaderStageFlags st) {
    VkDescriptorSetLayoutBinding b[8];
    for (uint32_t i = 0; i < n; i++)
        b[i] = (VkDescriptorSetLayoutBinding){.binding = i, .descriptorType = types[i], .descriptorCount = 1,
                                              .stageFlags = st};
    VkDescriptorSetLayoutCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
                                          .flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR,
                                          .bindingCount = n, .pBindings = b};
    VkDescriptorSetLayout l = VK_NULL_HANDLE;
    return vkCreateDescriptorSetLayout(d, &ci, NULL, &l) == VK_SUCCESS ? l : VK_NULL_HANDLE;
}

static VkPipelineLayout pipe_layout(VkDevice d, VkDescriptorSetLayout *dsl, VkShaderStageFlags st, uint32_t pc) {
    VkPushConstantRange pr = {st, 0, pc};
    VkPipelineLayoutCreateInfo li = {.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1,
                                     .pSetLayouts = dsl, .pushConstantRangeCount = 1, .pPushConstantRanges = &pr};
    VkPipelineLayout l = VK_NULL_HANDLE;
    return vkCreatePipelineLayout(d, &li, NULL, &l) == VK_SUCCESS ? l : VK_NULL_HANDLE;
}

// A compute pipeline of one of the steps; lit: the LIT specialization constant of ao.comp and ao_blur.comp.
static VkPipeline comp_pipeline_variant(const uint32_t *code, size_t size, VkPipelineLayout lay, int lit, int high) {
    VkDevice d = vk_ctx()->device;
    VkShaderModule m = module(d, code, size);
    VkBool32 values[] = {lit != 0, high > 0};
    VkSpecializationMapEntry entries[] = {{0, 0, sizeof(VkBool32)}, {1, sizeof(VkBool32), sizeof(VkBool32)}};
    VkSpecializationInfo sp = {high >= 0 ? 2u : 1u, entries, sizeof values, values};
    VkComputePipelineCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
                                      .stage = {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                                                .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = m, .pName = "main",
                                                .pSpecializationInfo = &sp},
                                      .layout = lay};
    VkPipeline p = VK_NULL_HANDLE;
    VkResult r = m ? vkCreateComputePipelines(d, VK_NULL_HANDLE, 1, &ci, NULL, &p) : VK_ERROR_UNKNOWN;
    if (m) vkDestroyShaderModule(d, m, NULL);
    return r == VK_SUCCESS ? p : VK_NULL_HANDLE;
}

static VkPipeline comp_pipeline(const uint32_t *code, size_t size, VkPipelineLayout lay, int lit) {
    return comp_pipeline_variant(code, size, lay, lit, -1);
}

static int init(void) {
    A.tried = 1;
    VkCtx *c = vk_ctx();
    VkDevice d = c->device;
    if (!vk_pipeline_push_fn()) {
        rt_log("vk: ambient occlusion off: no push descriptors");
        return 0;
    }
    VkSamplerCreateInfo si = {.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO, .magFilter = VK_FILTER_NEAREST,
                              .minFilter = VK_FILTER_NEAREST, .mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST,
                              .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                              .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                              .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, .maxLod = 0};
    VkSamplerCreateInfo sl = si;
    sl.magFilter = sl.minFilter = VK_FILTER_LINEAR;   // the light target, for the brightness (R11G11B10F and RGBA16F filter)
    VkSamplerCreateInfo st = sl;                      // the light sent out, between its levels (RGBA16F filters)
    st.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR, st.maxLod = VK_LOD_CLAMP_NONE;
    const VkDescriptorType S = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, I = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    const VkDescriptorType tc[2] = {S, I}, tp[5] = {S, I, I, I, I}, ts[7] = {S, S, S, I, I, I, I},
                           tm[3] = {S, I, I}, tb[6] = {S, I, S, S, S, S}, ta[2] = {S, S};
    if (vkCreateSampler(d, &si, NULL, &A.nearest) != VK_SUCCESS || vkCreateSampler(d, &sl, NULL, &A.linear) != VK_SUCCESS ||
        vkCreateSampler(d, &st, NULL, &A.trilinear) != VK_SUCCESS ||
        !(A.dsl_c = set_layout(d, tc, 2, VK_SHADER_STAGE_COMPUTE_BIT)) ||
        !(A.dsl_prep = set_layout(d, tp, 5, VK_SHADER_STAGE_COMPUTE_BIT)) ||
        !(A.dsl_src = set_layout(d, ts, 7, VK_SHADER_STAGE_COMPUTE_BIT)) ||
        !(A.dsl_mip = set_layout(d, tm, 3, VK_SHADER_STAGE_COMPUTE_BIT)) ||
        !(A.dsl_b = set_layout(d, tb, 6, VK_SHADER_STAGE_COMPUTE_BIT)) ||
        !(A.dsl_a = set_layout(d, ta, 2, VK_SHADER_STAGE_FRAGMENT_BIT)) ||
        !(A.lay_c = pipe_layout(d, &A.dsl_c, VK_SHADER_STAGE_COMPUTE_BIT, 64)) ||
        !(A.lay_prep = pipe_layout(d, &A.dsl_prep, VK_SHADER_STAGE_COMPUTE_BIT, 64)) ||
        !(A.lay_src = pipe_layout(d, &A.dsl_src, VK_SHADER_STAGE_COMPUTE_BIT, 128)) ||
        !(A.lay_mip = pipe_layout(d, &A.dsl_mip, VK_SHADER_STAGE_COMPUTE_BIT, 16)) ||
        !(A.lay_b = pipe_layout(d, &A.dsl_b, VK_SHADER_STAGE_COMPUTE_BIT, 128)) ||
        !(A.lay_a = pipe_layout(d, &A.dsl_a, VK_SHADER_STAGE_FRAGMENT_BIT, 64))) {
        rt_log("vk: ambient occlusion off: its pipeline layouts could not be created");
        return 0;
    }
    A.comp[0] = comp_pipeline(ao_prep_spv, sizeof ao_prep_spv, A.lay_prep, 0);
    A.comp[1] = comp_pipeline(ao_meter_spv, sizeof ao_meter_spv, A.lay_c, 0);
    A.comp[2] = comp_pipeline(ao_src_spv, sizeof ao_src_spv, A.lay_src, 0);
    A.comp[3] = comp_pipeline(ao_mip_spv, sizeof ao_mip_spv, A.lay_mip, 0);
    for (int i = 0; i < 2; i++) {
        for (int high = 0; high <= 1; high++)
            A.gather[i][high] = comp_pipeline_variant(ao_spv, sizeof ao_spv, A.lay_b, i, high);
        A.blurp[i] = comp_pipeline(ao_blur_spv, sizeof ao_blur_spv, A.lay_b, i);
    }
    if (!A.comp[0] || !A.comp[1] || !A.comp[2] || !A.comp[3] || !A.gather[0][0] || !A.gather[0][1] ||
        !A.gather[1][0] || !A.gather[1][1] || !A.blurp[0] || !A.blurp[1]) {
        rt_log("vk: ambient occlusion off: its compute pipelines could not be created");
        return 0;
    }
    return A.ok = 1;
}

// The apply pipeline for a light target format: a multiplying blend (target = target x output), or none in debug.
static VkPipeline apply_pipeline(VkFormat fmt, int debug) {
    for (int i = 0; i < A.napply; i++)
        if (A.apply[i].fmt == fmt && A.apply[i].debug == debug) return A.apply[i].p;
    if (A.napply == MAX_APPLY) return VK_NULL_HANDLE;
    VkCtx *c = vk_ctx();
    VkFormatProperties fp;
    vkGetPhysicalDeviceFormatProperties(c->phys, fmt, &fp);
    if (!debug && !(fp.optimalTilingFeatures & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT)) {
        if (A.fmt_logs++ < 4) rt_log("vk: ambient occlusion: the device cannot blend into format %d: skipped", (int)fmt);
        return VK_NULL_HANDLE;
    }
    VkShaderModule vs = module(c->device, hdr_fullscreen_spv, sizeof hdr_fullscreen_spv),
                   fs = module(c->device, ao_apply_spv, sizeof ao_apply_spv);
    VkPipelineShaderStageCreateInfo st[2] = {
        {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT, .module = vs,
         .pName = "main"},
        {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_FRAGMENT_BIT, .module = fs,
         .pName = "main"}};
    VkPipelineVertexInputStateCreateInfo vi = {.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo ia = {.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
                                                 .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST};
    VkPipelineViewportStateCreateInfo vp = {.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
                                            .viewportCount = 1, .scissorCount = 1};
    VkPipelineRasterizationStateCreateInfo rs = {.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
                                                 .polygonMode = VK_POLYGON_MODE_FILL, .cullMode = VK_CULL_MODE_NONE,
                                                 .lineWidth = 1.0f};
    VkPipelineMultisampleStateCreateInfo ms = {.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
                                               .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT};
    VkPipelineColorBlendAttachmentState ba = {
        .blendEnable = debug ? VK_FALSE : VK_TRUE, .srcColorBlendFactor = VK_BLEND_FACTOR_ZERO,
        .dstColorBlendFactor = VK_BLEND_FACTOR_SRC_COLOR, .colorBlendOp = VK_BLEND_OP_ADD,
        .srcAlphaBlendFactor = VK_BLEND_FACTOR_ZERO, .dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE,
        .alphaBlendOp = VK_BLEND_OP_ADD,
        .colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT};
    VkPipelineColorBlendStateCreateInfo cb = {.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
                                              .attachmentCount = 1, .pAttachments = &ba};
    VkDynamicState dyn[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo ds = {.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
                                           .dynamicStateCount = 2, .pDynamicStates = dyn};
    VkPipelineRenderingCreateInfo ri = {.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO,
                                        .colorAttachmentCount = 1, .pColorAttachmentFormats = &fmt};
    VkGraphicsPipelineCreateInfo gi = {.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .pNext = &ri,
                                       .stageCount = 2, .pStages = st, .pVertexInputState = &vi,
                                       .pInputAssemblyState = &ia, .pViewportState = &vp, .pRasterizationState = &rs,
                                       .pMultisampleState = &ms, .pColorBlendState = &cb, .pDynamicState = &ds,
                                       .layout = A.lay_a};
    VkPipeline p = VK_NULL_HANDLE;
    VkResult r = vs && fs ? vkCreateGraphicsPipelines(c->device, VK_NULL_HANDLE, 1, &gi, NULL, &p) : VK_ERROR_UNKNOWN;
    if (vs) vkDestroyShaderModule(c->device, vs, NULL);
    if (fs) vkDestroyShaderModule(c->device, fs, NULL);
    if (r != VK_SUCCESS) {
        if (A.fmt_logs++ < 4) rt_log("vk: ambient occlusion: no apply pipeline for format %d: skipped", (int)fmt);
        return VK_NULL_HANDLE;
    }
    A.apply[A.napply].fmt = fmt, A.apply[A.napply].debug = debug, A.apply[A.napply++].p = p;
    return p;
}

// deferred: through vk_memory.c's deferred destruction (submissions in flight may still use them); else at once (the
// device is idle).
static void free_images(int deferred) {
    VkCtx *c = vk_ctx();
    for (uint32_t k = 0; k < Z_LEVELS; k++) {
        if (A.z_mip[k] && A.z_mip[k] != A.im[0].view) {
            if (deferred) vk_defer_view(A.z_mip[k]);
            else vkDestroyImageView(c->device, A.z_mip[k], NULL);
        }
        A.z_mip[k] = VK_NULL_HANDLE;
    }
    A.z_levels = 0;
    for (int i = 0; i < N_IM; i++) {
        if (deferred) {
            vk_defer_view(A.im[i].view);
            if (A.im[i].img) vk_defer_image(A.im[i].img, A.im[i].mem);
        } else {
            if (A.im[i].view) vkDestroyImageView(c->device, A.im[i].view, NULL);
            if (A.im[i].img) vmaDestroyImage(c->vma, A.im[i].img, A.im[i].mem);
        }
        A.im[i].img = VK_NULL_HANDLE, A.im[i].view = VK_NULL_HANDLE, A.im[i].mem = NULL;
    }
    for (uint32_t k = 0; k < SRC_LEVELS; k++) {
        if (A.src_mip[k] && A.src_mip[k] != A.src_view) {
            if (deferred) vk_defer_view(A.src_mip[k]);
            else vkDestroyImageView(c->device, A.src_mip[k], NULL);
        }
        A.src_mip[k] = VK_NULL_HANDLE;
    }
    if (deferred) {
        vk_defer_view(A.src_view);
        if (A.src) vk_defer_image(A.src, A.src_mem);
    } else {
        if (A.src_view) vkDestroyImageView(c->device, A.src_view, NULL);
        if (A.src) vmaDestroyImage(c->vma, A.src, A.src_mem);
    }
    A.src = VK_NULL_HANDLE, A.src_view = VK_NULL_HANDLE, A.src_mem = NULL;
    A.src_levels = 0;
    A.iw = A.ih = 0;
}

// The light sent out for an occlusion of w x h: 2x2 occlusion texels a texel, with coarser levels built on compute.
static int ensure_src(VkCommandBuffer cb, uint32_t w, uint32_t h) {
    VkCtx *c = vk_ctx();
    uint32_t sw = (w + 1) / 2, sh = (h + 1) / 2, lv = 1;
    while (lv < SRC_LEVELS && (sw >> lv) >= 4 && (sh >> lv) >= 4) lv++;
    A.src_levels = lv;
    VkImageCreateInfo ii = {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D,
                            .format = K_FORMAT, .extent = {sw, sh, 1}, .mipLevels = lv, .arrayLayers = 1,
                            .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL,
                            .usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                            .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED};
    VmaAllocationCreateInfo ai = {.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE};
    if (vmaCreateImage(c->vma, &ii, &ai, &A.src, &A.src_mem, NULL) != VK_SUCCESS) {
        A.src = VK_NULL_HANDLE;
        return 0;
    }
    VkImageViewCreateInfo vi = {.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = A.src,
                                .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = K_FORMAT,
                                .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, lv, 0, 1}};
    if (vkCreateImageView(c->device, &vi, NULL, &A.src_view) != VK_SUCCESS) {
        A.src_view = VK_NULL_HANDLE;
        free_images(1);
        return 0;
    }
    if (lv == 1) {
        A.src_mip[0] = A.src_view;
    } else {
        vi.subresourceRange.levelCount = 1;
        for (uint32_t k = 0; k < lv; k++) {
            vi.subresourceRange.baseMipLevel = k;
            if (vkCreateImageView(c->device, &vi, NULL, &A.src_mip[k]) != VK_SUCCESS) {
                A.src_mip[k] = VK_NULL_HANDLE;
                free_images(1);
                return 0;
            }
        }
    }
    VkImageMemoryBarrier2 ib = {.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
                                .srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                                .dstStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                                .dstAccessMask = VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT | VK_ACCESS_2_SHADER_SAMPLED_READ_BIT,
                                .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED, .newLayout = VK_IMAGE_LAYOUT_GENERAL,
                                .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .image = A.src,
                                .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, lv, 0, 1}};
    VkDependencyInfo di = {.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .imageMemoryBarrierCount = 1,
                           .pImageMemoryBarriers = &ib};
    vkCmdPipelineBarrier2(cb, &di);
    return 1;
}

// The occlusion's images at w x h, the 1x1 brightness, the stand-in cube map and the light sent out; a new size
// retires the old ones. New images go to GENERAL, the layout every image of the back end is kept in.
static int ensure_images(VkCommandBuffer cb, uint32_t w, uint32_t h) {
    if (A.im[0].img && A.iw == w && A.ih == h) return 1;
    VkCtx *c = vk_ctx();
    if (A.im[0].img) free_images(1);
    if (!ensure_src(cb, w, h)) return 0;
    uint32_t zlv = 1;
    while (zlv < Z_LEVELS && (w >> zlv) >= 4 && (h >> zlv) >= 4) zlv++;
    A.z_levels = zlv;
    VkImageMemoryBarrier2 ib[N_IM];
    for (int i = 0; i < N_IM; i++) {
        int one = i >= 3, cube = i == 4;
        uint32_t layers = cube ? 6 : 1, mips = i == 0 ? zlv : 1;
        VkFormat f = cube ? VK_FORMAT_R8G8B8A8_UNORM : i == 0 || i == 3 ? Z_FORMAT : K_FORMAT;
        VkImageCreateInfo ii = {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
                                .flags = cube ? VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT : 0, .imageType = VK_IMAGE_TYPE_2D,
                                .format = f, .extent = {one ? 1 : w, one ? 1 : h, 1}, .mipLevels = mips,
                                .arrayLayers = layers, .samples = VK_SAMPLE_COUNT_1_BIT,
                                .tiling = VK_IMAGE_TILING_OPTIMAL,
                                .usage = cube ? VK_IMAGE_USAGE_SAMPLED_BIT
                                              : VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                                .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED};
        VmaAllocationCreateInfo ai = {.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE};
        if (vmaCreateImage(c->vma, &ii, &ai, &A.im[i].img, &A.im[i].mem, NULL) != VK_SUCCESS) {
            A.im[i].img = VK_NULL_HANDLE;
            free_images(1);
            return 0;
        }
        VkImageViewCreateInfo vi = {.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = A.im[i].img,
                                    .viewType = cube ? VK_IMAGE_VIEW_TYPE_CUBE : VK_IMAGE_VIEW_TYPE_2D, .format = f,
                                    .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, mips, 0, layers}};
        if (vkCreateImageView(c->device, &vi, NULL, &A.im[i].view) != VK_SUCCESS) {
            A.im[i].view = VK_NULL_HANDLE;
            free_images(1);
            return 0;
        }
        if (i == 0) {
            if (zlv == 1) {
                A.z_mip[0] = A.im[0].view;
            } else {
                vi.subresourceRange.levelCount = 1;
                for (uint32_t k = 0; k < zlv; k++) {
                    vi.subresourceRange.baseMipLevel = k;
                    if (vkCreateImageView(c->device, &vi, NULL, &A.z_mip[k]) != VK_SUCCESS) {
                        A.z_mip[k] = VK_NULL_HANDLE;
                        free_images(1);
                        return 0;
                    }
                }
            }
        }
        ib[i] = (VkImageMemoryBarrier2){.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
                                        .srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                                        .dstStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                                        .dstAccessMask = VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT | VK_ACCESS_2_SHADER_SAMPLED_READ_BIT,
                                        .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED, .newLayout = VK_IMAGE_LAYOUT_GENERAL,
                                        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .image = A.im[i].img,
                                        .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, mips, 0, layers}};
    }
    VkDependencyInfo di = {.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .imageMemoryBarrierCount = N_IM,
                           .pImageMemoryBarriers = ib};
    vkCmdPipelineBarrier2(cb, &di);
    A.iw = w, A.ih = h;
    return 1;
}

static void comp_barrier(VkCommandBuffer cb) {
    VkMemoryBarrier2 mb = {.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2,
                           .srcStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                           .srcAccessMask = VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
                           .dstStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                           .dstAccessMask = VK_ACCESS_2_SHADER_SAMPLED_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_READ_BIT |
                                            VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT};
    VkDependencyInfo di = {.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .memoryBarrierCount = 1, .pMemoryBarriers = &mb};
    vkCmdPipelineBarrier2(cb, &di);
}

static void comp_to_frag_barrier(VkCommandBuffer cb) {
    VkMemoryBarrier2 mb = {.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2,
                           .srcStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                           .srcAccessMask = VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
                           .dstStageMask = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                           .dstAccessMask = VK_ACCESS_2_SHADER_SAMPLED_READ_BIT};
    VkDependencyInfo di = {.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .memoryBarrierCount = 1, .pMemoryBarriers = &mb};
    vkCmdPipelineBarrier2(cb, &di);
}

static void full_barrier(VkCommandBuffer cb) {
    VkMemoryBarrier2 mb = {.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2,
                           .srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                           .srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT,
                           .dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                           .dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT};
    VkDependencyInfo di = {.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .memoryBarrierCount = 1, .pMemoryBarriers = &mb};
    vkCmdPipelineBarrier2(cb, &di);
}

// 4x4 inverse by Gauss-Jordan with partial pivoting, row-major, in double precision. 0: singular.
static int inv4(const double m[16], double o[16]) {
    double a[4][8];
    for (int r = 0; r < 4; r++)
        for (int k = 0; k < 8; k++) a[r][k] = k < 4 ? m[r * 4 + k] : (k - 4 == r);
    for (int col = 0; col < 4; col++) {
        int piv = col;
        for (int r = col + 1; r < 4; r++)
            if (fabs(a[r][col]) > fabs(a[piv][col])) piv = r;
        if (fabs(a[piv][col]) < 1e-300) return 0;
        for (int k = 0; k < 8; k++) {
            double t = a[col][k];
            a[col][k] = a[piv][k], a[piv][k] = t;
        }
        double d = a[col][col];
        for (int k = 0; k < 8; k++) a[col][k] /= d;
        for (int r = 0; r < 4; r++)
            if (r != col) {
                double f = a[r][col];
                for (int k = 0; k < 8; k++) a[r][k] -= f * a[col][k];
            }
    }
    for (int r = 0; r < 4; r++)
        for (int k = 0; k < 4; k++) o[r * 4 + k] = a[r][k + 4];
    return 1;
}

// This frame's camera: the block most scene draws bound. NULL: none seen.
static const float *frame_camera(void) {
    const struct Cam *best = NULL;
    for (int i = 0; i < 4; i++)
        if (A.cams[i].have && (!best || A.cams[i].n > best->n)) best = &A.cams[i];
    return best ? best->block : NULL;
}

// This frame's c5 block: the one, with its fog cube map, that most colour-writing draws of the opaque lighting bound.
// NULL: none seen.
static const struct Fog *frame_c5(void) {
    const struct Fog *best = NULL;
    for (int i = 0; i < 4; i++)
        if (A.fogs[i].have && (!best || A.fogs[i].n > best->n)) best = &A.fogs[i];
    return best;
}

static const uint8_t plain_swz[4] = {NVN_TEXTURE_SWIZZLE_R, NVN_TEXTURE_SWIZZLE_G, NVN_TEXTURE_SWIZZLE_B,
                                     NVN_TEXTURE_SWIZZLE_A};

// A cube map of the game's that a plain view reads as the game's shaders do: no channel remap, which a sampled view
// of the game's would apply, and no format or layer change in the slot's own view.
static const VkTexImage *plain_cube(uint64_t handle) {
    view_t v;
    int hv = 0;
    const VkTexImage *t = handle ? vk_texture_by_id(NVN_HANDLE_TEX(handle), &v, &hv) : NULL;
    if (!t || t->type != VK_IMAGE_TYPE_2D || t->layers < 6 || t->samples > 1 || t->alpha_one || t->chan[0] ||
        (t->view_type != VK_IMAGE_VIEW_TYPE_CUBE && t->view_type != VK_IMAGE_VIEW_TYPE_CUBE_ARRAY) ||
        !(t->aspect & VK_IMAGE_ASPECT_COLOR_BIT) || memcmp(hv && v.set_swizzle ? v.swz : t->swz, plain_swz, 4) ||
        (hv && (v.set_format || (v.set_layers && v.min_layer))))
        return NULL;
    return t;
}

// This frame's fog: the c5 block when it reads as fog parameters and its cube map can be sampled through a plain view.
// *view: the cube map's view. NULL: none, the occlusion multiplies the whole pixel.
static const struct Fog *frame_fog(const struct Fog *best, VkImageView *view) {
    if (!best) return NULL;
    // row 2: start, 1 / range, exponent, colour scale; row 4: -, luminance threshold, factor on bright surfaces
    const float *r2 = best->block + 8, *r4 = best->block + 16;
    if (!(isfinite(r2[0]) && r2[1] > 0 && isfinite(r2[1]) && r2[2] > 0 && r2[2] < 64 && r2[3] > 0 && isfinite(r2[3]) &&
          isfinite(r4[1]) && isfinite(r4[2])))
        return NULL;
    const VkTexImage *t = plain_cube(best->cube);
    if (!t) return NULL;
    *view = vk_exec_target_view(t, t->format, VK_IMAGE_VIEW_TYPE_CUBE, VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 6, 0);
    return best;
}

// What the game's opaque shaders make their ambient light from.
struct Game {
    VkImageView amb;           // one coarse level of the ambient cube map
    float factor;              // ambient = factor x cube map along the normal
    uint32_t amb_size, amb_level, amb_levels;
};

// This frame's ambient light: row 1 .w of the c5 block, and the ambient cube map most colour-writing draws of the
// opaque lighting bound (fragment texture slot 5). The game's environment shader reads the cube map along the normal
// at level 7 - 7 x (a term of its environment BRDF table), near its smallest levels for a matt surface: one level is
// read here, AMB_DOWN above the smallest. 0 with *why: the frame lacks one of them, and the whole surface takes the
// occlusion.
static int frame_light(const struct Fog *c5, struct Game *g, const char **why) {
    memset(g, 0, sizeof *g);
    if (!c5) return *why = "no c5 block", 0;
    float fac = c5->block[7];
    if (!(isfinite(fac) && fac > 0 && fac < 1e4f)) return *why = "row 1 of the c5 block does not read as an ambient factor", 0;
    const struct Amb *best = NULL;
    for (int i = 0; i < 4; i++)
        if (A.ambs[i].n && (!best || A.ambs[i].n > best->n)) best = &A.ambs[i];
    if (!best) return *why = "no draw with an ambient cube map", 0;
    const VkTexImage *t = plain_cube(best->amb);
    if (!t) return *why = "the ambient cube map cannot be read through a plain view", 0;
    uint32_t lv = t->levels > AMB_DOWN ? t->levels - 1 - AMB_DOWN : 0;
    g->amb = vk_exec_target_view(t, t->format, VK_IMAGE_VIEW_TYPE_CUBE, VK_IMAGE_ASPECT_COLOR_BIT, lv, 0, 6, 0);
    g->amb_size = t->width, g->amb_level = lv, g->amb_levels = t->levels;
    g->factor = fac / 3.14159265f;
    return 1;
}

// A perspective projection (row-major) as ao.comp needs it: clip w a multiple of view z, and clip x and y depending on
// their own coordinate and z alone (an off-centre frustum included), so view x and y follow from z and the scales.
static int plain_perspective(const double p[16]) {
    double ws = p[14];
    for (int i = 0; i < 16; i++)
        if (!isfinite(p[i])) return 0;
    return fabs(p[0]) > 1e-6 && fabs(p[5]) > 1e-6 && fabs(ws) > 1e-9 && fabs(p[12]) <= 1e-6 * fabs(ws) &&
           fabs(p[13]) <= 1e-6 * fabs(ws) && fabs(p[15]) <= 1e-6 * fabs(ws) && fabs(p[1]) <= 1e-6 * fabs(p[0]) &&
           fabs(p[3]) <= 1e-6 && fabs(p[4]) <= 1e-6 * fabs(p[5]) && fabs(p[7]) <= 1e-6;
}

// ---------------------------------------------------------------- the pass
// ao_blur.comp's constants (ao_src.comp reads the same).
typedef struct {
    float glow[4], curve[4], ndc_to_view[4], size[4], world[3][4], fog[4];
} BlurPush;

#define W_IMG(b, t, info) \
    {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstBinding = b, .descriptorCount = 1, .descriptorType = t, \
     .pImageInfo = info}

// One compute step of gx x gy groups through an arbitrary compute pipeline layout.
static void dispatch_lay(VkExec *ex, int n, VkPipeline pipe, VkPipelineLayout lay, const VkWriteDescriptorSet *w,
                         uint32_t nw, const void *pc, uint32_t pc_size, uint32_t gx, uint32_t gy, int bar) {
    VkCommandBuffer cb = ex->cb;
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pipe);
    rec_push(vk_pipeline_push_fn(), cb, VK_PIPELINE_BIND_POINT_COMPUTE, lay, 0, nw, w);
    if (pc_size) vkCmdPushConstants(cb, lay, VK_SHADER_STAGE_COMPUTE_BIT, 0, pc_size, pc);
    vkCmdDispatch(cb, gx, gy, 1);
    if (bar == 1) comp_barrier(cb);
    else if (bar == 2) comp_to_frag_barrier(cb);
    if (n && vk_gpuprof_on()) vk_gpuprof_mark(ex, 6, (uint64_t)n);
}

// One compute step of gx x gy groups through lay_b with a compute-to-compute barrier; n as for AC_GPU_PASSES.
static void dispatch(VkExec *ex, int n, VkPipeline pipe, const VkWriteDescriptorSet *w, uint32_t nw, const void *pc,
                     uint32_t pc_size, uint32_t gx, uint32_t gy) {
    dispatch_lay(ex, n, pipe, A.lay_b, w, nw, pc, pc_size, gx, gy, 1);
}

// What vk_rc.c borrows (vk_rc.h).
VkPipeline vk_ao_comp_pipeline(const uint32_t *code, size_t size, VkPipelineLayout lay, int lit) {
    return comp_pipeline(code, size, lay, lit);
}

void vk_ao_dispatch(VkExec *ex, int n, VkPipeline pipe, const VkWriteDescriptorSet *w, uint32_t nw, const void *pc,
                    uint32_t pc_size, uint32_t gx, uint32_t gy) {
    dispatch(ex, n, pipe, w, nw, pc, pc_size, gx, gy);
}

static void run(VkExec *ex) {
    A.armed = 0, A.done = 1;
    if (!A.tried && !init()) return;
    if (!A.ok) return;
    const float *cam = frame_camera();
    double pj[16], inv[16];
    for (int i = 0; i < 16; i++) pj[i] = cam ? cam[16 + i] : 0;
    if (!cam || !plain_perspective(pj) || !inv4(pj, inv)) {
        if (A.no_cam_logs++ < 4)
            rt_log("vk: ambient occlusion: %s this frame: skipped", cam ? "no perspective projection" : "no camera block");
        return;
    }
    const VkExecTarget *t = &A.light, *z = &A.depth;
    uint32_t w = t->width, h = t->height, sc = A.scale;
    uint32_t hw = (w + sc - 1) / sc, hh = (h + sc - 1) / sc, gx = (hw + 7) / 8, gy = (hh + 7) / 8;
    VkPipeline ap = apply_pipeline(t->format, A.debug == 1);
    if (!ap) return;
    // the cascades' debug views go through the apply with its blend off
    VkPipeline ap_view = A.level == 3 && A.rc_view ? apply_pipeline(t->format, 1) : VK_NULL_HANDLE;
    vk_exec_barrier(ex, VK_BAR_HOST);   // ends the open pass; what drew the scene is done, feedback-layout targets back in GENERAL
    VkCommandBuffer cb = ex->cb;
    if (!ensure_images(cb, hw, hh)) {
        if (A.fmt_logs++ < 4) rt_log("vk: ambient occlusion: its %ux%u images could not be created", hw, hh);
        return;
    }
    VkImageView zv = vk_exec_target_view(z->img, z->format, VK_IMAGE_VIEW_TYPE_2D, VK_IMAGE_ASPECT_DEPTH_BIT, z->level,
                                         z->base_layer, 1, 0);
    VkImageView cv = vk_exec_target_view(t->img, t->format, VK_IMAGE_VIEW_TYPE_2D, VK_IMAGE_ASPECT_COLOR_BIT, t->level,
                                         t->base_layer, 1, 0);
    if (!zv || !cv) return;
    if (!A.logged) {
        A.logged = 1;
        rt_log("vk: ambient occlusion on a %ux%u scene (format %d), %ux%u occlusion, projection y scale %.3f", w, h,
               (int)t->format, hw, hh, pj[5]);
    }
    // the game's fog and ambient light (frame_fog, frame_light)
    VkImageView fog_view = VK_NULL_HANDLE;
    const struct Fog *c5 = frame_c5();
    const struct Fog *fog = A.debug == 3 ? NULL : frame_fog(c5, &fog_view);
    struct Game gm;
    const char *why = "";
    int lit = frame_light(c5, &gm, &why);
    if (lit + 1 != A.light_state && A.light_logs < 12) {
        A.light_logs++;
        if (lit)
            rt_log("vk: ambient occlusion: ambient factor %.3f, ambient cube map %u wide read at level %u of %u",
                   gm.factor, gm.amb_size, gm.amb_level, gm.amb_levels);
        else rt_log("vk: ambient occlusion: no ambient light this frame (%s): the whole surface takes it", why);
    }
    A.light_state = lit + 1;
    float depth_mode = nvn_depth_minus_w() ? 1.0f : 0.0f;
    struct { float inv2[4], inv3[4], size[4], extra[4]; } pz = {
        .size = {(float)w, (float)h, depth_mode, (float)sc},
        .extra = {1.0f / (float)w, 1.0f / (float)h, (float)A.z_levels, 0}};
    for (int i = 0; i < 4; i++) pz.inv2[i] = (float)inv[8 + i], pz.inv3[i] = (float)inv[12 + i];
    // ao.comp's constants. Clip x = p00 x + p02 z and clip w = p32 z give view x = z (ndc.x p32 / p00 - p02 / p00); y
    // alike. Fold window -> ndc -> view into linear FMA coefficients for ao.comp.
    double ws = pj[14];
    float n2v[4] = {(float)(ws / pj[0]), (float)(-pj[2] / pj[0]), (float)(ws / pj[5]), (float)(-pj[6] / pj[5])};
    float aspect = (float)(fabs(pj[5]) * hh / (fabs(pj[0]) * hw));
    struct { float win_to_view[4], size[4], radius[4], steps[4], lit[4], world[3][4]; } pa = {
        {2.0f * n2v[0] / (float)hw, -2.0f * n2v[2] / (float)hh, n2v[1] - n2v[0], n2v[3] + n2v[2]},
        {(float)hw, (float)hh, 1.0f / aspect, (float)(A.z_levels - 1)},
        {AO_RADIUS, (float)(fabs(pj[5]) * 0.5 * hh / fabs(ws)), (float)hh / AO_REACH, AO_FADE},
        {0, 0, AO_THIN, 0},
        {gm.factor, (float)(A.src_levels - 1), AO_CREDIT_LO, 1.0f / (AO_CREDIT_HI - AO_CREDIT_LO)}};
    for (int r = 0; r < 3; r++)   // the inverse view's rotation: rows 12-14 of the camera block
        for (int k = 0; k < 3; k++) pa.world[r][k] = cam[48 + 4 * r + k];
    // ao_blur.comp's and ao_src.comp's, which leave the game's fog its light (frame_fog)
    BlurPush pb = {.glow = {(float)sc, AO_GLOW_LO, AO_GLOW_HI, fog ? 1.0f : 0.0f},
                   .curve = {AO_OPEN, AO_POWER, A.debug == 2 ? 2.0f : AO_MULTIBOUNCE, gm.factor},
                   .size = {(float)w, (float)h, fog ? fog->block[17] : 0, fog ? fog->block[18] : 1.0f}};
    memcpy(pb.ndc_to_view, n2v, sizeof pb.ndc_to_view);
    memcpy(pb.world, pa.world, sizeof pb.world);
    if (fog) memcpy(pb.fog, fog->block + 8, sizeof pb.fog);
    int fog_state = fog ? 1 : 2;
    if (A.fog_state != fog_state && A.fog_logs < 6) {
        A.fog_logs++;
        if (fog)
            rt_log("vk: ambient occlusion: the fog keeps its light (start %.1f, range %.0f, exponent %.2f, scale %.0f)",
                   pb.fog[0], 1.0 / pb.fog[1], pb.fog[2], pb.fog[3]);
        else rt_log("vk: ambient occlusion: no fog parameters this frame: the whole pixel is multiplied");
    }
    A.fog_state = fog_state;
    const VkDescriptorType S = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, I = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    VkDescriptorImageInfo depth_in = {A.nearest, zv, VK_IMAGE_LAYOUT_GENERAL},
                          z_in = {A.nearest, A.im[0].view, VK_IMAGE_LAYOUT_GENERAL},
                          light_in = {A.linear, cv, VK_IMAGE_LAYOUT_GENERAL},
                          mean_in = {A.nearest, A.im[3].view, VK_IMAGE_LAYOUT_GENERAL},
                          mean_out = {VK_NULL_HANDLE, A.im[3].view, VK_IMAGE_LAYOUT_GENERAL},
                          fog_in = {A.linear, fog ? fog_view : A.im[4].view, VK_IMAGE_LAYOUT_GENERAL},
                          amb_in = {A.linear, lit ? gm.amb : A.im[4].view, VK_IMAGE_LAYOUT_GENERAL},
                          src_in = {A.trilinear, A.src_view, VK_IMAGE_LAYOUT_GENERAL},
                          occ_out = {VK_NULL_HANDLE, A.im[1].view, VK_IMAGE_LAYOUT_GENERAL},
                          occ_in = {A.nearest, A.im[1].view, VK_IMAGE_LAYOUT_GENERAL},
                          k_out = {VK_NULL_HANDLE, A.im[2].view, VK_IMAGE_LAYOUT_GENERAL},
                          a2_in = {A.nearest, A.im[2].view, VK_IMAGE_LAYOUT_GENERAL};
    VkDescriptorImageInfo zm[Z_LEVELS];
    for (uint32_t k = 0; k < Z_LEVELS; k++)
        zm[k] = (VkDescriptorImageInfo){VK_NULL_HANDLE, k < A.z_levels ? A.z_mip[k] : A.z_mip[0], VK_IMAGE_LAYOUT_GENERAL};
    // 1: view z and its 4-level depth-aware MIP pyramid in one dispatch; when !lit, ao_meter overlaps with ao_prep
    // (note: in AC_GPU_PASSES, ao_meter is therefore counted with step 1 rather than step 3)
    if (!lit) {
        VkWriteDescriptorSet wm[2] = {W_IMG(0, S, &light_in), W_IMG(1, I, &mean_out)};
        dispatch_lay(ex, 0, A.comp[1], A.lay_c, wm, 2, NULL, 0, 1, 1, 0);
    }
    VkWriteDescriptorSet wp[5] = {W_IMG(0, S, &depth_in), W_IMG(1, I, &zm[0]), W_IMG(2, I, &zm[1]), W_IMG(3, I, &zm[2]),
                                  W_IMG(4, I, &zm[3])};
    dispatch_lay(ex, 1, A.comp[0], A.lay_prep, wp, 5, &pz, sizeof pz, (hw + 15) / 16, (hh + 15) / 16, 1);
    // 5: the light each surface sends out (levels 0..3 in one dispatch, tail levels 4..5 in one tiny compute dispatch)
    if (lit) {
        uint32_t sw = (hw + 1) / 2, sh = (hh + 1) / 2;
        BlurPush psrc = pb;
        psrc.curve[0] = (float)A.src_levels;
        VkDescriptorImageInfo sm[4];
        for (uint32_t k = 0; k < 4; k++)
            sm[k] = (VkDescriptorImageInfo){VK_NULL_HANDLE, k < A.src_levels ? A.src_mip[k] : A.src_mip[0],
                                            VK_IMAGE_LAYOUT_GENERAL};
        VkWriteDescriptorSet wsrc[7] = {W_IMG(0, S, &z_in), W_IMG(1, S, &light_in), W_IMG(2, S, &fog_in),
                                        W_IMG(3, I, &sm[0]), W_IMG(4, I, &sm[1]), W_IMG(5, I, &sm[2]), W_IMG(6, I, &sm[3])};
        dispatch_lay(ex, A.src_levels > 4 ? 0 : 5, A.comp[2], A.lay_src, wsrc, 7, &psrc, sizeof psrc,
                     (sw + 7) / 8, (sh + 7) / 8, 1);
        if (A.src_levels > 4) {
            int32_t m4w = (int32_t)(sw >> 4), m4h = (int32_t)(sh >> 4);
            int32_t m5w = A.src_levels > 5 ? (int32_t)(sw >> 5) : 0, m5h = A.src_levels > 5 ? (int32_t)(sh >> 5) : 0;
            int32_t pm[4] = {m4w, m4h, m5w, m5h};
            VkDescriptorImageInfo m3_in = {A.linear, A.src_mip[3], VK_IMAGE_LAYOUT_GENERAL},
                                  m4_out = {VK_NULL_HANDLE, A.src_mip[4], VK_IMAGE_LAYOUT_GENERAL},
                                  m5_out = {VK_NULL_HANDLE, A.src_levels > 5 ? A.src_mip[5] : A.src_mip[4],
                                            VK_IMAGE_LAYOUT_GENERAL};
            VkWriteDescriptorSet wmip[3] = {W_IMG(0, S, &m3_in), W_IMG(1, I, &m4_out), W_IMG(2, I, &m5_out)};
            dispatch_lay(ex, 5, A.comp[3], A.lay_mip, wmip, 3, pm, sizeof pm, ((uint32_t)m4w + 7) / 8,
                         ((uint32_t)m4h + 7) / 8, 1);
        }
    }
    // 2: the occlusion (without the ambient light, src_tex and amb_tex are not read)
    VkWriteDescriptorSet wg[4] = {W_IMG(0, S, &z_in), W_IMG(1, I, &occ_out), W_IMG(2, S, lit ? &src_in : &z_in),
                                  W_IMG(3, S, &amb_in)};
    dispatch(ex, 2, A.gather[lit][A.level >= 2], wg, 4, &pa, sizeof pa, gx, gy);
    // 6, 7 at the gi level: the radiance cascades and their resolve (vk_rc.c), whose g the blur applies; a debug view
    // replaces the factor in image 2 after the blur instead
    int rc_ran = 0, bounce = 0, rc_shown = 0;
    VkDescriptorImageInfo g_in = mean_in;
    RcInputs rin = {0};
    if (A.level == 3) {
        int rc_state = lit ? 1 : 2;
        if (rc_state != A.rc_state && A.rc_logs < 8) {
            A.rc_logs++;
            if (!lit) rt_log("vk: ambient occlusion gi: no ambient light this frame (%s): high alone", why);
            else if (A.rc_state == 2) rt_log("vk: ambient occlusion gi: the ambient light is back, the cascades too");
        }
        A.rc_state = rc_state;
        if (lit) {
            rin = (RcInputs){.lay = A.lay_b, .nearest = A.nearest, .linear = A.linear, .trilinear = A.trilinear,
                             .z = A.im[0].view, .src = A.src_view, .amb = gm.amb, .w = hw, .h = hh,
                             .src_levels = A.src_levels, .aspect = aspect, .amb_factor = gm.factor,
                             .light = A.rc_light, .temporal = A.rc_temporal,
                             .focal = (float)fabs(pj[5])};
            memcpy(rin.ndc_to_view, n2v, sizeof rin.ndc_to_view);
            memcpy(rin.world, pa.world, sizeof rin.world);
            for (int r = 0; r < 3; r++)   // world to view: rows 0-2 of the camera block
                for (int k = 0; k < 4; k++) rin.view[r][k] = cam[4 * r + k];
            int view = ap_view ? A.rc_view : RC_VIEW_NONE;
            rc_ran = vk_rc_run(ex, &rin, view, A.rc_cascade);
            rc_shown = rc_ran && view != RC_VIEW_NONE;
            bounce = rc_ran && view == RC_VIEW_NONE && A.rc_apply;
        }
    }
    float rc_cap = 0;
    if (bounce) {   // ao_blur.comp's free constants with LIT: world0-2 .w, glow .y and .z
        float strength;
        g_in.imageView = vk_rc_bounce(&pb.world[0][3], &rc_cap, &strength, &pb.glow[1], &pb.glow[2]);
        pb.world[1][3] = rc_cap, pb.world[2][3] = strength;
        rc_cap *= strength;
    }
    // 3: the 4x4 pattern averaged out and the factor on the light, into image 2
    VkWriteDescriptorSet wb[6] = {W_IMG(0, S, &occ_in), W_IMG(1, I, &k_out),   W_IMG(2, S, &light_in),
                                  W_IMG(3, S, &g_in),   W_IMG(4, S, &fog_in), W_IMG(5, S, &amb_in)};
    dispatch_lay(ex, 3, A.blurp[lit], A.lay_b, wb, 6, &pb, sizeof pb, gx, gy, rc_shown ? 1 : 2);
    if (rc_shown) {
        vk_rc_show(ex, &rin, A.im[2].view);
        comp_to_frag_barrier(cb);
    }
    // 4: scaled up and onto the light target
    if (rc_shown) ap = ap_view;
    struct { float inv2[4], inv3[4], size[4], mode[4]; } pf;
    memcpy(pf.inv2, pz.inv2, sizeof pf.inv2);
    memcpy(pf.inv3, pz.inv3, sizeof pf.inv3);
    pf.size[0] = 1.0f / (float)w, pf.size[1] = 1.0f / (float)h, pf.size[2] = depth_mode, pf.size[3] = 0;
    pf.mode[0] = A.debug == 1 || rc_shown ? 1.0f : 0.0f, pf.mode[1] = rc_cap, pf.mode[2] = 1.0f / (float)sc;
    pf.mode[3] = rc_cap > 0 ? pb.glow[2] : 0;   // ao_apply.frag: its wider search within the bounce's fade distance
    VkRenderingAttachmentInfo ca = {.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = cv,
                                    .imageLayout = VK_IMAGE_LAYOUT_GENERAL, .loadOp = VK_ATTACHMENT_LOAD_OP_LOAD,
                                    .storeOp = VK_ATTACHMENT_STORE_OP_STORE};
    VkRenderingInfo ri = {.sType = VK_STRUCTURE_TYPE_RENDERING_INFO, .renderArea = {{0, 0}, {w, h}}, .layerCount = 1,
                          .colorAttachmentCount = 1, .pColorAttachments = &ca};
    vkCmdBeginRendering(cb, &ri);
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, ap);
    VkViewport v = {0, 0, (float)w, (float)h, 0, 1};
    VkRect2D s = {{0, 0}, {w, h}};
    vkCmdSetViewport(cb, 0, 1, &v);
    vkCmdSetScissor(cb, 0, 1, &s);
    VkWriteDescriptorSet wa[2] = {W_IMG(0, S, &a2_in), W_IMG(1, S, &depth_in)};
    rec_push(vk_pipeline_push_fn(), cb, VK_PIPELINE_BIND_POINT_GRAPHICS, A.lay_a, 0, 2, wa);
    vkCmdPushConstants(cb, A.lay_a, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof pf, &pf);
    vkCmdDraw(cb, 3, 1, 0, 0);
    vkCmdEndRendering(cb);
    full_barrier(cb);   // what follows sees the darkened light
    ex->recorded += 30;
    vk_texture_gpu_written(t->tex);
    if (vk_gpuprof_on()) vk_gpuprof_mark(ex, 6, 4);
    vk_exec_draw_new_cb();   // the game's pipelines, sets and dynamic state were replaced: the next draw binds them again
    ex->dirty = VK_EXEC_DIRTY_ALL;
}

// ---------------------------------------------------------------- the frame
static int scene_color(VkFormat f) {
    return f == VK_FORMAT_B10G11R11_UFLOAT_PACK32 || f == VK_FORMAT_R16G16B16A16_SFLOAT;
}

// A D32F(S8) depth at least 640 wide (the smallest scene resolution.c makes), as vk_dlaa.c scene_depth.
static int scene_depth(const VkExecTarget *z) {
    return z->image && z->width >= 640 && (z->format == VK_FORMAT_D32_SFLOAT_S8_UINT || z->format == VK_FORMAT_D32_SFLOAT);
}

void vk_ao_pass(VkExec *ex) {
    if (!A.level || A.done) return;
    const VkExecTarget *c = &ex->color[0], *z = &ex->depth;
    int light = ex->pass_ncolor == 1 && c->image && scene_color(c->format) && scene_depth(z) && c->width == z->width &&
                c->height == z->height && c->samples <= 1 && !c->is3d && !c->level && !z->level;
    if (A.armed) {
        if (light && c->image == A.light.image && z->image == A.depth.image) return;   // the opaque pass goes on
        if (A.wrote) {
            run(ex);
            return;
        }
        A.armed = 0;   // that pass drew no colour: not the opaque lighting, which the pass beginning here may be
    }
    if (light) {
        if (A.have && A.lin && z->image == A.depth.image) {   // the opaque lighting, after the linear depth
            A.light = *c, A.armed = 1, A.wrote = 0;
            return;
        }
        if (!A.have || z->image != A.depth.image) memset(A.cams, 0, sizeof A.cams);   // another scene's camera
        A.light = *c, A.depth = *z, A.have = 1, A.lin = 0;
        return;
    }
    // the linear depth: one R32F target of the scene's size and no depth target
    if (A.have && ex->pass_ncolor == 1 && c->image && c->format == VK_FORMAT_R32_SFLOAT && !z->image &&
        c->width == A.depth.width && c->height == A.depth.height)
        A.lin = 1;
}

void vk_ao_flush(VkExec *ex) {
    if (A.armed && A.wrote && !A.done) run(ex);
}

// A draw about to be recorded. Three things are taken from it. Whether the armed pass writes colour: in play, every
// other frame, the game draws nine shapes with the colour writes masked off into the light target and the scene depth
// between the linear depth and the shadow map (cutscenes have no such pass); the opaque lighting comes after the shadow
// map, so the occlusion applied after the masked pass was drawn over one frame in two. And the camera block of a draw with the
// scene depth (vk_dlaa.c vk_dlaa_draw does the same for the upscaler): copied when first seen this frame from the
// uniform snapshot of the submission that draws with it, what the GPU reads. And the fog of a colour-writing draw of
// the armed pass: the fragment stage's c5 block with the cube map in its texture slot 12, tallied and copied the same
// way (frame_fog), and its ambient cube map, tallied alike (frame_light).
void vk_ao_draw(VkExec *ex) {
    if (!A.level || A.done || !A.have) return;
    if (A.armed && (ex->pipe.chmask.mask & 0xf) && ex->color[0].image == A.light.image &&
        ex->depth.image == A.depth.image) {
        A.wrote = 1;
        const p_bind_buf *f = &ex->ubo[1][FOG_BANK - 3];   // fragment stage; the replay keeps user banks from c3 on
        uint64_t cube = ex->tex[1][FOG_SLOT];
        uint64_t amb = ex->tex[1][AMB_SLOT];
        if (amb) {
            int i = 0, low = 0;
            for (; i < 4 && A.ambs[i].n && A.ambs[i].amb != amb; i++)
                if (A.ambs[i].n < A.ambs[low].n) low = i;
            if (i == 4) i = low, A.ambs[i].n = 0;   // full: the rarest makes room
            A.ambs[i].amb = amb, A.ambs[i].n++;
        }
        if (f->size >= FOG_BYTES && f->addr && cube) {
            int i = 0, low = 0;
            for (; i < 4 && A.fogs[i].addr && (A.fogs[i].addr != f->addr || A.fogs[i].cube != cube); i++)
                if (A.fogs[i].n < A.fogs[low].n) low = i;
            if (i == 4) i = low, A.fogs[i].addr = 0;   // full: the rarest makes room
            struct Fog *fg = &A.fogs[i];
            if (!fg->addr) {
                if (!vk_usnap_copy(f->addr, FOG_BYTES, fg->block))
                    memcpy(fg->block, (const void *)(uintptr_t)f->addr, FOG_BYTES);
                fg->addr = f->addr, fg->cube = cube, fg->n = 0, fg->have = 1;
            }
            fg->n++;
        }
    }
    const p_bind_buf *b = &ex->ubo[0][0];   // constant bank c3
    if (b->size != CAM_BYTES || !b->addr || ex->depth.image != A.depth.image) return;
    int i = 0, low = 0;
    for (; i < 4 && A.cams[i].addr && A.cams[i].addr != b->addr; i++)
        if (A.cams[i].n < A.cams[low].n) low = i;
    if (i == 4) i = low, A.cams[i].addr = 0;   // full: the rarest makes room
    struct Cam *cm = &A.cams[i];
    if (cm->addr != b->addr) {
        if (!vk_usnap_copy(b->addr, CAM_BYTES, cm->block)) memcpy(cm->block, (const void *)(uintptr_t)b->addr, CAM_BYTES);
        cm->addr = b->addr, cm->n = 0, cm->have = 1;
    }
    cm->n++;
}

void vk_ao_frame(void) {
    read_settings();
    vk_rc_frame(A.level == 3);
    A.have = A.lin = A.armed = A.done = A.wrote = 0;
    memset(A.cams, 0, sizeof A.cams);
    memset(A.fogs, 0, sizeof A.fogs);
    memset(A.ambs, 0, sizeof A.ambs);
}

void vk_ao_release(void) {
    VkCtx *c = vk_ctx();
    if (!c) return;
    VkDevice d = c->device;
    vk_rc_release();
    free_images(0);
    for (int i = 0; i < A.napply; i++) vkDestroyPipeline(d, A.apply[i].p, NULL);
    for (int i = 0; i < 4; i++)
        if (A.comp[i]) vkDestroyPipeline(d, A.comp[i], NULL);
    for (int i = 0; i < 2; i++) {
        for (int high = 0; high <= 1; high++)
            if (A.gather[i][high]) vkDestroyPipeline(d, A.gather[i][high], NULL);
        if (A.blurp[i]) vkDestroyPipeline(d, A.blurp[i], NULL);
    }
    if (A.trilinear) vkDestroySampler(d, A.trilinear, NULL);
    if (A.lay_c) vkDestroyPipelineLayout(d, A.lay_c, NULL);
    if (A.lay_prep) vkDestroyPipelineLayout(d, A.lay_prep, NULL);
    if (A.lay_src) vkDestroyPipelineLayout(d, A.lay_src, NULL);
    if (A.lay_mip) vkDestroyPipelineLayout(d, A.lay_mip, NULL);
    if (A.lay_b) vkDestroyPipelineLayout(d, A.lay_b, NULL);
    if (A.dsl_prep) vkDestroyDescriptorSetLayout(d, A.dsl_prep, NULL);
    if (A.dsl_src) vkDestroyDescriptorSetLayout(d, A.dsl_src, NULL);
    if (A.dsl_mip) vkDestroyDescriptorSetLayout(d, A.dsl_mip, NULL);
    if (A.dsl_b) vkDestroyDescriptorSetLayout(d, A.dsl_b, NULL);
    if (A.linear) vkDestroySampler(d, A.linear, NULL);
    if (A.lay_a) vkDestroyPipelineLayout(d, A.lay_a, NULL);
    if (A.dsl_c) vkDestroyDescriptorSetLayout(d, A.dsl_c, NULL);
    if (A.dsl_a) vkDestroyDescriptorSetLayout(d, A.dsl_a, NULL);
    if (A.nearest) vkDestroySampler(d, A.nearest, NULL);
    memset(&A, 0, sizeof A);
}
