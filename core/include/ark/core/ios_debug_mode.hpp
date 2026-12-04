#pragma once

#include <cstdint>
#include <string_view>

namespace ark::core {

/**
 * Darwin XNU `csops(2)` code-signing constants (`bsd/sys/codesign.h`) and
 * non-jailbreak iOS adaptive runtime mode policy.
 *
 * Security invariant:
 * - Default stock non-jailbreak iOS (`!cs_debugged()`) strictly stays in W^X
 *   AOT Static Bridge (`wx-static-bridge`) or VTable-only (`wx-vtable-only`) mode
 *   with ZERO runtime executable code writes and pure interpreted WebAssembly.
 * - Only when the process actively holds `CS_DEBUGGED` (e.g. SideStore JIT /
 *   StikDebug / LiveContainer debugger attachment) and adaptive dynamic mode is
 *   permitted does `IosAdaptivePolicy` unlock two-phase W^X dynamic ARM64 fallback
 *   for uncovered hook/patch sites. AOT Static Bridge ALWAYS stays primary for all
 *   covered sites, and WAMR stays pure interpreter (zero RWX, zero JIT).
 */
inline constexpr uint32_t kCsOpsStatus        = 0u;          // CS_OPS_STATUS
inline constexpr uint32_t kCsFlagValid        = 0x00000001u; // CS_VALID
inline constexpr uint32_t kCsFlagDynamicValid = 0x00000008u; // CS_DYNAMIC_VALID
inline constexpr uint32_t kCsFlagHard         = 0x00000100u; // CS_HARD
inline constexpr uint32_t kCsFlagKill         = 0x00000200u; // CS_KILL
inline constexpr uint32_t kCsFlagDebugged     = 0x10000000u; // CS_DEBUGGED

struct IosCodeSignProbeResult {
    bool probe_succeeded = false;
    uint32_t cs_flags = 0u;

    [[nodiscard]] constexpr bool cs_debugged() const noexcept {
        return probe_succeeded && ((cs_flags & kCsFlagDebugged) != 0u);
    }

    [[nodiscard]] constexpr bool cs_valid() const noexcept {
        return probe_succeeded && ((cs_flags & kCsFlagValid) != 0u);
    }
};

enum class IosExecutionMode : uint8_t {
    WxVTableOnly      = 0, // Stock non-JB iOS without AOT Static Bridge (VTable + ShadowVTable + Wasm interp)
    WxStaticBridge    = 1, // Stock non-JB iOS with AOT Static Bridge (zero runtime code writes + Wasm interp)
    CsDebuggedHybrid  = 2, // AOT Static Bridge primary + CS_DEBUGGED two-phase W^X dynamic fallback
    CsDebuggedDynamic = 3, // No AOT Static Bridge + CS_DEBUGGED two-phase W^X dynamic fallback
};

[[nodiscard]] constexpr std::string_view ios_execution_mode_name(IosExecutionMode mode) noexcept {
    switch (mode) {
        case IosExecutionMode::WxVTableOnly:      return "wx-vtable-only";
        case IosExecutionMode::WxStaticBridge:    return "wx-static-bridge";
        case IosExecutionMode::CsDebuggedHybrid:  return "cs-debugged-hybrid";
        case IosExecutionMode::CsDebuggedDynamic: return "cs-debugged-dynamic";
        default:                                  return "wx-vtable-only";
    }
}

struct IosAdaptivePolicy {
    IosExecutionMode mode = IosExecutionMode::WxVTableOnly;
    bool probe_succeeded = false;
    bool cs_debugged = false;
    uint32_t cs_flags = 0u;
    bool aot_static_bridge = false;
    bool allow_dynamic_wx_inline_fallback = false;
    bool allow_dynamic_wx_code_words = false;
    bool wasm_pure_interpreter_only = true; // Hard Redline #1: WAMR never uses JIT/RWX

    [[nodiscard]] static constexpr IosAdaptivePolicy evaluate(
        const IosCodeSignProbeResult& probe,
        bool aot_static_bridge_bound,
        bool allow_adaptive_dynamic = true) noexcept {
        IosAdaptivePolicy out{};
        out.probe_succeeded = probe.probe_succeeded;
        out.cs_flags = probe.probe_succeeded ? probe.cs_flags : 0u;
        out.cs_debugged = probe.cs_debugged();
        out.aot_static_bridge = aot_static_bridge_bound;
        out.wasm_pure_interpreter_only = true;

        const bool dynamic_unlocked = out.cs_debugged && allow_adaptive_dynamic;
        out.allow_dynamic_wx_inline_fallback = dynamic_unlocked;
        out.allow_dynamic_wx_code_words = dynamic_unlocked;

        if (dynamic_unlocked) {
            out.mode = aot_static_bridge_bound
                           ? IosExecutionMode::CsDebuggedHybrid
                           : IosExecutionMode::CsDebuggedDynamic;
        } else {
            out.mode = aot_static_bridge_bound
                           ? IosExecutionMode::WxStaticBridge
                           : IosExecutionMode::WxVTableOnly;
        }
        return out;
    }
};

} // namespace ark::core
