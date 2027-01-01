#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace ark_scenecontrol {

inline constexpr uint32_t kInvalidNode = 0xFFFFFFFFu;

// Generous sanity bounds for .sc.json graphs (complex ACE charts rely on author optimization).
inline constexpr size_t kMaxScJsonBytes = 128u * 1024u * 1024u;
inline constexpr size_t kMaxScNodes = 2097152u;
inline constexpr int kMaxScJsonDepth = 128;
inline constexpr size_t kMaxScTotalTextBytes = 64u * 1024u * 1024u;
inline constexpr size_t kMaxScSingleTextBytes = 8u * 1024u * 1024u;
inline constexpr uint32_t kMaxScStackSlotsPerChannel = 256u;

enum ScEnabledFeatures : uint32_t {
    SC_FEATURE_NONE = 0u,
    SC_FEATURE_JUDGE_MANIPULATION = 1u << 0,
    SC_FEATURE_DROP_RATE_MANIPULATION = 1u << 1,
    SC_FEATURE_JUDGEMENT_TRIGGER_TIMING_GROUP = 1u << 2,
    SC_FEATURE_ALL = SC_FEATURE_JUDGE_MANIPULATION |
                     SC_FEATURE_DROP_RATE_MANIPULATION |
                     SC_FEATURE_JUDGEMENT_TRIGGER_TIMING_GROUP,
};

enum ScContextReq : uint32_t {
    SC_CTX_NONE = 0u,
    SC_CTX_TIMING = 1u << 0,
    SC_CTX_SCORE = 1u << 1,
    SC_CTX_COMBO = 1u << 2,
    SC_CTX_DROP_RATE = 1u << 3,
    SC_CTX_GLOBAL_OFFSET = 1u << 4,
    SC_CTX_SCREEN = 1u << 5,
    SC_CTX_CHART_TIMING = 1u << 6,
    SC_CTX_MIRROR = 1u << 7,
    SC_CTX_RANDOM = 1u << 8,
    SC_CTX_FFT = 1u << 9,
    SC_CTX_TRIGGER = 1u << 10,
    SC_CTX_JUDGEMENT_TRIGGER = 1u << 11,
    SC_CTX_OBSERVE_TRIGGER = 1u << 12,
    SC_CTX_ALL_BUILTIN = SC_CTX_TIMING | SC_CTX_SCORE | SC_CTX_COMBO |
                         SC_CTX_DROP_RATE | SC_CTX_GLOBAL_OFFSET |
                         SC_CTX_SCREEN | SC_CTX_CHART_TIMING |
                         SC_CTX_MIRROR | SC_CTX_RANDOM |
                         SC_CTX_TRIGGER | SC_CTX_JUDGEMENT_TRIGGER |
                         SC_CTX_OBSERVE_TRIGGER,
    SC_CTX_ALL = SC_CTX_ALL_BUILTIN | SC_CTX_FFT,
};

enum class ScEasing : uint8_t {
    Linear = 0,
    InConst,
    OutConst,
    InOutConst,
    InSine,
    OutSine,
    InOutSine,
    InQuad,
    OutQuad,
    InOutQuad,
    InCubic,
    OutCubic,
    InOutCubic,
    InQuart,
    OutQuart,
    InOutQuart,
    InQuint,
    OutQuint,
    InOutQuint,
    InExpo,
    OutExpo,
    InOutExpo,
    InCirc,
    OutCirc,
    InOutCirc,
    InBack,
    OutBack,
    InOutBack,
    InElastic,
    OutElastic,
    InOutElastic,
    InBounce,
    OutBounce,
    InOutBounce,
};

[[nodiscard]] ScEasing parse_sc_easing(std::string_view name) noexcept;
[[nodiscard]] float eval_sc_easing(ScEasing easing, float start, float end, float x) noexcept;

enum class ScModuleId : uint8_t {
    Position = 0,
    Color,
    Layer,
    Text,
    NoteGroup,
    DropRate,
    Camera,
    Rect,
    Texture,
    Track,
    Count,
};

enum class ScPostEffectKind : uint8_t {
    None = 0,
    AutoExposure,
    Bloom,
    ChromaticAberration,
    ColorGrading,
    DepthOfField,
    Grain,
    LensDistortion,
    MotionBlur,
    Vignette,
};

enum class ScPropKind : uint8_t {
    Invalid = 0,
    Null,
    Number,
    Bool,
    String,
    Ref,
};

struct ScProperty {
    ScPropKind kind = ScPropKind::Invalid;
    bool bool_val = false;
    int32_t ref_val = -1;
    double num_val = 0.0;
    uint32_t str_offset = 0;
    uint32_t str_len = 0;
};

struct ScModuleSpan {
    uint16_t flag_prop = 0;
    uint16_t first_prop = 0;
    uint16_t prop_count = 0;
    bool present = false;
    bool enabled = false;
};

enum class ScNodeOp : uint8_t {
    Unknown = 0,
    Versioning,
    Context,
    Controller,
    PostProcess,

    // Value channels
    Const,
    Key,
    Sum,
    Product,
    Negate,
    Inverse,
    Min,
    Max,
    Clamp,
    Condition,
    Exp,
    Modulo,
    Sine,
    Cos,
    Saw,
    Noise,
    Random,
    Fft,

    // Context value channels
    CtxTiming,
    CtxScore,
    CtxCombo,
    CtxDropRate,
    CtxBpm,
    CtxDivisor,
    CtxFloor,
    CtxGlobalOffset,
    CtxScreenWidth,
    CtxScreenHeight,
    CtxIs16By9,
    CtxIsMirrorOn,

    // Trigger channels
    TriggerAccumulate,
    TriggerLoop,
    TriggerStack,
    TriggerSet,

    // Triggers
    TriggerObserve,
    TriggerJudgement,

    // String & text channels
    StringKey,
    TextConst,
    TextKey,
    TextConcat,
    TextValue,
};

enum class ScJudgementKind : uint8_t {
    Max = 0,
    PerfectEarly,
    PerfectLate,
    GoodEarly,
    GoodLate,
    MissEarly,
    MissLate,
    PerfectMapped,
    GoodMapped,
    MissMapped,
};

struct ScJudgementEvent {
    int32_t timing_ms = 0;
    ScJudgementKind kind = ScJudgementKind::Max;
    int32_t timing_group = 0;
    int32_t score = 0;
    int32_t combo = 0;
};

struct ScContext {
    double timing = 0.0;
    double score = 0.0;
    double combo = 0.0;
    double drop_rate = 0.0;
    double bpm = 120.0;
    double divisor = 4.0;
    double floor = 0.0;
    double global_offset = 0.0;
    double screen_width = 1920.0;
    double screen_height = 1080.0;
    double is_16_by_9 = 1.0;
    double is_mirror_on = 0.0;

    // Bitmask of ScContextReq available from the host on this frame.
    uint32_t available_context = SC_CTX_ALL;

    void* userdata = nullptr;
    double (*floor_at)(void* userdata, int32_t timing_group, double timing) = nullptr;
    double (*bpm_at)(void* userdata, int32_t timing_group, double timing) = nullptr;
    double (*divisor_at)(void* userdata, int32_t timing_group, double timing) = nullptr;
    double (*fft_at)(void* userdata, int32_t band_min, int32_t band_max,
                     double minimum, double maximum, double smoothness,
                     double scalar, double timing) = nullptr;
    double (*trigger_at)(void* userdata, uint32_t node_id, const char* type,
                         double timing) = nullptr;
    double (*random_at)(void* userdata, uint32_t node_id, int32_t seed,
                        double minimum, double maximum, double timing) = nullptr;

    // Borrowed append-only judgement event history (or per-frame judgements when
    // judgement_history_available == false).
    const ScJudgementEvent* judgements = nullptr;
    size_t judgement_count = 0;
    bool judgement_history_available = false;
    bool discontinuity = false;

    // Default false = fixed group filter (group == targetTimingGroup).
    // Set true only if explicitly emulating legacy ArcCreate timingGrouop != timing quirk.
    bool legacy_judgement_group_bug_compat = false;
};

struct ScControllerCapability {
    uint32_t node_id = kInvalidNode;
    std::string type;
    bool runnable = true;
    uint32_t required_context = SC_CTX_NONE;
    uint32_t missing_context = SC_CTX_NONE;
    std::string reason;
};

struct ScCapabilityReport {
    bool all_supported = true;
    uint32_t required_context = SC_CTX_NONE;
    uint32_t unavailable_context = SC_CTX_NONE;
    uint32_t total_controllers = 0;
    uint32_t runnable_controllers = 0;
    uint32_t degraded_controllers = 0;
    std::vector<ScControllerCapability> controllers;
};

struct ScDrawChannels {
    int32_t active = -1;
    int32_t parent_active = -1;
    int32_t scale_x = -1;
};

// Raw unit representation used by both the JSON loader and programmatic Lua compiler.
struct ScUnitProp {
    ScPropKind kind = ScPropKind::Null;
    bool bool_val = false;
    int32_t ref_val = -1;
    double num_val = 0.0;
    std::string str_val;

    static ScUnitProp null_prop() { return {}; }
    static ScUnitProp boolean(bool v) {
        ScUnitProp p;
        p.kind = ScPropKind::Bool;
        p.bool_val = v;
        return p;
    }
    static ScUnitProp number(double v) {
        ScUnitProp p;
        p.kind = ScPropKind::Number;
        p.num_val = v;
        return p;
    }
    static ScUnitProp integer(int64_t v) {
        ScUnitProp p;
        p.kind = ScPropKind::Number;
        p.num_val = static_cast<double>(v);
        return p;
    }
    static ScUnitProp string(std::string v) {
        ScUnitProp p;
        p.kind = ScPropKind::String;
        p.str_val = std::move(v);
        return p;
    }
    static ScUnitProp ref(int32_t id) {
        ScUnitProp p;
        p.kind = ScPropKind::Ref;
        p.ref_val = id;
        return p;
    }
};

struct ScUnitSpec {
    std::string type;
    std::vector<ScUnitProp> properties;
};

struct ScValueKey {
    int32_t timing = 0;
    float value = 0.0f;
    ScEasing easing = ScEasing::Linear;
    uint32_t ordinal = 0;
};

struct ScStringKey {
    int32_t timing = 0;
    uint32_t str_offset = 0;
    uint32_t str_len = 0;
    uint32_t ordinal = 0;
};

struct ScTextKey {
    int32_t timing = 0;
    uint32_t str_offset = 0;
    uint32_t str_len = 0;
    uint32_t utf16_units = 0;
    uint32_t utf16_map_offset = 0; // index into utf16_to_utf8_pool_ (utf16_units + 1 entries)
    uint32_t transition_from = 0;
    ScEasing easing = ScEasing::Linear;
    uint32_t ordinal = 0;
};

struct ScDispatchEvent {
    float value = 0.0f;
    int32_t start_timing = 0;
    int32_t duration = 1;
    ScEasing easing = ScEasing::Linear;
};

struct ScRandomState {
    int32_t seed = 0;
    int32_t inext = 0;
    int32_t inextp = 21;
    std::array<int32_t, 56> seed_array{};
};

struct ScObserveState {
    uint64_t evaluated_step = 0;
    ScDispatchEvent event{};
    unsigned crossings = 0;
    float last_diff_above = 0.0f;
    float last_diff_below = 0.0f;
    bool initialized = false;
};

struct ScTriggerChanState {
    ScDispatchEvent pending{};
    bool complete = true;
    float current_value = 0.0f;
    uint32_t stack_offset = 0;
    uint32_t stack_count = 0;
};

class ScGraph {
public:
    ScGraph() = default;

    // Load and compile from ArcCreate .sc.json UTF-8 bytes.
    [[nodiscard]] static bool parse_sc_json(
        std::string_view utf8, ScGraph* out, std::string* out_error = nullptr);

    // Compile directly from programmatic ScUnitSpec list (used by ScenecontrolLuaCompiler).
    [[nodiscard]] static bool compile_units(
        const std::vector<ScUnitSpec>& units, ScGraph* out, std::string* out_error = nullptr);

    // Serialize back to canonical ArcCreate .sc.json format.
    [[nodiscard]] std::string to_json() const;

    // Load-time capability check & graceful per-controller degradation binding.
    [[nodiscard]] ScCapabilityReport evaluate_capabilities(uint32_t available_context_mask) const;
    ScCapabilityReport apply_available_context(uint32_t available_context_mask);

    // Attach-time proof for GrabPass / blend draw disjointness.
    [[nodiscard]] bool draws_disjoint(const ScDrawChannels* draws, size_t count) const noexcept;

    // 120Hz zero-allocation, zero-lock, zero-I/O evaluation entry points.
    bool sample(const ScContext& ctx) noexcept;
    void reset_triggers() noexcept;
    void reset_random() noexcept;

    // Graph metadata & introspection.
    [[nodiscard]] size_t node_count() const noexcept { return nodes_.size(); }
    [[nodiscard]] uint32_t feature_flags() const noexcept { return feature_flags_; }
    [[nodiscard]] uint32_t required_context() const noexcept { return required_context_; }
    [[nodiscard]] uint32_t node_required_context(uint32_t node_id) const noexcept;
    [[nodiscard]] bool uses_chart_timing() const noexcept {
        return (required_context_ & SC_CTX_CHART_TIMING) != 0u;
    }
    [[nodiscard]] ScNodeOp node_op(uint32_t node_id) const noexcept;
    [[nodiscard]] std::string_view node_type(uint32_t node_id) const noexcept;
    [[nodiscard]] bool node_is_controller(uint32_t node_id) const noexcept;
    [[nodiscard]] bool node_is_runnable(uint32_t node_id) const noexcept;
    [[nodiscard]] bool node_is_clone(uint32_t node_id) const noexcept;
    [[nodiscard]] ScPostEffectKind node_post_effect(uint32_t node_id) const noexcept;
    [[nodiscard]] uint32_t context_node_id() const noexcept { return context_node_id_; }
    [[nodiscard]] const std::vector<uint32_t>& controller_nodes() const noexcept {
        return controller_nodes_;
    }

    // Property & module accessors (zero-alloc).
    [[nodiscard]] size_t property_count(uint32_t node_id) const noexcept;
    [[nodiscard]] ScPropKind property_kind(uint32_t node_id, size_t prop_idx) const noexcept;
    [[nodiscard]] bool property_ref(uint32_t node_id, size_t prop_idx, int32_t* out) const noexcept;
    [[nodiscard]] bool property_bool(uint32_t node_id, size_t prop_idx, bool* out) const noexcept;
    [[nodiscard]] bool property_number(uint32_t node_id, size_t prop_idx, double* out) const noexcept;
    [[nodiscard]] std::string_view property_string(uint32_t node_id, size_t prop_idx) const noexcept;
    [[nodiscard]] bool module_span(uint32_t node_id, ScModuleId mod, ScModuleSpan* out) const noexcept;

    // Sampled outputs (zero-alloc).
    [[nodiscard]] bool channel_varies(uint32_t node_id) const noexcept;
    [[nodiscard]] bool channel_is_folded_constant(uint32_t node_id) const noexcept;
    [[nodiscard]] bool number_value(uint32_t node_id, double* out) const noexcept;
    [[nodiscard]] float number_value_or(uint32_t node_id, float fallback = 0.0f) const noexcept;
    [[nodiscard]] std::string_view text_value(uint32_t node_id) const noexcept;
    [[nodiscard]] size_t text_capacity(uint32_t node_id) const noexcept;
    [[nodiscard]] uint64_t text_revision(uint32_t node_id) const noexcept;
    [[nodiscard]] uint64_t node_revision(uint32_t node_id) const noexcept;

    // Diagnostics for tests/telemetry.
    [[nodiscard]] size_t dynamic_eval_count() const noexcept { return active_eval_order_.size(); }
    [[nodiscard]] size_t folded_constant_count() const noexcept { return folded_constant_count_; }

private:
    struct Node {
        ScNodeOp op = ScNodeOp::Unknown;
        ScPostEffectKind post_effect = ScPostEffectKind::None;
        bool is_numeric = false;
        bool is_string = false;
        bool is_text = false;
        bool is_trigger = false;
        bool is_controller = false;
        bool is_clone = false;
        bool varies = false;
        bool folded_constant = false;
        bool runnable = true;
        bool number_valid = false;
        bool prev_text_initialized = false;

        uint32_t type_offset = 0;
        uint32_t type_len = 0;
        uint32_t prop_offset = 0;
        uint32_t prop_count = 0;
        uint32_t required_context = SC_CTX_NONE;

        // Compact operands resolved at compile time (kInvalidNode if unused).
        uint32_t arg[5] = {kInvalidNode, kInvalidNode, kInvalidNode, kInvalidNode, kInvalidNode};
        int32_t int_param[2] = {0, 0};
        float float_param[4] = {0.0f, 0.0f, 0.0f, 0.0f};
        ScEasing easing = ScEasing::Linear;
        uint32_t judgement_mask = 0;
        int32_t target_timing_group = -1;

        // Flat pool slices for keyframes, concat refs, trigger refs.
        uint32_t slice_offset = 0;
        uint32_t slice_count = 0;

        // State indices into flat state vectors.
        uint32_t state_index = kInvalidNode;

        // Preallocated output storage.
        double value = 0.0;
        uint32_t text_buf_offset = 0;
        uint32_t text_capacity = 0;
        uint32_t text_len = 0;
        uint32_t prev_key_idx = kInvalidNode;
        int32_t prev_blend = 0;
        float prev_value_text_input = 0.0f;
        uint64_t revision = 0;

        // Controller module table.
        std::array<ScModuleSpan, static_cast<size_t>(ScModuleId::Count)> modules{};
    };

    bool finalize(std::string* out_error);
    void evaluate_node(uint32_t node_id, const ScContext& ctx,
                       const ScJudgementEvent* frame_judgements,
                       size_t frame_judgement_count,
                       bool publish_text) noexcept;
    void eval_trigger_channel(Node& node, uint32_t node_id, const ScContext& ctx,
                              const ScJudgementEvent* frame_judgements,
                              size_t frame_judgement_count) noexcept;
    void poll_trigger_into(uint32_t trig_id, ScTriggerChanState& tc_state, ScNodeOp tc_op,
                           const ScContext& ctx,
                           const ScJudgementEvent* frame_judgements,
                           size_t frame_judgement_count) noexcept;
    void dispatch_to_channel(ScTriggerChanState& tc_state, ScNodeOp tc_op,
                             const ScDispatchEvent& ev) noexcept;
    bool sample_with_history(const ScContext& ctx) noexcept;
    void rebuild_active_eval_plan(uint32_t available_context_mask);

    uint32_t add_pool_string(std::string_view sv);
    [[nodiscard]] std::string_view pool_string(uint32_t offset, uint32_t len) const noexcept;
    [[nodiscard]] float read_val(uint32_t node_id) const noexcept;

    uint32_t feature_flags_ = SC_FEATURE_NONE;
    uint32_t required_context_ = SC_CTX_NONE;
    uint32_t available_context_ = SC_CTX_ALL;
    uint32_t context_node_id_ = kInvalidNode;
    size_t folded_constant_count_ = 0;

    std::string string_pool_;
    std::vector<ScProperty> properties_;
    std::vector<Node> nodes_;
    std::vector<uint32_t> controller_nodes_;

    // Flat pools populated strictly at load/compile time.
    std::vector<ScValueKey> value_keys_;
    std::vector<ScStringKey> string_keys_;
    std::vector<ScTextKey> text_keys_;
    std::vector<uint32_t> utf16_to_utf8_pool_;
    std::vector<uint32_t> ref_list_pool_;
    std::vector<char> text_arena_;

    // Pre-sorted evaluation plans (topological order, zero-alloc during sample()).
    std::vector<uint32_t> topo_order_;
    std::vector<uint32_t> active_eval_order_;
    std::vector<uint32_t> history_eval_order_;
    std::vector<int32_t> observe_landmarks_;
    bool needs_fixed_steps_ = false;
    bool fixed_step_unbounded_ = false;
    double fixed_step_start_ = 0.0;
    double fixed_step_end_ = 0.0;
    uint64_t evaluation_step_ = 0;

    // Stateful runtime arrays (flat, zero-alloc during sample()).
    std::vector<ScRandomState> random_states_;
    std::vector<ScObserveState> observe_states_;
    std::vector<ScTriggerChanState> trigger_chan_states_;
    std::vector<ScDispatchEvent> stack_pool_;

    // History replay cursor state (reset by reset_triggers()).
    bool history_sampled_ = false;
    double last_history_timing_ = -1e18;
    size_t judgement_cursor_ = 0;
    size_t landmark_cursor_ = 0;
    double history_score_ = 0.0;
    double history_combo_ = 0.0;
};

} // namespace ark_scenecontrol
