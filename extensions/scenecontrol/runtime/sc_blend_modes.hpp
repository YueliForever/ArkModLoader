#pragma once

#include <cstdint>
#include <string>
#include <string_view>

#include "ark_graphics_post_api.h"

namespace ark_scenecontrol_ext {

/**
 * Canonical 22 ArcCreate scenecontrol material blend modes (matching `Scene.cs`
 * `GetMaterial` verbatim, with `"add"` and `"fastadd"` aliased to `Add`).
 */
enum class ScBlendMode : uint8_t {
    // Tier 1: Hardware fixed-function glBlendFunc / glBlendEquation (zero extra pass)
    Default = 0,
    Add,           // "add" / "fastadd"
    FastMultiply,  // "fastmultiply"
    FastScreen,    // "fastscreen"
    Exclusion,     // "exclusion" (exact D + P - 2DP via ONE_MINUS_DST_COLOR, ONE_MINUS_SRC_COLOR + zero alpha)
    FastDarken,    // "fastdarken" (GL_MIN)
    FastLighten,   // "fastlighten" (GL_MAX)

    // Tier 2: Destination-color-reading modes (FBFetch single-pass -> disjoint GrabPass -> honest degrade)
    Difference,    // "difference"
    Overlay,       // "overlay"
    Multiply,      // "multiply"
    Screen,        // "screen"
    Darken,        // "darken"
    Lighten,       // "lighten"
    ColorBurn,     // "colorburn"
    ColorDodge,    // "colordodge"
    HardLight,     // "hardlight"
    SoftLight,     // "softlight"
    LinearBurn,    // "linearburn"
    LinearDodge,   // "lineardodge"
    LinearLight,   // "linearlight"
    Subtract,      // "subtract"
    VividLight,    // "vividlight"

    Count
};

inline constexpr size_t kScBlendModeCount = static_cast<size_t>(ScBlendMode::Count);
static_assert(kScBlendModeCount == 22u, "ArcCreate defines exactly 22 scenecontrol blend modes");

enum class ScBlendTier : uint8_t {
    Tier1Hardware = 1,
    Tier2DestinationRead = 2,
};

enum class ScBlendStrategy : uint8_t {
    HardwareBlend = 0,
    FramebufferFetchSinglePass = 1,
    GrabPassScratch = 2,
    HonestDegradedHardware = 3,
};

enum class ScBlendDiagnosticCode : uint8_t {
    None = 0,
    BlendEquationUnavailable = 1,
    NoFbFetchNonZeroGlobalZ = 2,
    NoFbFetchOverlappingDraws = 3,
    CustomShaderUnavailable = 4,
    ProgramCompileOrAttachFailed = 5,
    GrabPassUnavailable = 6,
};

struct ScBlendPlan {
    ScBlendMode mode = ScBlendMode::Default;
    ScBlendTier tier = ScBlendTier::Tier1Hardware;
    ScBlendStrategy strategy = ScBlendStrategy::HardwareBlend;
    uint32_t blend_src = 0x0302u; // GL_SRC_ALPHA
    uint32_t blend_dst = 0x0303u; // GL_ONE_MINUS_SRC_ALPHA
    uint32_t blend_equation = ARK_BLEND_EQ_ADD;
    bool premultiply_zero_alpha = false;
    bool degraded = false;
    ScBlendDiagnosticCode diagnostic_code = ScBlendDiagnosticCode::None;
    std::string_view diagnostic_reason{};
    const char* program_key = nullptr;
};

[[nodiscard]] ScBlendMode parse_sc_blend_mode(std::string_view name, bool* out_known = nullptr) noexcept;
[[nodiscard]] std::string_view sc_blend_mode_name(ScBlendMode mode) noexcept;
[[nodiscard]] ScBlendTier sc_blend_mode_tier(ScBlendMode mode) noexcept;
[[nodiscard]] bool sc_blend_mode_reads_destination(ScBlendMode mode) noexcept;

/**
 * Resolves the concrete rendering strategy for `mode` given host GPU capabilities
 * (`ArkGraphicsPostAPI::get_capabilities()`), the target node's `global_z`, and
 * whether `ScGraph::draws_disjoint()` proved that all destination-reading draws
 * are pairwise temporally/spatially disjoint.
 *
 * Strictly zero heap allocations. Never returns an opaque/silent black fallback:
 * whenever exact execution is impossible, returns `HonestDegradedHardware` with a
 * non-empty `diagnostic_code` and `diagnostic_reason`.
 */
[[nodiscard]] ScBlendPlan resolve_blend_plan(ScBlendMode mode,
                                             uint32_t graphics_post_caps,
                                             float global_z,
                                             bool draws_disjoint) noexcept;

/**
 * Builds the vertex shader shared by UV-transformed and Tier-2 FBFetch/GrabPass sprites.
 */
[[nodiscard]] std::string_view build_blend_vertex_shader() noexcept;

/**
 * Builds the GLSL ES fragment shader for Tier-2 modes under either
 * `FramebufferFetchSinglePass` (`GL_EXT_shader_framebuffer_fetch` or
 * `GL_ARM_shader_framebuffer_fetch` via `gl_LastFragData[0]`) or `GrabPassScratch`
 * (reading `u_arkGrabTex` via `u_arkGrabViewport`), matching ArcCreate's
 * `BlendModes.cginc` + `.shader` formulas.
 */
[[nodiscard]] std::string build_blend_fragment_shader(ScBlendMode mode,
                                                      ScBlendStrategy strategy,
                                                      bool arm_fbfetch = false);

/**
 * Exact CPU reference evaluator for all 22 ArcCreate blend modes (clamped [0,1] RGB),
 * used for shader parity verification and unit tests.
 */
void eval_blend_mode_rgb(ScBlendMode mode,
                         const float base[3],
                         const float blend[3],
                         float opacity,
                         float out[3]) noexcept;

} // namespace ark_scenecontrol_ext
