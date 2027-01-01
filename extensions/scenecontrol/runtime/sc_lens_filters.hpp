#pragma once

namespace ark_scenecontrol_ext::lens {

// The gameplay camera uses 100 Cocos units per metre. The projection in
// sc_camera_adapter has a 10-unit near clip and a 1,000,000-unit far clip.
inline constexpr char depth[] = R"glsl(
#ifdef GL_FRAGMENT_PRECISION_HIGH
precision highp float;
#else
precision mediump float;
#endif
varying vec2 v_uv;
uniform sampler2D u_source;
uniform highp sampler2D u_aux;
uniform bool u_hasAux;
uniform vec4 u_viewport;
uniform vec4 u_params;

float scLensRadius(vec2 uv) {
    float z = u_hasAux ? texture2D(u_aux, uv).r : 1.0;
    float invDistance = mix(10.0, 0.0001, z);
    float f = 0.001 * u_params.z;
    float focus = max(u_params.x, f + 0.0001);
    float aperture = max(0.05, u_params.y);
    float k = f * f / (0.048 * aperture * (focus - f));
    float radius = k * (1.0 - focus * invDistance) * u_viewport.y;
    return clamp(radius, -10.0, 10.0);
}
void main() {
    float coc = scLensRadius(v_uv);
    vec4 c = texture2D(u_source, v_uv);
    if (abs(coc) < 0.5) { gl_FragColor = c; return; }
    vec3 sum = c.rgb;
    float weight = 1.0;
    vec2 dir = vec2(1.0, 0.0);
    for (int i = 0; i < 16; ++i) {
        float r = abs(coc) * sqrt((float(i) + 0.5) / 16.0);
        vec2 uv = v_uv + dir * u_viewport.zw * r;
        float neighbor = scLensRadius(uv);
        // Do not bleed a distant blur over a sharp foreground edge.
        float w = coc < 0.0 ? 1.0 : smoothstep(r - 1.0, r + 0.5, neighbor);
        sum += w * texture2D(u_source, uv).rgb;
        weight += w;
        dir = mat2(-0.737369, 0.675490, -0.675490, -0.737369) * dir;
    }
    gl_FragColor = vec4(sum / weight, c.a);
}
)glsl";

// Cocos supplies no per-object velocity target. Match a five-point patch
// against the previous raw frame at progressively smaller pixel strides.
// Work on a quarter-size vector field, encoding +/- 31 pixels in RG.
inline constexpr char flow[] = R"glsl(
#ifdef GL_FRAGMENT_PRECISION_HIGH
precision highp float;
#else
precision mediump float;
#endif
varying vec2 v_uv;
uniform sampler2D u_source;
uniform sampler2D u_aux;
uniform vec4 u_viewport;

float scPatchError(vec2 point, vec2 shift) {
    vec3 d = abs(texture2D(u_source, point).rgb - texture2D(u_aux, point + shift).rgb);
    return dot(d, vec3(0.3, 0.5, 0.2));
}
float matchCost(vec2 px) {
    vec2 shift = px * u_viewport.zw;
    vec2 x = vec2(3.0 * u_viewport.z, 0.0);
    vec2 y = vec2(0.0, 3.0 * u_viewport.w);
    return (scPatchError(v_uv, shift) * 2.0 +
            scPatchError(v_uv - x, shift) + scPatchError(v_uv + x, shift) +
            scPatchError(v_uv - y, shift) + scPatchError(v_uv + y, shift)) / 6.0;
}
void main() {
    vec2 best = vec2(0.0);
    float original = matchCost(best);
    float cost = original;
    if (cost > 0.006) {
        float stepPx = 16.0;
        for (int i = 0; i < 5; ++i) {
            vec2 center = best;
            vec2 axis = vec2(stepPx, 0.0);
            for (int j = 0; j < 4; ++j) {
                vec2 trial = center + axis;
                float v = matchCost(trial) + 0.00025 * length(trial);
                if (v < cost) { best = trial; cost = v; }
                axis = vec2(-axis.y, axis.x);
            }
            stepPx *= 0.5;
        }
    }
    float confidence = smoothstep(0.0, 0.04, original - cost) * (1.0 - smoothstep(0.09, 0.35, cost));
    gl_FragColor = vec4((128.0 + 4.0 * best * confidence) / 255.0, 0.0, 1.0);
}
)glsl";

inline constexpr char temporal[] = R"glsl(
#ifdef GL_FRAGMENT_PRECISION_HIGH
precision highp float;
#else
precision mediump float;
#endif
varying vec2 v_uv;
uniform sampler2D u_source;
uniform sampler2D u_aux;
uniform vec4 u_params;
uniform vec4 u_viewport;

void main() {
    vec2 velocity = (texture2D(u_aux, v_uv).rg * 255.0 - 128.0) * 0.25;
    vec2 scShutter = velocity * (u_params.x / 360.0);
    vec4 c = texture2D(u_source, v_uv);
    if (dot(scShutter, scShutter) < 0.25) { gl_FragColor = c; return; }
    int count = int(clamp(u_params.y, 4.0, 32.0));
    vec3 sum = vec3(0.0);
    for (int i = 0; i < 32; ++i) {
        if (i >= count) break;
        float t = (float(i) + 0.5) / float(count) - 0.5;
        sum += texture2D(u_source, v_uv + scShutter * u_viewport.zw * t).rgb;
    }
    gl_FragColor = vec4(sum / float(count), c.a);
}
)glsl";

} // namespace ark_scenecontrol_ext::lens
