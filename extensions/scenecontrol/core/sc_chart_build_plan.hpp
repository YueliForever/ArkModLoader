#pragma once

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "ark_chart_pipeline_api.h"
#include "ark_note_group_render_api.h"
#include "sc_graph.hpp"
#include "../importer/arccreate_aff.hpp"
#include "../importer/arccreate_provenance.hpp"

namespace ark_scenecontrol_ext {

enum class AcBuildTrigger : uint8_t {
    Unknown = 0,
    ColdStart = 1,
    Retry = 2,
    HotRebuild = 3,
};

enum class AcBuildOwnerKind : uint8_t {
    CompatTextBridge = 0,
    IrDirectExtension = 1,
    HostStructuredInspect = 2,
    Blocked = 3,
};

struct AcBuildCategoryEntry {
    std::string category;
    AcBuildOwnerKind owner = AcBuildOwnerKind::CompatTextBridge;
    std::string detail;
};

enum class AcScSourceKind : uint8_t {
    None = 0,
    ScJson = 1,
    LuaCompiled = 2,
};

struct AcChartBuildReport {
    AcBuildTrigger trigger = AcBuildTrigger::Unknown;
    AcScSourceKind scenecontrol_source = AcScSourceKind::None;
    std::string origin;
    std::string song_id;
    int32_t difficulty = -1;
    uint64_t scene_generation = 0;

    uint32_t host_capability_flags = 0;
    uint32_t host_stage_flags = 0;
    bool direct_note_ctor_supported = false;
    bool used_text_bridge = false;
    bool emitted_lowered_text = false;
    bool used_source_aff = false;
    bool replaced_by_edited_aff = false;
    bool provenance_loaded = false;
    bool dependency_stale = false;
    AcProvenanceOrigin source_origin = AcProvenanceOrigin::DirectAff;
    std::string dependency_fingerprint;
    std::vector<std::string> stale_dependencies;
    uint32_t ir_note_count = 0;
    int32_t ir_duration_ms = 0;
    uint32_t ir_wide_arctap_count = 0;

    bool ok = false;
    bool rolled_back = false;
    std::string failed_stage;
    std::string error;
    std::string direct_ctor_blocker;
    std::vector<AcBuildCategoryEntry> categories;
    std::vector<AcDiagnostic> diagnostics;
};

struct AcChartBuildRequest {
    std::string_view origin;
    std::string song_id;
    int32_t difficulty = -1;
    uint64_t scene_generation = 0;
    std::string song_root;
    std::string chart_stem;
    std::string_view incoming_aff_text;
    std::string cache_dir;
    bool prefer_lua_over_sc_json = false;

    bool had_active_chart = false;
    std::string_view prev_song_id;
    uint64_t prev_generation = 0;

    ArkChartBuildCaps host_caps{};
    bool has_host_caps = false;

    std::function<std::optional<std::string>(const std::string& rel_path)> read_song_file;
    std::function<bool(std::string_view songlist_json, int32_t difficulty,
                       std::vector<ArkArcColorEntry>& out_palette)> parse_palette;
    std::function<bool(std::string_view stage_name)> inject_failure_at_stage;
};

struct AcStagedChartBuild {
    std::string song_id;
    int32_t difficulty = -1;
    uint64_t scene_generation = 0;
    std::string song_root;
    std::string chart_stem;
    std::vector<ArkArcColorEntry> palette;
    AcAffCompileResult aff;
    std::optional<ark_scenecontrol::ScGraph> graph;
    bool lower_needed = false;
    AcChartBuildReport report;
};

class ScChartBuildPlanner {
public:
    static AcBuildTrigger classify_trigger(std::string_view origin,
                                           bool had_active_chart,
                                           std::string_view prev_song_id,
                                           std::string_view new_song_id,
                                           uint64_t prev_gen,
                                           uint64_t new_gen) noexcept;

    static std::vector<AcBuildCategoryEntry> build_category_matrix(uint32_t host_caps,
                                                                   const AcChartDocument* doc,
                                                                   bool used_text_bridge);

    static bool stage_chart_build(const AcChartBuildRequest& req, AcStagedChartBuild& out_staged);
};

} // namespace ark_scenecontrol_ext
