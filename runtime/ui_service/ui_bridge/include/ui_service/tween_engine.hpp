#pragma once

#include "ark/core/owned_callback.hpp"

#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

#include "ui_service/cocos_bridge.hpp"
#include "ui_service/tween_port.hpp"

namespace ark::runtime {

/**
 * Cross-platform Frame-Driven Tween & Visual Effects Engine.
 */
class TweenEngine : public ITweenPort {
public:
    explicit TweenEngine(CocosBridge& bridge);
    ~TweenEngine() override = default;

    [[nodiscard]] static float evaluate_ease(EaseType ease, float t) noexcept;
    [[nodiscard]] static EaseType parse_ease(std::string_view name) noexcept;

    ArkTweenHandle start(TweenSpec spec) override;
    void tag_owner(ArkTweenHandle id, std::string_view owner_mod_id) override;
    bool cancel(ArkTweenHandle id) override;
    size_t cancel_for_node(ArkNodeHandle target) override;
    size_t cancel_for_scene(void* scene_ptr) override;
    size_t unregister_mod(std::string_view owner_mod_id) override;
    void clear() override;

    ArkTweenHandle fx_fade(ArkNodeHandle target, uint8_t from_alpha, uint8_t to_alpha,
                           float duration_sec, EaseType ease = EaseType::OutQuad, float delay_sec = 0.0f) override;
    ArkTweenHandle fx_move(ArkNodeHandle target, float to_x, float to_y,
                           float duration_sec, EaseType ease = EaseType::OutCubic, float delay_sec = 0.0f) override;
    ArkTweenHandle fx_scale(ArkNodeHandle target, float to_sx, float to_sy,
                            float duration_sec, EaseType ease = EaseType::OutBack, float delay_sec = 0.0f) override;
    ArkTweenHandle fx_rotate(ArkNodeHandle target, float from_deg, float to_deg,
                             float duration_sec, EaseType ease = EaseType::OutCubic, float delay_sec = 0.0f) override;
    ArkTweenHandle fx_shake(ArkNodeHandle target, float intensity_px, float duration_sec) override;
    ArkTweenHandle fx_flash(ArkNodeHandle target, uint8_t peak_opacity, float duration_sec) override;
    ArkTweenHandle fx_pulse(ArkNodeHandle target, float min_scale, float max_scale, float half_period_sec) override;
    ArkTweenHandle fx_bar_to(ArkNodeHandle bar_root, float to_progress,
                             float duration_sec, EaseType ease = EaseType::OutCubic) override;
    ArkTweenHandle fx_shader_float(ArkNodeHandle target, std::string uniform_name,
                                   float from_val, float to_val,
                                   float duration_sec, EaseType ease = EaseType::OutQuad) override;

    size_t tick(float dt) override;
    [[nodiscard]] size_t active_count() const override;

private:
    core::ResourceDomain ownership_;
    struct ActiveTween {
        ArkTweenHandle id = 0;
        void* owner_scene = nullptr;
        TweenSpec spec;
        core::OwnerToken owner = core::current_owner();
        float elapsed = 0.0f;
        int32_t cycles_done = 0;
        bool reversing = false;
        bool initialized = false;
    };

    void apply_tween(const ActiveTween& tw, float eased_t);

    CocosBridge& bridge_;
    mutable std::mutex mutex_;
    std::vector<ActiveTween> tweens_;
    ArkTweenHandle next_id_ = 1;
};

} // namespace ark::runtime
