#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <vector>

#include "ark_gameplay_visuals_api.h"
#include "ark_graphics_post_api.h"

#include "../core/sc_graph.hpp"

namespace ark_scenecontrol_ext {

struct ScPostDiagnostic {
    uint32_t node_id = ark_scenecontrol::kInvalidNode;
    std::string effect_name;
    uint32_t effect_bit = ARK_POST_EFFECT_NONE;
    std::string reason;
};

/**
 * Pure C++20 ArcCreate PostProcess controller evaluator and `ArkGraphicsPostAPI` v1.1 adapter.
 *
 * Lives strictly inside the standalone `ark.scenecontrol` extension (zero kernel linkage).
 * - Evaluates all 9 serialized `ScNodeOp::PostProcess` controllers (`autoExposure`, `bloom`,
 *   `chromaticAberration`, `colorGrading`, `depthOfField`, `grain`, `lensDistortion`,
 *   `motionBlur`, `vignette`) into a fixed-size POD `ArkPostProcessState`.
 * - Performs ZERO heap allocations during 120Hz `update_frame()` ticks once bound and attached.
 * - Honestly reports unsupported effects (`requested_mask & ~supported_mask`, such as
 *   `depthOfField` and `motionBlur` when linear depth/velocity buffers are unavailable) via
 *   structured `ScPostDiagnostic` entries and never masks missing capabilities.
 * - Collapses zero-intensity effects out of `active_mask` so inactive frames trigger the
 *   kernel's first-line zero-GPU-cost bypass.
 */
class ScPostProcessAdapter {
public:
    static constexpr size_t kEffectCount = 9u;
    static constexpr size_t kMaxEffectChannels = 31u;

    ScPostProcessAdapter() = default;
    ~ScPostProcessAdapter();

    ScPostProcessAdapter(const ScPostProcessAdapter&) = delete;
    ScPostProcessAdapter& operator=(const ScPostProcessAdapter&) = delete;

    void bind_host_apis(const ArkModContext* ctx,
                        const ArkGameplayVisualsAPI* visuals_api,
                        const ArkGraphicsPostAPI* post_api) noexcept;

    /**
     * Scans `graph->controller_nodes()` for `ScNodeOp::PostProcess` nodes, precomputes
     * override bitmasks, varying-channel masks, and tail options.
     */
    bool bind_graph(const ark_scenecontrol::ScGraph* graph);

    /**
     * Attaches the post-processing pass to `scene_handle` (resolving active GameScene if 0)
     * at `z_order` (default `ARK_POST_Z_BEFORE_HUD` = `hudZ - 1`).
     */
    bool attach_to_scene(uint64_t scene_handle = 0u, int32_t z_order = ARK_POST_Z_BEFORE_HUD);

    /**
     * Zero-allocation 120Hz per-frame evaluation and `post_update()` push.
     * Assumes `graph->sample(ctx)` has already run for the current frame.
     */
    bool update_frame(const ark_scenecontrol::ScGraph* graph, bool discontinuity) noexcept;

    /**
     * Pure evaluation helper without host `post_update` push (for deterministic math tests).
     */
    bool evaluate_only(const ark_scenecontrol::ScGraph* graph,
                       bool discontinuity,
                       uint32_t supported_mask_override = ARK_POST_EFFECT_CORE_7) noexcept;

    void teardown() noexcept;
    void reset_all() noexcept;

    [[nodiscard]] bool has_work() const noexcept { return requested_mask_ != 0u; }
    [[nodiscard]] bool is_attached() const noexcept { return pass_id_ != 0u; }
    [[nodiscard]] uint64_t pass_id() const noexcept { return pass_id_; }
    [[nodiscard]] uint32_t requested_mask() const noexcept { return requested_mask_; }
    [[nodiscard]] uint32_t supported_mask() const noexcept { return supported_mask_; }
    [[nodiscard]] uint32_t active_mask() const noexcept { return cached_state_.active_mask; }
    [[nodiscard]] const ArkPostProcessState& cached_state() const noexcept { return cached_state_; }
    [[nodiscard]] uint64_t push_count() const noexcept { return push_count_; }
    [[nodiscard]] const std::vector<ScPostDiagnostic>& diagnostics() const noexcept { return diagnostics_; }

private:
    struct ChannelSlot {
        uint32_t ref = ark_scenecontrol::kInvalidNode;
        uint64_t last_rev = 0;
    };

    struct EffectPlan {
        uint32_t graph_node_id = ark_scenecontrol::kInvalidNode;
        uint32_t overrides = 0;
        uint32_t option = 0;
        uint32_t varying_mask = 0;
        uint8_t value_count = 0;
        std::array<ChannelSlot, kMaxEffectChannels> channels{};
        std::array<float, kMaxEffectChannels> values{};
    };

    void record_unsupported_diagnostics();
    void rebuild_state_from_effects(uint32_t allowed_mask, bool discontinuity) noexcept;
    bool sample_channels(const ark_scenecontrol::ScGraph& graph,
                         uint32_t allowed_mask,
                         bool discontinuity) noexcept;

    const ArkModContext* ctx_ = nullptr;
    const ArkGameplayVisualsAPI* visuals_api_ = nullptr;
    const ArkGraphicsPostAPI* post_api_ = nullptr;

    uint32_t requested_mask_ = 0u;
    uint32_t supported_mask_ = 0u;
    uint64_t pass_id_ = 0u;
    uint64_t push_count_ = 0u;
    uint32_t grain_seed_counter_ = 0u;
    bool sampled_once_ = false;
    bool state_dirty_ = true;

    std::array<EffectPlan, kEffectCount> effects_{};
    ArkPostProcessState cached_state_{};
    std::vector<ScPostDiagnostic> diagnostics_;
};

} // namespace ark_scenecontrol_ext
