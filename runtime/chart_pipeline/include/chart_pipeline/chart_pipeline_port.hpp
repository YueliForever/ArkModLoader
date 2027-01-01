#pragma once

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>

#include "ark_chart_pipeline_api.h"

namespace ark::runtime {

// Borrowed strings are valid for this synchronous preprocessing pass only.
struct AffPreprocessContext {
    std::string_view origin = "unknown";
    std::string_view song_id{};
    int32_t difficulty = -1;
    uint64_t scene_generation = 0;
    uint64_t revision = 0;
    std::optional<uint32_t> parse_mode{};
    uint64_t pass_id = 0;
    std::string_view aff_path{};
};

/**
 * Narrow Pure-Virtual Service Port for Native Chart Compilation Seams (`chart_pipeline`).
 */
class IChartPipelinePort {
public:
    static constexpr std::string_view kPortName = "IChartPipelinePort";

    virtual ~IChartPipelinePort() = default;

    [[nodiscard]] virtual std::optional<float> authored_arctap_width(const void* logic_arctap) const = 0;
    [[nodiscard]] virtual bool has_aff_preprocessors() const noexcept = 0;
    [[nodiscard]] virtual bool has_aff_source_preprocessors() const noexcept { return false; }
    [[nodiscard]] virtual bool run_aff_preprocessors(std::string_view input, std::string& out_transformed,
                                                     AffPreprocessContext context = {}) const = 0;
    virtual uint64_t register_native_logic_post_build(std::string_view mod_id,
                                                      int32_t priority,
                                                      ArkLogicPostBuildFn fn,
                                                      void* user_data,
                                                      bool (*should_run)(void*) = nullptr) = 0;
    virtual bool unregister_callback(std::string_view mod_id, uint64_t handle) = 0;
    virtual void apply_render_note_effects(void* render_note, void* logic_note, uint8_t note_kind) = 0;

    using IgnoreMirrorLookupFn = std::function<bool(uint32_t group_id, size_t total_groups)>;
    virtual void set_ignore_mirror_provider(IgnoreMirrorLookupFn provider) { (void)provider; }
};

} // namespace ark::runtime
