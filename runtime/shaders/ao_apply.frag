#version 450
// Ambient occlusion, last step (runtime/vk_ao.c run), drawn with hdr_fullscreen.vert into the game's light target with
// a multiplying blend (the target's colour times this output). The factor on the light comes from ao_blur.comp at the
// occlusion's resolution, the target's or half of it, one per colour channel (the game's fog keeps its light, and it
// is coloured): occlusion texel k holds target pixel k * scale (ao_prep.comp), and its blurred value sits half a texel
// before it on each axis (ao_blur.comp). Each pixel blends the four texels around it by their distance and by how
// close their view z is to its own, so occlusion stays on its side of a depth edge; a pixel none of them matches with
// a weight (a thin edge between two surfaces) takes the one nearest in depth.
// With the gi level's bounce, a pixel whose four texels all lie on another surface (each texel holds one surface over
// 2 pixels, so along a slanted depth edge a band of pixels has none of its own) took that surface's factor, which the
// bounce makes far from 1: a lit plate's edge showed one-texel stairs against an unlit background. Only for such a
// pixel, and only within the bounce's fade distance (mode.w), the 4x4 texels centred on it are searched for its own
// surface, weighted by distance; elsewhere, and at every other level, the path is the one above.
// Sky pixels (cleared depth) and pixels left open are discarded early: the blend then writes nothing there.
// debug: the blend is off and every pixel shows the factor in place of the light.
// With the gi level's bounce (mode.y > 0: the cap on g times its strength) the factor goes up to 1 + mode.y, and only
// pixels whose factor stays within 0.004 of 1 are discarded; mode.y 0 keeps the factor at most 1 as before.
layout(binding = 0) uniform sampler2D ao_tex;      // .rgb the factor on the light, .a view z (0 sky)
layout(binding = 1) uniform sampler2D depth_tex;   // the scene depth, the target's size
layout(location = 0) out vec4 frag;
layout(push_constant) uniform P {
    vec4 inv2, inv3;   // rows 2 and 3 of the inverse projection, row-major
    vec4 size;         // 1/target_w, 1/target_h, 1 for -1..1 clip depth (0 for 0..1), 0
    vec4 mode;         // x: 1 debug view; y: how far above 1 the factor may go (0 without the bounce); z: 1/scale;
                       // w: with the bounce, the view distance beyond which it is faded out (0: no wider search)
} pc;

void main() {
    ivec2 q = ivec2(gl_FragCoord.xy);
    float d = texelFetch(depth_tex, q, 0).r;
    if (d >= 1.0) {
        if (pc.mode.x < 0.5) discard;
        frag = vec4(1.0);
        return;
    }
    vec4 ndc = vec4(gl_FragCoord.x * pc.size.x * 2.0 - 1.0, 1.0 - gl_FragCoord.y * pc.size.y * 2.0,
                    pc.size.z > 0.5 ? d * 2.0 - 1.0 : d, 1.0);
    float z = dot(pc.inv2, ndc) / dot(pc.inv3, ndc);
    vec2 u = vec2(q) * pc.mode.z + 0.5;   // in texels, the blur's half texel taken back
    ivec2 i0 = ivec2(u), hs = textureSize(ao_tex, 0) - 1;
    vec2 f = fract(u);
    float tol = 0.04 * abs(z) + 0.05;
    float inv_tol = -2.0 / tol;
    float wsum = 0.0, near = 1e30;
    bool own = false;
    vec3 sum = vec3(0.0), nearv = vec3(1.0);
    float fx0 = 1.0 - f.x, fx1 = f.x, fy0 = 1.0 - f.y, fy1 = f.y;
    for (int y = 0; y < 2; y++) {
        float wy = y == 0 ? fy0 : fy1;
        for (int x = 0; x < 2; x++) {
            vec4 a = texelFetch(ao_tex, min(i0 + ivec2(x, y), hs), 0);
            if (a.a == 0.0) continue;
            float dz = abs(a.a - z);
            float w = (x == 0 ? fx0 : fx1) * wy * clamp(2.0 + dz * inv_tol, 0.0, 1.0);
            sum += a.rgb * w;
            wsum += w;
            if (dz < near) near = dz, nearv = a.rgb;
            own = own || dz < tol;
        }
    }
    if (wsum <= 1e-3 && !own && pc.mode.w > 0.0 && abs(z) < pc.mode.w) {
        for (int y = -1; y < 3; y++)
            for (int x = -1; x < 3; x++) {
                ivec2 t = i0 + ivec2(x, y);
                vec4 a = texelFetch(ao_tex, clamp(t, ivec2(0), hs), 0);
                if (a.a == 0.0) continue;
                vec2 diff = vec2(t) - u;
                float w = clamp(2.0 + abs(a.a - z) * inv_tol, 0.0, 1.0) / (1.0 + dot(diff, diff));
                sum += a.rgb * w;
                wsum += w;
            }
    }
    vec3 k = clamp(wsum > 1e-3 ? sum / wsum : nearv, 0.0, 1.0 + pc.mode.y);
    if (pc.mode.x < 0.5 && (pc.mode.y > 0.0 ? max(abs(k.r - 1.0), max(abs(k.g - 1.0), abs(k.b - 1.0))) < 0.004
                                            : min(k.r, min(k.g, k.b)) > 0.996)) discard;
    frag = vec4(k, 1.0);
}
