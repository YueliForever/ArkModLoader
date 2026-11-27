#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <optional>
#include <utility>

#include "ark_input_pipeline_api.h"
#include "game/views/gameplay_views.hpp"

namespace ark::runtime {

/**
 * Unidirectional Gameplay -> Input Pipeline Extension Interface.
 *
 * Breaks the former `GameplayContext <-> AdvancedInputService` cyclic dependency:
 *  - `gameplay_service` depends ONLY on this abstract interface (zero includes from `input_pipeline/`).
 *  - `AdvancedInputService` (`input_pipeline/`) implements `IGameplayInputDelegate` and depends
 *    unidirectionally on `GameplayContext`.
 */
class IGameplayInputDelegate {
public:
    virtual ~IGameplayInputDelegate() = default;

    virtual void on_touch_begin(void* game_model, int32_t touch_id, float design_x, float design_y) = 0;

    [[nodiscard]] virtual bool has_dynamic_area(const void* logic_note) const = 0;
    [[nodiscard]] virtual bool evaluate_dynamic_area_for_note(const void* logic_note,
                                                              int32_t now_ms,
                                                              ArkDynamicAreaBounds& out_bounds) const = 0;
    [[nodiscard]] virtual std::optional<std::pair<float, float>> arctap_span_for(
        const void* logic_arctap) const = 0;

    /**
     * Pure geometric helper matching native 0x8B9208 (fcvtzs w11, s8) + 0x8B9284..0x8B9290:
     * `(90 + trunc(width_px * 212 / 446.25)) * cam_scale`.
     */
    [[nodiscard]] static float authored_arctap_half_width(float width_px, float cam_scale = 1.0f) noexcept {
        if (!std::isfinite(width_px) || width_px <= 0.0f ||
            !std::isfinite(cam_scale) || cam_scale <= 0.0f) {
            return bindings::GameplayConstants::kWorldArcTapHalfWidth *
                   (std::isfinite(cam_scale) && cam_scale > 0.0f ? cam_scale : 1.0f);
        }
        const float pad = std::max(0.0f, std::trunc(width_px * (212.0f / 446.25f)));
        return (90.0f + pad) * cam_scale;
    }
};

} // namespace ark::runtime
