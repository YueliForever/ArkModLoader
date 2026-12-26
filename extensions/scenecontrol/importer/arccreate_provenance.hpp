#pragma once

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "arccreate_chart_ir.hpp"

namespace ark_scenecontrol_ext {

inline constexpr uint32_t kAcProvenanceFormatVersion = 1u;
inline constexpr const char* kAcProvenanceCompilerVersion = "ark.sc.p13.v1";
inline constexpr const char* kAcProvenanceArcCreateBaseline = "a00f94ca602b990bc15d7ca530434da9f875d152";

enum class AcProvenanceOrigin : uint8_t {
    Unknown = 0,
    CompatExport = 1,   // Lossy native compat AFF exported alongside authoritative .source/<stem>.aff
    EditorSaved = 2,    // Saved by Chart Studio / editor
    UserReplaced = 3,   // User manually replaced or modified <stem>.aff (breaks compat-export link)
    LegacyMigrated = 4, // Pre-P13 song folder with .source/<stem>.aff but no provenance manifest
    DirectAff = 5,      // Direct AFF with no .source/ shadow file
};

[[nodiscard]] const char* provenance_origin_name(AcProvenanceOrigin origin) noexcept;
[[nodiscard]] AcProvenanceOrigin parse_provenance_origin(std::string_view name) noexcept;

struct AcProvenanceDep {
    std::string rel_path;
    std::string hash_hex;
};

struct AcChartProvenance {
    uint32_t format_version = kAcProvenanceFormatVersion;
    std::string compiler_version = kAcProvenanceCompilerVersion;
    std::string arccreate_baseline = kAcProvenanceArcCreateBaseline;
    std::string chart_stem;
    AcProvenanceOrigin origin = AcProvenanceOrigin::CompatExport;

    std::string source_aff_hash;
    std::string exported_native_aff_hash;
    std::string ir_content_fingerprint;

    uint32_t ir_note_count = 0;
    int32_t ir_duration_ms = 0;
    int32_t ir_audio_offset = 0;
    uint32_t ir_wide_arctap_count = 0;
    uint32_t ir_timing_group_count = 0;

    std::vector<AcProvenanceDep> dependencies;
};

struct AcSlotSourceDecision {
    AcProvenanceOrigin resolved_origin = AcProvenanceOrigin::DirectAff;
    bool use_source_aff = false;
    bool provenance_loaded = false;
    bool dependency_stale = false;
    std::vector<std::string> stale_dependencies;
    std::string combined_dependency_fingerprint;
};

[[nodiscard]] std::string fnv1a64_hex(std::string_view data);

void compute_ir_summary_stats(const AcChartDocument& doc,
                              uint32_t& out_note_count,
                              int32_t& out_duration_ms,
                              uint32_t& out_wide_arctap_count,
                              uint32_t& out_timing_group_count) noexcept;

[[nodiscard]] std::string serialize_provenance_json(const AcChartProvenance& prov);
[[nodiscard]] bool parse_provenance_json(std::string_view json, AcChartProvenance& out);

/**
 * Deterministically classifies the active chart source for `<stem>.aff` without
 * ever guessing wide-arctap widths or scripts from lossy exported native AFF:
 *  - Verified CompatExport (provenance present, incoming matches exported hash,
 *    and .source/<stem>.aff matches recorded source hash) -> authoritative .source/<stem>.aff
 *  - Modified incoming AFF (hash != exported_native_aff_hash) -> UserReplaced (use incoming AFF)
 *  - Any dependency (fragment/include/.sc.json/Lua) whose current hash differs from
 *    recorded provenance -> dependency_stale=true + fresh combined_dependency_fingerprint
 */
[[nodiscard]] AcSlotSourceDecision classify_slot_source(
    std::string_view incoming_aff,
    const std::optional<std::string>& source_aff,
    const std::optional<std::string>& provenance_json,
    const std::function<std::optional<std::string>(const std::string& rel_path)>& read_song_file);

} // namespace ark_scenecontrol_ext
