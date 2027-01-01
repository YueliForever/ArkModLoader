#include "sc_blend_modes.hpp"

#include <algorithm>
#include <cmath>

namespace ark_scenecontrol_ext {

namespace {

constexpr uint32_t kGlZero = 0x0000u;
constexpr uint32_t kGlOne = 0x0001u;
constexpr uint32_t kGlOneMinusSrcColor = 0x0301u;
constexpr uint32_t kGlSrcAlpha = 0x0302u;
constexpr uint32_t kGlOneMinusSrcAlpha = 0x0303u;
constexpr uint32_t kGlDstColor = 0x0306u;
constexpr uint32_t kGlOneMinusDstColor = 0x0307u;

inline char ascii_lower(char c) noexcept {
    return (c >= 'A' && c <= 'Z') ? static_cast<char>(c + ('a' - 'A')) : c;
}

inline bool iequals(std::string_view a, std::string_view b) noexcept {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        if (ascii_lower(a[i]) != ascii_lower(b[i])) return false;
    }
    return true;
}

struct BlendMeta {
    ScBlendMode mode;
    std::string_view name;
    ScBlendTier tier;
    uint32_t hw_src;
    uint32_t hw_dst;
    uint32_t hw_eq;
    bool premul_zero_alpha;
    const char* fbfetch_key;
    const char* grab_key;
};

constexpr BlendMeta kBlendMeta[kScBlendModeCount] = {
    {ScBlendMode::Default,      "default",      ScBlendTier::Tier1Hardware,        kGlSrcAlpha,         kGlOneMinusSrcAlpha, ARK_BLEND_EQ_ADD, false, nullptr,                  nullptr},
    {ScBlendMode::Add,          "fastadd",      ScBlendTier::Tier1Hardware,        kGlSrcAlpha,         kGlOne,              ARK_BLEND_EQ_ADD, false, nullptr,                  nullptr},
    {ScBlendMode::FastMultiply, "fastmultiply", ScBlendTier::Tier1Hardware,        kGlDstColor,         kGlOneMinusSrcAlpha, ARK_BLEND_EQ_ADD, false, nullptr,                  nullptr},
    {ScBlendMode::FastScreen,   "fastscreen",   ScBlendTier::Tier1Hardware,        kGlOne,              kGlOneMinusSrcColor, ARK_BLEND_EQ_ADD, false, nullptr,                  nullptr},
    {ScBlendMode::Exclusion,    "exclusion",    ScBlendTier::Tier1Hardware,        kGlOneMinusDstColor, kGlOneMinusSrcColor, ARK_BLEND_EQ_ADD, true,  nullptr,                  nullptr},
    {ScBlendMode::FastDarken,   "fastdarken",   ScBlendTier::Tier1Hardware,        kGlOne,              kGlOne,              ARK_BLEND_EQ_MIN, false, "ark.sc.fb.fastdarken",   nullptr},
    {ScBlendMode::FastLighten,  "fastlighten",  ScBlendTier::Tier1Hardware,        kGlOne,              kGlOne,              ARK_BLEND_EQ_MAX, false, "ark.sc.fb.fastlighten",  nullptr},

    {ScBlendMode::Difference,   "difference",   ScBlendTier::Tier2DestinationRead, kGlOneMinusDstColor, kGlOneMinusSrcColor, ARK_BLEND_EQ_ADD, true,  "ark.sc.fb.difference",   "ark.sc.grab.difference"},
    {ScBlendMode::Overlay,      "overlay",      ScBlendTier::Tier2DestinationRead, kGlSrcAlpha,         kGlOneMinusSrcAlpha, ARK_BLEND_EQ_ADD, false, "ark.sc.fb.overlay",      "ark.sc.grab.overlay"},
    {ScBlendMode::Multiply,     "multiply",     ScBlendTier::Tier2DestinationRead, kGlDstColor,         kGlOneMinusSrcAlpha, ARK_BLEND_EQ_ADD, false, "ark.sc.fb.multiply",     "ark.sc.grab.multiply"},
    {ScBlendMode::Screen,       "screen",       ScBlendTier::Tier2DestinationRead, kGlOne,              kGlOneMinusSrcColor, ARK_BLEND_EQ_ADD, false, "ark.sc.fb.screen",       "ark.sc.grab.screen"},
    {ScBlendMode::Darken,       "darken",       ScBlendTier::Tier2DestinationRead, kGlDstColor,         kGlOneMinusSrcAlpha, ARK_BLEND_EQ_ADD, false, "ark.sc.fb.darken",       "ark.sc.grab.darken"},
    {ScBlendMode::Lighten,      "lighten",      ScBlendTier::Tier2DestinationRead, kGlOne,              kGlOneMinusSrcColor, ARK_BLEND_EQ_ADD, false, "ark.sc.fb.lighten",      "ark.sc.grab.lighten"},
    {ScBlendMode::ColorBurn,    "colorburn",    ScBlendTier::Tier2DestinationRead, kGlDstColor,         kGlOneMinusSrcAlpha, ARK_BLEND_EQ_ADD, false, "ark.sc.fb.colorburn",    "ark.sc.grab.colorburn"},
    {ScBlendMode::ColorDodge,   "colordodge",   ScBlendTier::Tier2DestinationRead, kGlSrcAlpha,         kGlOne,              ARK_BLEND_EQ_ADD, false, "ark.sc.fb.colordodge",   "ark.sc.grab.colordodge"},
    {ScBlendMode::HardLight,    "hardlight",    ScBlendTier::Tier2DestinationRead, kGlSrcAlpha,         kGlOneMinusSrcAlpha, ARK_BLEND_EQ_ADD, false, "ark.sc.fb.hardlight",    "ark.sc.grab.hardlight"},
    {ScBlendMode::SoftLight,    "softlight",    ScBlendTier::Tier2DestinationRead, kGlSrcAlpha,         kGlOneMinusSrcAlpha, ARK_BLEND_EQ_ADD, false, "ark.sc.fb.softlight",    "ark.sc.grab.softlight"},
    {ScBlendMode::LinearBurn,   "linearburn",   ScBlendTier::Tier2DestinationRead, kGlDstColor,         kGlOneMinusSrcAlpha, ARK_BLEND_EQ_ADD, false, "ark.sc.fb.linearburn",   "ark.sc.grab.linearburn"},
    {ScBlendMode::LinearDodge,  "lineardodge",  ScBlendTier::Tier2DestinationRead, kGlSrcAlpha,         kGlOne,              ARK_BLEND_EQ_ADD, false, "ark.sc.fb.lineardodge",  "ark.sc.grab.lineardodge"},
    {ScBlendMode::LinearLight,  "linearlight",  ScBlendTier::Tier2DestinationRead, kGlSrcAlpha,         kGlOneMinusSrcAlpha, ARK_BLEND_EQ_ADD, false, "ark.sc.fb.linearlight",  "ark.sc.grab.linearlight"},
    {ScBlendMode::Subtract,     "subtract",     ScBlendTier::Tier2DestinationRead, kGlSrcAlpha,         kGlOneMinusSrcAlpha, ARK_BLEND_EQ_ADD, false, "ark.sc.fb.subtract",     "ark.sc.grab.subtract"},
    {ScBlendMode::VividLight,   "vividlight",   ScBlendTier::Tier2DestinationRead, kGlSrcAlpha,         kGlOneMinusSrcAlpha, ARK_BLEND_EQ_ADD, false, "ark.sc.fb.vividlight",   "ark.sc.grab.vividlight"},
};

constexpr const char* kBlendVertShader =
    "attribute vec4 a_position;\n"
    "attribute vec2 a_texCoord;\n"
    "attribute vec4 a_color;\n"
    "varying vec4 v_fragmentColor;\n"
    "varying vec2 v_texCoord;\n"
    "void main() {\n"
    "    gl_Position = CC_PMatrix * a_position;\n"
    "    v_fragmentColor = a_color;\n"
    "    v_texCoord = a_texCoord;\n"
    "}\n";

inline float scalar_overlay(float base, float blend) noexcept {
    return base < 0.5f ? (2.0f * base * blend)
                       : (1.0f - 2.0f * (1.0f - base) * (1.0f - blend));
}

inline float scalar_color_burn(float base, float blend) noexcept {
    return (blend <= 0.0f) ? 0.0f : std::max(1.0f - ((1.0f - base) / blend), 0.0f);
}

inline float scalar_color_dodge(float base, float blend) noexcept {
    return (blend >= 1.0f) ? 1.0f : std::min(base / (1.0f - blend), 1.0f);
}

inline float scalar_linear_burn(float base, float blend) noexcept {
    return std::max(base + blend - 1.0f, 0.0f);
}

inline float scalar_linear_dodge(float base, float blend) noexcept {
    return std::min(base + blend, 1.0f);
}

inline float scalar_soft_light(float base, float blend) noexcept {
    return (blend < 0.5f)
               ? (2.0f * base * blend + base * base * (1.0f - 2.0f * blend))
               : (std::sqrt(std::max(base, 0.0f)) * (2.0f * blend - 1.0f) + 2.0f * base * (1.0f - blend));
}

inline float scalar_linear_light(float base, float blend) noexcept {
    return (blend < 0.5f)
               ? scalar_linear_burn(base, 2.0f * blend)
               : scalar_linear_dodge(base, 2.0f * (blend - 0.5f));
}

inline float scalar_vivid_light(float base, float blend) noexcept {
    return (blend < 0.5f)
               ? scalar_color_burn(base, 2.0f * blend)
               : scalar_color_dodge(base, 2.0f * (blend - 0.5f));
}

inline std::string_view glsl_blend_expr(ScBlendMode mode) noexcept {
    switch (mode) {
        case ScBlendMode::FastDarken:
        case ScBlendMode::Darken:
            return "vec3 blended = min(base, src);\n";
        case ScBlendMode::FastLighten:
        case ScBlendMode::Lighten:
            return "vec3 blended = max(base, src);\n";
        case ScBlendMode::Difference:
            return "vec3 blended = abs(base - src);\n";
        case ScBlendMode::Exclusion:
            return "vec3 blended = base + src - 2.0 * base * src;\n";
        case ScBlendMode::Multiply:
            return "vec3 blended = base * src;\n";
        case ScBlendMode::Screen:
            return "vec3 blended = vec3(1.0) - (vec3(1.0) - base) * (vec3(1.0) - src);\n";
        case ScBlendMode::Overlay:
            return "vec3 blended = vec3(bOverlay(base.r, src.r), bOverlay(base.g, src.g), bOverlay(base.b, src.b));\n";
        case ScBlendMode::HardLight:
            return "vec3 blended = vec3(bOverlay(src.r, base.r), bOverlay(src.g, base.g), bOverlay(src.b, base.b));\n";
        case ScBlendMode::ColorBurn:
            return "vec3 blended = vec3(bColorBurn(base.r, src.r), bColorBurn(base.g, src.g), bColorBurn(base.b, src.b));\n";
        case ScBlendMode::ColorDodge:
            return "vec3 blended = vec3(bColorDodge(base.r, src.r), bColorDodge(base.g, src.g), bColorDodge(base.b, src.b));\n";
        case ScBlendMode::LinearBurn:
            return "vec3 blended = max(base + src - vec3(1.0), vec3(0.0));\n";
        case ScBlendMode::LinearDodge:
            return "vec3 blended = min(base + src, vec3(1.0));\n";
        case ScBlendMode::SoftLight:
            return "vec3 blended = vec3(bSoftLight(base.r, src.r), bSoftLight(base.g, src.g), bSoftLight(base.b, src.b));\n";
        case ScBlendMode::LinearLight:
            return "vec3 blended = vec3(bLinearLight(base.r, src.r), bLinearLight(base.g, src.g), bLinearLight(base.b, src.b));\n";
        case ScBlendMode::Subtract:
            return "vec3 blended = max(base - src, vec3(0.0));\n";
        case ScBlendMode::VividLight:
            return "vec3 blended = vec3(bVividLight(base.r, src.r), bVividLight(base.g, src.g), bVividLight(base.b, src.b));\n";
        default:
            return "vec3 blended = src;\n";
    }
}

} // namespace

ScBlendMode parse_sc_blend_mode(std::string_view name, bool* out_known) noexcept {
    if (out_known) *out_known = true;
    if (name.empty() || name == "0" || iequals(name, "default")) return ScBlendMode::Default;
    if (iequals(name, "add") || iequals(name, "fastadd")) return ScBlendMode::Add;
    for (const auto& m : kBlendMeta) {
        if (iequals(name, m.name)) return m.mode;
    }
    if (out_known) *out_known = false;
    return ScBlendMode::Default;
}

std::string_view sc_blend_mode_name(ScBlendMode mode) noexcept {
    const size_t idx = static_cast<size_t>(mode);
    return idx < kScBlendModeCount ? kBlendMeta[idx].name : std::string_view("default");
}

ScBlendTier sc_blend_mode_tier(ScBlendMode mode) noexcept {
    const size_t idx = static_cast<size_t>(mode);
    return idx < kScBlendModeCount ? kBlendMeta[idx].tier : ScBlendTier::Tier1Hardware;
}

bool sc_blend_mode_reads_destination(ScBlendMode mode) noexcept {
    return sc_blend_mode_tier(mode) == ScBlendTier::Tier2DestinationRead;
}

ScBlendPlan resolve_blend_plan(ScBlendMode mode,
                               uint32_t graphics_post_caps,
                               float global_z,
                               bool draws_disjoint) noexcept {
    const size_t idx = static_cast<size_t>(mode) < kScBlendModeCount ? static_cast<size_t>(mode) : 0u;
    const BlendMeta& meta = kBlendMeta[idx];

    ScBlendPlan plan{};
    plan.mode = meta.mode;
    plan.tier = meta.tier;
    plan.blend_src = meta.hw_src;
    plan.blend_dst = meta.hw_dst;
    plan.blend_equation = meta.hw_eq;
    plan.premultiply_zero_alpha = meta.premul_zero_alpha;

    const bool has_shader = (graphics_post_caps & ARK_GRAPHICS_POST_CAP_CUSTOM_SHADER) != 0u;
    const bool has_fbfetch = (graphics_post_caps & (ARK_GRAPHICS_POST_CAP_FB_FETCH | ARK_GRAPHICS_POST_CAP_FB_FETCH_ARM)) != 0u;
    const bool has_blend_eq = (graphics_post_caps & ARK_GRAPHICS_POST_CAP_BLEND_EQUATION) != 0u;

    if (meta.tier == ScBlendTier::Tier1Hardware) {
        if (meta.hw_eq != ARK_BLEND_EQ_ADD && !has_blend_eq) {
            if (has_fbfetch && has_shader && meta.fbfetch_key) {
                plan.strategy = ScBlendStrategy::FramebufferFetchSinglePass;
                plan.blend_src = kGlOne;
                plan.blend_dst = kGlZero;
                plan.blend_equation = ARK_BLEND_EQ_ADD;
                plan.program_key = meta.fbfetch_key;
                plan.degraded = false;
                return plan;
            }
            plan.strategy = ScBlendStrategy::HonestDegradedHardware;
            plan.blend_equation = ARK_BLEND_EQ_ADD;
            plan.blend_src = (meta.mode == ScBlendMode::FastDarken) ? kGlDstColor : kGlOne;
            plan.blend_dst = (meta.mode == ScBlendMode::FastDarken) ? kGlOneMinusSrcAlpha : kGlOneMinusSrcColor;
            plan.degraded = true;
            plan.diagnostic_code = ScBlendDiagnosticCode::BlendEquationUnavailable;
            plan.diagnostic_reason = "GL_MIN/GL_MAX blend equation unavailable; degraded to hardware approximation";
            return plan;
        }
        plan.strategy = ScBlendStrategy::HardwareBlend;
        plan.degraded = false;
        return plan;
    }

    // Tier 2 (15 destination-color-reading modes):
    // 1. Prefer single-pass Framebuffer Fetch (zero extra FBO copy, works at any global_z).
    if (has_fbfetch && has_shader) {
        plan.strategy = ScBlendStrategy::FramebufferFetchSinglePass;
        plan.blend_src = kGlOne;
        plan.blend_dst = kGlZero;
        plan.blend_equation = ARK_BLEND_EQ_ADD;
        plan.premultiply_zero_alpha = false;
        plan.program_key = meta.fbfetch_key;
        plan.degraded = false;
        return plan;
    }

    // 2. Fallback to reusable GrabPass scratch texture ONLY when global_z == 0 and ScGraph proved draws_disjoint.
    if (!has_shader) {
        plan.strategy = ScBlendStrategy::HonestDegradedHardware;
        plan.degraded = true;
        plan.diagnostic_code = ScBlendDiagnosticCode::CustomShaderUnavailable;
        plan.diagnostic_reason = "Custom GLProgram unavailable for Tier-2 blend mode; degraded to hardware blend";
        return plan;
    }
    if (global_z != 0.0f) {
        plan.strategy = ScBlendStrategy::HonestDegradedHardware;
        plan.degraded = true;
        plan.diagnostic_code = ScBlendDiagnosticCode::NoFbFetchNonZeroGlobalZ;
        plan.diagnostic_reason = "No Framebuffer Fetch and global_z != 0 disqualifies GrabPass; degraded to hardware blend";
        return plan;
    }
    if (!draws_disjoint) {
        plan.strategy = ScBlendStrategy::HonestDegradedHardware;
        plan.degraded = true;
        plan.diagnostic_code = ScBlendDiagnosticCode::NoFbFetchOverlappingDraws;
        plan.diagnostic_reason = "No Framebuffer Fetch and overlapping destination-read draws disqualify GrabPass; degraded to hardware blend";
        return plan;
    }

    plan.strategy = ScBlendStrategy::GrabPassScratch;
    plan.blend_src = kGlOne;
    plan.blend_dst = kGlZero;
    plan.blend_equation = ARK_BLEND_EQ_ADD;
    plan.premultiply_zero_alpha = false;
    plan.program_key = meta.grab_key;
    plan.degraded = false;
    return plan;
}

std::string_view build_blend_vertex_shader() noexcept {
    return kBlendVertShader;
}

std::string build_blend_fragment_shader(ScBlendMode mode,
                                        ScBlendStrategy strategy,
                                        bool arm_fbfetch) {
    std::string out;
    out.reserve(1400);

    if (strategy == ScBlendStrategy::FramebufferFetchSinglePass) {
        out += arm_fbfetch
                   ? "#extension GL_ARM_shader_framebuffer_fetch : require\n"
                   : "#extension GL_EXT_shader_framebuffer_fetch : require\n";
    }
    out += "#ifdef GL_ES\nprecision mediump float;\n#endif\n"
           "varying vec4 v_fragmentColor;\n"
           "varying vec2 v_texCoord;\n"
           "uniform vec4 u_arkUvTransform;\n";
    if (strategy == ScBlendStrategy::GrabPassScratch) {
        out += "uniform sampler2D u_arkGrabTex;\n"
               "uniform vec4 u_arkGrabViewport;\n";
    }

    out += "float bOverlay(float b, float s) { return b < 0.5 ? (2.0 * b * s) : (1.0 - 2.0 * (1.0 - b) * (1.0 - s)); }\n"
           "float bColorBurn(float b, float s) { return (s <= 0.0) ? 0.0 : max(1.0 - ((1.0 - b) / s), 0.0); }\n"
           "float bColorDodge(float b, float s) { return (s >= 1.0) ? 1.0 : min(b / (1.0 - s), 1.0); }\n"
           "float bSoftLight(float b, float s) { return (s < 0.5) ? (2.0 * b * s + b * b * (1.0 - 2.0 * s)) : (sqrt(max(b, 0.0)) * (2.0 * s - 1.0) + 2.0 * b * (1.0 - s)); }\n"
           "float bLinearLight(float b, float s) { return (s < 0.5) ? max(b + 2.0 * s - 1.0, 0.0) : min(b + 2.0 * (s - 0.5), 1.0); }\n"
           "float bVividLight(float b, float s) { return (s < 0.5) ? bColorBurn(b, 2.0 * s) : bColorDodge(b, 2.0 * (s - 0.5)); }\n"
           "void main() {\n"
           "    vec2 uv = vec2(v_texCoord.x, 1.0 - v_texCoord.y);\n"
           "    uv = (uv + u_arkUvTransform.xy) * u_arkUvTransform.zw;\n"
           "    uv.y = 1.0 - uv.y;\n"
           "    vec4 texCol = texture2D(CC_Texture0, uv) * v_fragmentColor;\n"
           "    vec3 src = clamp(texCol.rgb, 0.0, 1.0);\n"
           "    float op = clamp(texCol.a, 0.0, 1.0);\n";

    if (strategy == ScBlendStrategy::FramebufferFetchSinglePass) {
        out += arm_fbfetch
                   ? "    vec4 dst = gl_LastFragColorARM;\n"
                   : "    vec4 dst = gl_LastFragData[0];\n";
    } else if (strategy == ScBlendStrategy::GrabPassScratch) {
        out += "    vec2 screenUv = (gl_FragCoord.xy - u_arkGrabViewport.xy) / max(u_arkGrabViewport.zw, vec2(1.0));\n"
               "    vec4 dst = texture2D(u_arkGrabTex, clamp(screenUv, vec2(0.0), vec2(1.0)));\n";
    } else {
        out += "    vec4 dst = vec4(0.0, 0.0, 0.0, 1.0);\n";
    }

    out += "    vec3 base = clamp(dst.rgb, 0.0, 1.0);\n    ";
    out += glsl_blend_expr(mode);
    out += "    vec3 rgb = mix(base, clamp(blended, 0.0, 1.0), op);\n"
           "    gl_FragColor = vec4(rgb, dst.a);\n"
           "}\n";
    return out;
}

void eval_blend_mode_rgb(ScBlendMode mode,
                         const float base[3],
                         const float blend[3],
                         float opacity,
                         float out[3]) noexcept {
    const float op = std::clamp(opacity, 0.0f, 1.0f);
    for (int c = 0; c < 3; ++c) {
        const float b = std::clamp(base[c], 0.0f, 1.0f);
        const float s = std::clamp(blend[c], 0.0f, 1.0f);
        float res = s;
        switch (mode) {
            case ScBlendMode::Default:
                res = s;
                break;
            case ScBlendMode::Add:
            case ScBlendMode::LinearDodge:
                res = scalar_linear_dodge(b, s);
                break;
            case ScBlendMode::FastMultiply:
            case ScBlendMode::Multiply:
                res = b * s;
                break;
            case ScBlendMode::FastScreen:
            case ScBlendMode::Screen:
                res = 1.0f - (1.0f - b) * (1.0f - s);
                break;
            case ScBlendMode::Exclusion:
                res = b + s - 2.0f * b * s;
                break;
            case ScBlendMode::FastDarken:
            case ScBlendMode::Darken:
                res = std::min(b, s);
                break;
            case ScBlendMode::FastLighten:
            case ScBlendMode::Lighten:
                res = std::max(b, s);
                break;
            case ScBlendMode::Difference:
                res = std::fabs(b - s);
                break;
            case ScBlendMode::Overlay:
                res = scalar_overlay(b, s);
                break;
            case ScBlendMode::ColorBurn:
                res = scalar_color_burn(b, s);
                break;
            case ScBlendMode::ColorDodge:
                res = scalar_color_dodge(b, s);
                break;
            case ScBlendMode::HardLight:
                res = scalar_overlay(s, b);
                break;
            case ScBlendMode::SoftLight:
                res = scalar_soft_light(b, s);
                break;
            case ScBlendMode::LinearBurn:
                res = scalar_linear_burn(b, s);
                break;
            case ScBlendMode::LinearLight:
                res = scalar_linear_light(b, s);
                break;
            case ScBlendMode::Subtract:
                res = std::max(b - s, 0.0f);
                break;
            case ScBlendMode::VividLight:
                res = scalar_vivid_light(b, s);
                break;
            default:
                res = s;
                break;
        }
        out[c] = std::clamp(res * op + b * (1.0f - op), 0.0f, 1.0f);
    }
}

} // namespace ark_scenecontrol_ext
