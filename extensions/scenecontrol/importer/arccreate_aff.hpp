#pragma once

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace ark_scenecontrol_ext {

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
    bool has_arc_resolution = false;

    std::vector<std::pair<std::string, std::string>> judge_map;

    [[nodiscard]] static AcTimingGroupProps parse(std::string_view raw_attrs,
                                                  std::vector<std::string>* out_warnings = nullptr);
    [[nodiscard]] std::string to_native_attributes() const;
};

struct AcTimingGroup {
    int32_t id = 0;
    std::string raw_attributes;
    AcTimingGroupProps props{};
};

struct AcScenecontrolArg {
    bool is_string = false;
    std::string string_val;
    float number_val = 0.0f;
};

struct AcScenecontrolEvent {
    int32_t time_ms = 0;
    int32_t timing_group = 0;
    std::string type_name;
    std::vector<std::string> raw_params;
    std::vector<AcScenecontrolArg> args;
};

struct AcWideArcTap {
    int32_t timing_group = 0;
    int32_t time_ms = 0;
    float width = 1.0f;
};

struct AcTimingPoint {
    int32_t timing_group = 0;
    int32_t time_ms = 0;
    float bpm = 120.0f;
    float beats = 4.0f;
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
};

enum class AcEventKind : uint8_t {
    Timing = 0,
    Tap,
    Hold,
    Arc,
    Camera,
    SceneControl,
    Custom,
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
};

struct AcAffParseOptions {
    std::function<std::optional<std::string>(std::string_view sanitized_rel_path)> resolve_file;
    std::string base_dir;
    int max_include_depth = 4; /* Hard-clamped to <= 4 */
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

    [[nodiscard]] int32_t effective_end_ms(int32_t audio_length_ms,
                                           bool has_scenecontrol_graph = false) const noexcept;
};

/**
 * Pure C++20 ArcCreate AFF dialect parser & native lowerer owned by `ark.scenecontrol`.
 *
 * Completely independent from the kernel's native AFF parser:
 *  - Supports ArcCreate `timinggroup(...)` comma/underscore properties, `$name`/`name=`,
 *    `group_name_to_id`, render/logic/judgement-remap attributes.
 *  - Resolves `include(rel_path)` and `fragment(offset, rel_path)` with strict path
 *    sanitization and max include depth <= 4.
 *  - Preserves all `scenecontrol(...)` variadic typed arguments (strings & floats) for
 *    `ScenecontrolLuaCompiler`, while emitting a clean, stripped native runtime `.aff`.
 *  - Normalizes `timing(t, bpm, 0)` -> `4.00`, multiplies `arcresolution` into Arc param 11,
 *    and degrades wide `arctap(t,w)` -> `arctap(t)` while recording width metadata.
 */
class ArcCreateAffCompiler {
public:
    [[nodiscard]] static std::optional<std::string> read_song_file(
        const std::string& base_dir, std::string_view relative_path);
    [[nodiscard]] static std::optional<std::string> sanitize_include_path(std::string_view raw_path);
    [[nodiscard]] static AcScenecontrolArg parse_scenecontrol_arg(std::string_view raw_token);
    [[nodiscard]] static AcAffCompileResult compile(std::string_view aff_text,
                                                    const AcAffParseOptions& options = {});
};

} // namespace ark_scenecontrol_ext
