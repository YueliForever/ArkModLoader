#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>

#include "host/node_handle.hpp"

namespace ark::runtime {

using ArkTweenHandle = uint64_t;
constexpr ArkTweenHandle kInvalidTweenHandle = 0;

enum class EaseType : uint8_t {
    Linear = 0,
    InQuad,
    OutQuad,
    InOutQuad,
    InCubic,
    OutCubic,
    InOutCubic,
    OutExpo,
    OutBack
};

enum class TweenProperty : uint8_t {
    Position = 0,
    Scale,
    Opacity,
    Rotation,
    BarProgress,
    ShaderFloat,
    Shake
};

struct TweenSpec {
    ArkNodeHandle target = kInvalidNodeHandle;
    TweenProperty property = TweenProperty::Opacity;
    EaseType ease = EaseType::OutCubic;

    float from_a = 0.0f;
    float from_b = 0.0f;
    float to_a = 0.0f;
    float to_b = 0.0f;
    std::string shader_uniform;

    float duration_sec = 0.3f;
    float delay_sec = 0.0f;
    bool ping_pong = false;
    int32_t repeat_count = 1;
    std::string owner_mod_id;
    std::function<void()> on_complete;
};

/**
 * Narrow Pure-Virtual Service Port for Frame-Driven Tweens & Visual Effects (`ui_bridge`).
 */
class ITweenPort {
public:
    static constexpr std::string_view kPortName = "ITweenPort";

    virtual ~ITweenPort() = default;

    virtual ArkTweenHandle start(TweenSpec spec) = 0;
    virtual void tag_owner(ArkTweenHandle id, std::string_view owner_mod_id) = 0;
    virtual bool cancel(ArkTweenHandle id) = 0;
    virtual size_t cancel_for_node(ArkNodeHandle target) = 0;
    virtual size_t cancel_for_scene(void* scene_ptr) = 0;
    virtual size_t unregister_mod(std::string_view owner_mod_id) = 0;
    virtual void clear() = 0;

    virtual ArkTweenHandle fx_fade(ArkNodeHandle target, uint8_t from_alpha, uint8_t to_alpha,
                                   float duration_sec, EaseType ease = EaseType::OutQuad, float delay_sec = 0.0f) = 0;
    virtual ArkTweenHandle fx_move(ArkNodeHandle target, float to_x, float to_y,
                                   float duration_sec, EaseType ease = EaseType::OutCubic, float delay_sec = 0.0f) = 0;
    virtual ArkTweenHandle fx_scale(ArkNodeHandle target, float to_sx, float to_sy,
                                    float duration_sec, EaseType ease = EaseType::OutBack, float delay_sec = 0.0f) = 0;
    virtual ArkTweenHandle fx_rotate(ArkNodeHandle target, float from_deg, float to_deg,
                                     float duration_sec, EaseType ease = EaseType::OutCubic, float delay_sec = 0.0f) = 0;
    virtual ArkTweenHandle fx_shake(ArkNodeHandle target, float intensity_px, float duration_sec) = 0;
    virtual ArkTweenHandle fx_flash(ArkNodeHandle target, uint8_t peak_opacity, float duration_sec) = 0;
    virtual ArkTweenHandle fx_pulse(ArkNodeHandle target, float min_scale, float max_scale, float half_period_sec) = 0;
    virtual ArkTweenHandle fx_bar_to(ArkNodeHandle bar_root, float to_progress,
                                     float duration_sec, EaseType ease = EaseType::OutCubic) = 0;
    virtual ArkTweenHandle fx_shader_float(ArkNodeHandle target, std::string uniform_name,
                                           float from_val, float to_val,
                                           float duration_sec, EaseType ease = EaseType::OutQuad) = 0;

    virtual size_t tick(float dt) = 0;
    [[nodiscard]] virtual size_t active_count() const = 0;
};

[[nodiscard]] float evaluate_tween_ease(EaseType ease, float t) noexcept;
[[nodiscard]] EaseType parse_tween_ease(std::string_view name) noexcept;

} // namespace ark::runtime
