#pragma once

/**
 * Standalone First-Party ArcCreate Scenecontrol & .arcpkg Extension (`ark.scenecontrol`).
 *
 * Compiles strictly against public `sdk/c_api/` + `sdk/cpp/` headers and intra-extension
 * pure C++20 modules ONLY (zero `core/`, `runtime/`, `bindings/`, or kernel libs).
 */

#include <atomic>
#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "ark_api.h"
#include "ark_chart_pipeline_api.h"
#include "ark_audio_api.h"
#include "ark_extension_lifetime.hpp"
#include "ark_gameplay_api.h"
#include "ark_gameplay_visuals_api.h"
#include "ark_graphics_media_api.h"
#include "ark_graphics_post_api.h"
#include "ark_host_lua_bridge_api.h"
#include "ark_input_judge_ext_api.h"
#include "ark_input_pipeline_api.h"
#include "ark_note_group_render_api.h"
#include "ark_platform_bridge_api.h"
#include "ark_scenecontrol_api.h"
#include "ark_sdk.hpp"
#include "ark_ui_tree_api.h"

#include "compiler/sc_lua_compiler.hpp"
#include "core/sc_chart_build_plan.hpp"
#include "core/sc_chart_timeline.hpp"
#include "core/sc_graph.hpp"
#include "core/sc_note_identity.hpp"
#include "importer/arccreate_aff.hpp"
#include "importer/arccreate_package.hpp"
#include "runtime/sc_camera_adapter.hpp"
#include "runtime/sc_fft_adapter.hpp"
#include "runtime/sc_input_judge_adapter.hpp"
#include "runtime/sc_layer_runtime.hpp"
#include "runtime/sc_legacy_specialscene.hpp"
#include "runtime/sc_notegroup_adapter.hpp"
#include "runtime/sc_post_adapter.hpp"

namespace ark_scenecontrol_ext {

struct AppliedWideArctapSpan {
    AcEventId event_id = kInvalidEventId;
    AcEventId parent_arc_id = kInvalidEventId;
    void* logic_chart = nullptr;
    void* logic_arctap = nullptr;
    float center_x = 0.0f;
    float half_width_px = 0.0f;
    float visual_scale_x_px = 0.0f;
    uint64_t session_generation = 0;
};

class StandaloneScenecontrolExtension {
public:
    StandaloneScenecontrolExtension() = default;
    ~StandaloneScenecontrolExtension();

    StandaloneScenecontrolExtension(const StandaloneScenecontrolExtension&) = delete;
    StandaloneScenecontrolExtension& operator=(const StandaloneScenecontrolExtension&) = delete;

    bool init(const ArkModContext* ctx, const ArkHostAPI* host);
    void shutdown();

    [[nodiscard]] ArkScenecontrolStatus status_snapshot() const;
    [[nodiscard]] bool is_arcpkg_file(std::string_view archive_path) const;

    bool import_arcpkg(std::string_view archive_path, std::string_view output_root,
                       ArkArcpkgImportSummary* out_summary, std::string* out_err) const;
    [[nodiscard]] std::optional<ArkArcpkgImportSummary> import_arcpkg_opt(
        std::string_view archive_path, std::string_view output_root) const;
    [[nodiscard]] std::string import_arcpkg_manifest(
        std::string_view archive_path, std::string_view output_root,
        std::string_view options_json) const;

    bool lower_arccreate_aff(std::string_view aff_text, std::string_view song_dir,
                             std::string* out_native_aff, std::string* out_err) const;
    [[nodiscard]] std::optional<std::string> lower_arccreate_aff_opt(
        std::string_view aff_text, std::string_view song_dir) const;

    bool load_sc_json(std::string_view source_id, std::string_view json_utf8,
                      uint32_t available_context, std::string* out_err);
    bool load_sc_json_lua(std::string_view source_id, std::string_view json_utf8,
                          int32_t available_context, std::string* out_err);

    bool compile_lua_dir(std::string_view source_id, std::string_view scenecontrol_dir,
                         std::string_view chart_stem, std::string_view aff_text,
                         uint32_t available_context, bool export_sc_json,
                         std::string* out_json, std::string* out_err);
    bool compile_lua_dir_lua(std::string_view source_id, std::string_view scenecontrol_dir,
                             std::string_view chart_stem, std::string_view aff_text,
                             int32_t available_context, std::string* out_err);

    bool sample_active(double timing_ms, double score, double combo,
                       double bpm, bool is_mirror_on) noexcept;
    void reset_active(bool reset_random) noexcept;
    void clear_active() noexcept;
    void unregister_mod(std::string_view mod_id) noexcept;
    bool prepare_chart(const ArkAffSourceInfo& info, std::string_view text,
                       ArkAffWriteFn writer, void* writer_ctx);
    void on_gameplay_frame_tick() noexcept;
    void on_gameplay_teardown() noexcept;

    [[nodiscard]] const ArkHostLuaBridgeAPI* lua_bridge() const noexcept { return sdk_.lua(); }
    [[nodiscard]] const ArkModContext* mod_context() const noexcept { return sdk_.ctx(); }
    [[nodiscard]] std::shared_ptr<const AcChartDocument> active_document() const;
    [[nodiscard]] AcChartSessionHandle active_session() const;
    [[nodiscard]] AcFrameTimeSnapshot last_frame_time() const;
    [[nodiscard]] AcChartBuildReport last_build_report() const;
    [[nodiscard]] AcIdentityBindSummary last_identity_bind_summary() const;

private:
    ArcCreateZipOps make_zip_ops() const noexcept;
    void ensure_visual_apis_imported() noexcept;

    void clear_active_locked() noexcept;
    void log_callback_exception(const char* where, const char* what) noexcept;
    bool prepare_chart_impl(const ArkAffSourceInfo& info, std::string_view text,
                            ArkAffWriteFn writer, void* writer_ctx);
    void on_gameplay_frame_tick_impl();
    void on_logic_post_build_wide_arctaps_impl(void* logic_chart);
    void on_logic_post_build_wide_arctaps(void* logic_chart) noexcept;
    void on_logic_chart_destroyed(void* logic_chart) noexcept;
    void apply_wide_arctap_spans_locked() noexcept;
    void activate(std::string id, std::optional<ark_scenecontrol::ScGraph> graph,
                  std::optional<AcAffCompileResult> aff, uint32_t mask,
                  int32_t difficulty = -1, uint64_t generation = 0,
                  std::span<const ArkArcColorEntry> palette = {},
                  bool from_chart_build = false);

    const ArkChartPipelineAPI* chart_api_ = nullptr;
    const ArkInputPipelineAPI* input_pipeline_api_ = nullptr;
    uint64_t chart_hook_ = 0;
    uint64_t logic_post_hook_ = 0;
    uint64_t chart_destroy_hook_ = 0;
    std::vector<AppliedWideArctapSpan> applied_wide_spans_;
    bool wide_spans_pending_reapply_ = false;
    int32_t active_difficulty_ = -1;
    uint64_t active_generation_ = 0;
    bool awaiting_first_frame_ = false;
    std::vector<ArkArcColorEntry> active_palette_;
    ark::sdk::HostClient sdk_;
    ark::sdk::SubscriptionBag subs_;
    ark::sdk::ScopedModApiExport api_export_;
    const ArkPlatformBridgeAPI* platform_ = nullptr;
    const ArkAudioAPI* audio_api_ = nullptr;
    const ArkGameplayVisualsAPI* visuals_api_ = nullptr;
    const ArkGraphicsMediaAPI* media_api_ = nullptr;
    const ArkGraphicsPostAPI* graphics_post_api_ = nullptr;
    const ArkUiTreeAPI* ui_api_ = nullptr;
    const ArkNoteGroupRenderAPI* notegroup_api_ = nullptr;
    const ArkInputJudgeExtAPI* input_judge_api_ = nullptr;
    bool lua_registered_ = false;
    std::string cache_dir_;

    mutable std::mutex mutex_;
    bool has_active_graph_ = false;
    bool has_compiled_aff_ = false;
    bool pending_discontinuity_ = true;
    uint64_t next_session_generation_ = 1u;
    AcChartSessionHandle active_session_{};
    std::shared_ptr<const AcChartDocument> active_doc_;
    AcChartTimeline active_timeline_;
    AcNoteIdentityTable note_identity_;
    AcFrameTimeSnapshot last_frame_time_{};
    AcChartBuildReport last_build_report_{};
    std::string active_source_id_;
    ark_scenecontrol::ScGraph active_graph_;
    ark_scenecontrol::ScCapabilityReport active_caps_;
    AcAffCompileResult active_aff_;
    ScCameraAdapter camera_adapter_;
    ScFftAdapter fft_adapter_;
    ScInputJudgeAdapter input_judge_adapter_;
    ScNoteGroupAdapter notegroup_adapter_;
    ScLayerRuntime layer_runtime_;
    size_t reported_layer_diagnostics_ = 0;
    ScVideoBackgroundController video_bg_controller_;
    std::vector<std::string> pending_video_resources_;
    unsigned video_attempts_ = 0;
    unsigned video_retry_frames_ = 0;
    ScLegacySpecialSceneAdapter legacy_specialscene_;
    ScPostProcessAdapter post_adapter_;
};

ark::sdk::ExtensionCallGate<StandaloneScenecontrolExtension>::Lease active_extension() noexcept;
bool register_scenecontrol_lua_namespace(const ArkModContext* ctx, const ArkHostLuaBridgeAPI* lua);
void unregister_scenecontrol_lua_namespace(const ArkModContext* ctx, const ArkHostLuaBridgeAPI* lua);

} // namespace ark_scenecontrol_ext
