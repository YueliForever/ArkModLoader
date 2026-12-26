#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace ark_scenecontrol_ext {

using AcEventId = uint64_t;
using AcExpansionInstanceId = uint32_t;

inline constexpr AcEventId kInvalidEventId = 0u;
inline constexpr AcExpansionInstanceId kRootExpansionId = 0u;

enum class AcSideOverride : uint8_t {
    None     = 0,
    Light    = 1,
    Conflict = 2,
};

struct AcTimingGroupProps {
    std::string name;

    /* Render flags */
    bool no_arc_cap = false;
    bool no_height_indicator = false;
    bool no_head = false;
    bool no_shadow = false;
    bool no_connection = false;
    bool no_clip = false;
    bool fading_holds = false;
    AcSideOverride side_override = AcSideOverride::None;

    /* Logic / judgement flags */
    bool no_input = false;
    bool ignore_mirror = false;
    bool autoplay = false;
    bool early_judge = false;
    bool sloppy_judge = false;

    /* Angles & trace color */
    float angle_x = 0.0f;
    float angle_y = 0.0f;
    int32_t anglex_tenths = 0;
    int32_t angley_tenths = 0;
    bool has_angle_x = false;
    bool has_angle_y = false;
    bool has_trace_color = false;
    uint8_t trace_r = 0;
    uint8_t trace_g = 0;
    uint8_t trace_b = 0;
    uint8_t trace_a = 255;
    bool has_trace_alpha = false;

    /* Judgement geometry & modifiers */
    float judge_offset_x = 0.0f;
    float judge_offset_y = 0.0f;
    float judge_offset_z = 0.0f;
    bool has_judge_offset = false;
    float judge_size_x = 1.0f;
    float judge_size_y = 1.0f;
    bool has_judge_size = false;
    float drop_rate = 0.0f;
    bool has_drop_rate = false;
    float arc_resolution = 1.0f;
    float raw_arc_resolution = 1.0f;
    bool has_arc_resolution = false;

    bool name_from_dollar_syntax = false;
    std::vector<std::pair<std::string, std::string>> judge_map;
    std::vector<std::string> unknown_attributes;

    [[nodiscard]] static AcTimingGroupProps parse(std::string_view raw_attrs,
                                                  std::vector<std::string>* out_warnings = nullptr);
    [[nodiscard]] std::string to_native_attributes() const;
    [[nodiscard]] bool operator==(const AcTimingGroupProps& other) const noexcept = default;
};

struct AcSourceOrigin {
    AcExpansionInstanceId expansion_id = kRootExpansionId;
    uint32_t source_order = 0;
    uint32_t local_line = 0;       /* 1-based line number in expansion's source_file */
    uint32_t col_start = 0;        /* 0-based byte offset in original line */
    uint32_t byte_length = 0;      /* Byte length of the statement/token in original line */
    int32_t applied_time_offset_ms = 0;

    [[nodiscard]] bool operator==(const AcSourceOrigin& other) const noexcept = default;
};

struct AcExpansionInstance {
    AcExpansionInstanceId id = kRootExpansionId;
    AcExpansionInstanceId parent_id = kRootExpansionId;
    uint32_t depth = 0;
    bool is_fragment = false;
    bool editable = true;          /* Matches ArcCreate RawTimingGroup.Editable (false for fragment) */
    int32_t local_offset_ms = 0;
    int32_t cumulative_offset_ms = 0;
    std::string source_file;       /* Sanitized relative path or root filename */
    std::string raw_directive_path;
    AcEventId directive_event_id = kInvalidEventId;
    uint32_t directive_line = 0;
    bool dropped_base_group = false;
    std::vector<std::pair<int32_t, int32_t>> group_id_remap; /* local_group_id -> doc_group_id */

    [[nodiscard]] bool operator==(const AcExpansionInstance& other) const noexcept = default;
};

struct AcTimingGroup {
    int32_t id = 0;
    std::string raw_attributes;
    AcTimingGroupProps props{};
    int32_t local_id = 0;
    AcExpansionInstanceId expansion_id = kRootExpansionId;
    std::string source_file;
    bool editable = true;
    AcSourceOrigin origin{};

    [[nodiscard]] bool operator==(const AcTimingGroup& other) const noexcept = default;
};

struct AcHeaderEntry {
    std::string key;
    std::string value;
    AcSourceOrigin origin{};
    bool known = false;

    [[nodiscard]] bool operator==(const AcHeaderEntry& other) const noexcept = default;
};

struct AcScenecontrolArg {
    bool is_string = false;
    std::string string_val;
    float number_val = 0.0f;
    bool was_quoted = false;
    std::string raw_token;

    [[nodiscard]] bool operator==(const AcScenecontrolArg& other) const noexcept = default;
};

struct AcScenecontrolEvent {
    int32_t time_ms = 0;
    int32_t timing_group = 0;
    std::string type_name;
    std::vector<std::string> raw_params;
    std::vector<AcScenecontrolArg> args;
    AcEventId event_id = kInvalidEventId;
};

struct AcWideArcTap {
    int32_t timing_group = 0;
    int32_t time_ms = 0;
    float width = 1.0f;
    AcEventId event_id = kInvalidEventId;
    AcEventId parent_arc_id = kInvalidEventId;
    uint32_t child_index = 0;
};

struct AcTimingPoint {
    int32_t timing_group = 0;
    int32_t time_ms = 0;
    float bpm = 120.0f;
    float beats = 4.0f;
    AcEventId event_id = kInvalidEventId;
};

struct AcCameraEvent {
    int32_t time_ms = 0;
    int32_t duration_ms = 0;
    float tx = 0.0f, ty = 0.0f, tz = 0.0f;
    float rx = 0.0f, ry = 0.0f, rz = 0.0f;
    int32_t ease = 0; // 0=l, 1=qi, 2=qo, 3=reset, 4=s
    int32_t timing_group = 0;
    int32_t order = 0;
    bool ignore_mirror = false;
    AcEventId event_id = kInvalidEventId;
};

enum class AcEventKind : uint8_t {
    Timing = 0,
    Tap = 1,
    Hold = 2,
    Arc = 3,
    Camera = 4,
    SceneControl = 5,
    Custom = 6,
    Include = 7,
    Fragment = 8,
};

struct AcArcTapItem {
    AcEventId event_id = kInvalidEventId;
    AcEventId parent_arc_id = kInvalidEventId;
    uint32_t child_index = 0;
    int32_t timing_group = 0;
    int32_t raw_time_ms = 0;
    int32_t time_ms = 0;
    float width = 1.0f;
    bool has_explicit_width = false;
    std::string raw_time_token;
    std::string raw_width_token;
    AcSourceOrigin origin{};

    [[nodiscard]] bool operator==(const AcArcTapItem& other) const noexcept = default;
};

struct AcEvent {
    AcEventKind kind = AcEventKind::Custom;
    int32_t timing_group = 0;
    int32_t time_ms = 0;
    int32_t end_time_ms = 0;
    float bpm = 0.0f;
    float beats = 4.0f;
    float lane = 1.0f;
    float x1 = 0.0f, x2 = 0.0f, y1 = 0.0f, y2 = 0.0f;
    std::string easing;
    int32_t color = 0;
    std::string fx;
    std::string arctype;
    bool is_skyline = false;
    float arc_resolution = 1.0f;
    bool has_arc_resolution = false;
    std::vector<int32_t> arctaps;
    std::vector<float> arctap_widths;
    float cam_tx = 0.0f, cam_ty = 0.0f, cam_tz = 0.0f;
    float cam_rx = 0.0f, cam_ry = 0.0f, cam_rz = 0.0f;
    std::string cam_easing;
    int32_t duration_ms = 0;
    std::string sc_type;
    std::vector<std::string> sc_params;
    std::vector<AcScenecontrolArg> sc_args;
    std::string raw_line;

    /* SC-P6 complete IR identity, raw preservation & provenance */
    AcEventId id = kInvalidEventId;
    int32_t raw_time_ms = 0;
    int32_t raw_end_time_ms = 0;
    bool lane_is_float = false;
    std::string raw_bpm_token;
    std::string raw_beats_token;
    std::string raw_lane_token;
    std::string raw_arc_resolution_token;
    std::vector<AcArcTapItem> arctap_items;
    int32_t camera_order = -1;
    std::string ref_raw_path;
    std::string ref_sanitized_path;
    int32_t ref_offset_ms = 0;
    AcExpansionInstanceId target_expansion_id = kRootExpansionId;
    bool ref_resolved = false;
    std::string custom_keyword;
    std::vector<std::string> custom_args;
    AcSourceOrigin origin{};

    [[nodiscard]] bool operator==(const AcEvent& other) const noexcept = default;
};

enum class AcResourceRefKind : uint8_t {
    AffInclude = 0,
    AffFragment = 1,
    ArcSfx = 2,
};

struct AcResourceRef {
    AcResourceRefKind kind = AcResourceRefKind::AffInclude;
    AcEventId source_event_id = kInvalidEventId;
    AcExpansionInstanceId expansion_id = kRootExpansionId;
    std::string raw_reference;
    std::string normalized_path;
    bool resolved = false;

    [[nodiscard]] bool operator==(const AcResourceRef& other) const noexcept = default;
};

enum class AcDiagnosticSeverity : uint8_t {
    Info = 0,
    Warning = 1,
    Error = 2,
};

enum class AcDiagnosticCode : uint16_t {
    None = 0,
    InputTooLarge,
    EventLimitExceeded,
    TimingGroupLimitExceeded,
    IncludeDepthExceeded,
    UnsafeReferencePath,
    MissingReferencedFile,
    ResolverUnavailable,
    DuplicateInclude,
    CyclicReference,
    FragmentReferencesIncludedFile,
    IncludeReferencesFragmentedFile,
    MalformedDirective,
    MissingClosingParen,
    UnclosedTimingGroup,
    UnexpectedTimingGroupEnd,
    NestedTimingGroup,
    MissingBaseTiming,
    UnknownHeader,
    InvalidHeader,
    UnknownTimingGroupAttribute,
    DuplicateGroupName,
    InvalidJudgementRemap,
    NegativeTimingDivisor,
    HoldDurationNonPositive,
    ArcDurationNegative,
    ArcColorNegative,
    ArcTapOutOfRange,
    CameraDurationNegative,
    InvalidNumericToken,
    UnquotedSceneControlString,
    UnknownStatement,
};

struct AcDiagnostic {
    AcDiagnosticSeverity severity = AcDiagnosticSeverity::Warning;
    AcDiagnosticCode code = AcDiagnosticCode::None;
    std::string message;
    std::string source_file;
    uint32_t line = 0;
    AcExpansionInstanceId expansion_id = kRootExpansionId;
    AcEventId event_id = kInvalidEventId;

    [[nodiscard]] bool operator==(const AcDiagnostic& other) const noexcept = default;
};

struct AcArcTapHandle {
    AcEventId event_id = kInvalidEventId;
    AcEventId parent_arc_id = kInvalidEventId;
    size_t arc_event_index = 0;
    uint32_t child_index = 0;

    [[nodiscard]] bool operator==(const AcArcTapHandle& other) const noexcept = default;
};

/**
 * Runtime session token paired with an immutable AcChartDocument.
 * Reloads always advance session_generation so stale host/runtime pointers are never reused.
 */
struct AcChartSessionHandle {
    uint64_t session_generation = 0;
    uint64_t document_revision = 0;
    uint64_t content_fingerprint = 0;

    [[nodiscard]] bool valid() const noexcept { return session_generation != 0u; }
    [[nodiscard]] bool operator==(const AcChartSessionHandle& other) const noexcept = default;
};

/**
 * Cross-edit event identity mapping between two immutable AcChartDocument revisions.
 */
struct AcEventEditMapping {
    uint64_t from_fingerprint = 0;
    uint64_t to_fingerprint = 0;
    std::unordered_map<AcEventId, AcEventId> old_to_new;
    std::unordered_map<AcEventId, AcEventId> new_to_old;
    std::vector<AcEventId> added_ids;
    std::vector<AcEventId> removed_ids;
};

/**
 * Complete, immutable ArcCreate Chart IR produced by parsing and reference expansion
 * BEFORE any lossy native AFF normalization or lowering.
 */
struct AcChartDocument {
    int32_t audio_offset = 0;
    bool has_audio_offset = false;
    float density_factor = 1.0f;
    bool has_density_factor = false;
    std::string raw_density_factor;
    int32_t max_event_ms = 0;
    int32_t min_event_ms = 0;
    bool has_any_timed_event = false;

    std::vector<AcHeaderEntry> headers;
    std::vector<std::pair<std::string, std::string>> extra_headers;
    std::vector<AcExpansionInstance> expansions;
    std::vector<AcTimingGroup> timing_groups;
    std::unordered_map<std::string, int32_t> group_name_to_id;
    std::unordered_map<std::string, std::vector<int32_t>> group_name_to_ids;
    std::vector<AcEvent> events;
    std::vector<AcArcTapHandle> all_arctaps;
    std::vector<AcResourceRef> resource_refs;
    std::vector<AcDiagnostic> diagnostics;

    /* Lookup tables built once at document finalization */
    std::unordered_map<AcEventId, size_t> event_id_to_index;
    std::unordered_map<AcEventId, size_t> arctap_id_to_handle_index;
    std::unordered_map<int32_t, size_t> group_id_to_index;
    uint64_t content_fingerprint = 0;

    [[nodiscard]] const AcEvent* find_event(AcEventId id) const noexcept;
    [[nodiscard]] const AcArcTapItem* find_arctap(AcEventId id,
                                                  const AcEvent** out_parent_arc = nullptr) const noexcept;
    [[nodiscard]] const AcTimingGroup* find_group(int32_t group_id) const noexcept;
    [[nodiscard]] const AcExpansionInstance* find_expansion(AcExpansionInstanceId id) const noexcept;
    [[nodiscard]] const std::vector<int32_t>* find_groups_by_name(std::string_view name) const noexcept;
    [[nodiscard]] std::string_view source_file_for(const AcSourceOrigin& origin) const noexcept;
    [[nodiscard]] int32_t effective_end_ms(int32_t audio_length_ms,
                                           bool has_scenecontrol_graph = false) const noexcept;
    [[nodiscard]] bool equals_structural(const AcChartDocument& other) const noexcept;

    [[nodiscard]] static AcEventEditMapping map_event_identities(const AcChartDocument& prev,
                                                                 const AcChartDocument& next);
};

} // namespace ark_scenecontrol_ext
