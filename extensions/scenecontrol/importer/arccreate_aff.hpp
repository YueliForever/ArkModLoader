#pragma once

#include "arccreate_chart_ir.hpp"
#include "arccreate_native_exporter.hpp"

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace ark_scenecontrol_ext {

struct AcAffParseOptions {
    std::function<std::optional<std::string>(std::string_view sanitized_rel_path)> resolve_file;
    std::string base_dir;
    int max_include_depth = 4; /* Hard-clamped to <= 4 */
    std::string root_filename; /* Optional relative filename for root provenance & self-cycle check */
};

struct AcAffParseResult {
    bool ok = false;
    std::string error;
    std::shared_ptr<const AcChartDocument> document;
    std::vector<std::string> warnings;
};

struct AcAffCompileResult {
    bool ok = false;
    std::string error;
    int32_t audio_offset = 0;
    float density_factor = 1.0f;
    bool has_density_factor = false;
    int32_t max_event_ms = 0;
    std::string native_aff;
    std::vector<AcTimingGroup> timing_groups;
    std::unordered_map<std::string, int32_t> group_name_to_id;
    std::vector<AcScenecontrolEvent> scenecontrol_events;
    std::vector<AcCameraEvent> camera_events;
    std::vector<AcTimingPoint> timing_points;
    std::vector<AcWideArcTap> wide_arctaps;
    std::vector<std::string> warnings;
    bool modified_for_native = false;

    /* SC-P6 full immutable Chart IR & native-export lossy manifest */
    std::shared_ptr<const AcChartDocument> document;
    std::vector<AcNativeLossyItem> lossy_items;

    [[nodiscard]] int32_t effective_end_ms(int32_t audio_length_ms,
                                           bool has_scenecontrol_graph = false) const noexcept;
};

/**
 * Pure C++20 ArcCreate AFF dialect parser, reference expander, and native compatibility facade
 * owned by `ark.scenecontrol`.
 *
 * Completely independent from the kernel's native AFF parser:
 *  - Stage 1/2/3 (`parse_document`): reads, safely expands `include`/`fragment` (depth <= 4),
 *    and produces a complete, immutable `AcChartDocument` Chart IR with stable EventIds,
 *    per-instance fragment provenance, explicit parent-arc -> child-arctap links, raw
 *    unclamped values, negative timestamps, resource references, and structured diagnostics.
 *  - Stage 4 (`export_native` / `ArcCreateNativeAffExporter`): converts `const AcChartDocument&`
 *    into a native-lexer-safe `.aff` with an explicit lossy-field manifest without mutating IR.
 *  - Legacy facade (`compile`): runs `parse_document` + `export_native` and populates
 *    `AcAffCompileResult` so existing callers receive identical compatibility output plus IR.
 */
class ArcCreateAffCompiler {
public:
    [[nodiscard]] static std::optional<std::string> read_song_file(
        const std::string& base_dir, std::string_view relative_path);
    [[nodiscard]] static std::optional<std::string> sanitize_include_path(std::string_view raw_path);
    [[nodiscard]] static AcScenecontrolArg parse_scenecontrol_arg(std::string_view raw_token);

    [[nodiscard]] static AcAffParseResult parse_document(std::string_view aff_text,
                                                         const AcAffParseOptions& options = {});
    [[nodiscard]] static AcNativeExportResult export_native(const AcChartDocument& doc);
    [[nodiscard]] static AcAffCompileResult compile(std::string_view aff_text,
                                                    const AcAffParseOptions& options = {});
};

} // namespace ark_scenecontrol_ext
