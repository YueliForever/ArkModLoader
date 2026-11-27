/**
 * Standalone First-Party Extended Modes Extension (`ark.modes`).
 *
 * Compiles strictly against `sdk/c_api/` ONLY with zero links to any internal
 * ArkModLoader library. Exports ONLY the three frozen plugin entry symbols:
 * `ark_mod_min_api_version`, `ark_mod_init`, `ark_mod_shutdown`.
 */

#include "modes_engine.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iomanip>
#include <sstream>
#include <unordered_set>

namespace ark_modes_ext {
namespace {

constexpr uint32_t kAccessTierStandard = 0u;
constexpr uint32_t kAccessTierOfflineNotSaved = 1u;
constexpr uint8_t kNoteKindArc = 2u;
constexpr const char* kCallbackOwnerId = "ark.modes";
constexpr const char* kPresentationPoint = "ark:modes.course_presentation";

std::atomic<StandaloneModesExtension*> g_ext{nullptr};
std::unique_ptr<StandaloneModesExtension> g_owned_ext;

bool fail(std::string* out_error, std::string_view msg) {
    if (out_error) *out_error = std::string(msg);
    return false;
}

bool is_safe_id(std::string_view id) noexcept {
    if (id.empty() || id.size() > 120) return false;
    for (unsigned char c : id) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                        (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.' || c == ':';
        if (!ok) return false;
    }
    return true;
}

uint64_t splitmix64(uint64_t& x) noexcept {
    uint64_t z = (x += 0x9e3779b97f4a7c15ULL);
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
    return z ^ (z >> 31);
}

uint64_t hash_fnv1a64(std::string_view s) noexcept {
    uint64_t h = 14695981039346656037ULL;
    for (unsigned char c : s) {
        h ^= static_cast<uint64_t>(c);
        h *= 1099511628211ULL;
    }
    return h;
}

int64_t now_unix_sec() noexcept {
    using namespace std::chrono;
    return duration_cast<seconds>(system_clock::now().time_since_epoch()).count();
}

float parse_finite_float(std::string_view s, float fallback) noexcept {
    if (s.empty()) return fallback;
    std::string tmp(s);
    char* end = nullptr;
    const float v = std::strtof(tmp.c_str(), &end);
    if (end == tmp.c_str() || !std::isfinite(v)) return fallback;
    return v;
}

int32_t parse_i32(std::string_view s, int32_t fallback) noexcept {
    if (s.empty()) return fallback;
    std::string tmp(s);
    char* end = nullptr;
    const long v = std::strtol(tmp.c_str(), &end, 10);
    if (end == tmp.c_str()) return fallback;
    return static_cast<int32_t>(v);
}

std::string storage_key_for_course(std::string_view course_id) {
    return "course." + std::string(course_id);
}

std::string setting_id_for_modifier(std::string_view modifier_id) {
    std::string out = "modes.mod.";
    for (char c : modifier_id) {
        out.push_back((c == ':') ? '.' : c);
    }
    return out;
}

void copy_cstr(char* dst, size_t cap, std::string_view src) noexcept {
    if (!dst || cap == 0) return;
    const size_t n = std::min(src.size(), cap - 1);
    if (n > 0) std::memcpy(dst, src.data(), n);
    dst[n] = '\0';
}

// ============================================================================
// C-ABI ModBus Trampolines ("ark:modes" v1.1)
// ============================================================================

bool capi_is_ready(void) {
    return g_ext.load(std::memory_order_acquire) != nullptr;
}

bool capi_is_course_scene_active(void) {
    auto* svc = g_ext.load(std::memory_order_acquire);
    return svc && svc->is_course_scene_active();
}

bool capi_set_modifier_enabled(const char* modifier_id, bool enabled, bool replace_conflicts) {
    auto* svc = g_ext.load(std::memory_order_acquire);
    if (!svc || !modifier_id || !modifier_id[0]) return false;
    return svc->set_modifier_enabled(modifier_id, enabled, replace_conflicts).ok;
}

bool capi_is_modifier_enabled(const char* modifier_id) {
    auto* svc = g_ext.load(std::memory_order_acquire);
    if (!svc || !modifier_id || !modifier_id[0]) return false;
    return svc->is_modifier_enabled(modifier_id);
}

size_t capi_active_modifier_count(void) {
    auto* svc = g_ext.load(std::memory_order_acquire);
    return svc ? svc->active_modifier_ids().size() : 0;
}

bool capi_has_gameplay_affecting_modifiers(void) {
    auto* svc = g_ext.load(std::memory_order_acquire);
    return svc && svc->has_gameplay_affecting_modifiers();
}

bool capi_set_modifier_config(const char* modifier_id, const char* key, const char* value) {
    auto* svc = g_ext.load(std::memory_order_acquire);
    if (!svc || !modifier_id || !key || !value) return false;
    return svc->set_modifier_config(modifier_id, key, value);
}

bool capi_get_modifier_config(const char* modifier_id, const char* key, char* out_buf, size_t out_cap) {
    auto* svc = g_ext.load(std::memory_order_acquire);
    if (!svc || !modifier_id || !key || !out_buf || out_cap == 0) return false;
    const auto v = svc->get_modifier_config(modifier_id, key);
    if (!v) return false;
    copy_cstr(out_buf, out_cap, *v);
    return true;
}

size_t capi_course_count(void) {
    auto* svc = g_ext.load(std::memory_order_acquire);
    return svc ? svc->list_courses().size() : 0;
}

bool capi_start_course(const char* course_id, uint64_t seed) {
    auto* svc = g_ext.load(std::memory_order_acquire);
    if (!svc || !course_id || !course_id[0]) return false;
    return svc->start_course(course_id, seed, true);
}

bool capi_abort_course(void) {
    auto* svc = g_ext.load(std::memory_order_acquire);
    return svc && svc->abort_course("c_abi_abort");
}

bool capi_get_active_course_run(ArkCourseRunSnapshot* out_snapshot) {
    auto* svc = g_ext.load(std::memory_order_acquire);
    if (!svc || !out_snapshot) return false;
    std::memset(out_snapshot, 0, sizeof(*out_snapshot));
    const auto run = svc->active_course_run();
    if (!run) return false;
    out_snapshot->active = run->active;
    out_snapshot->completed = run->completed;
    out_snapshot->failed = run->failed;
    out_snapshot->run_id = run->run_id;
    out_snapshot->stage_index = run->stage_index;
    out_snapshot->stage_count = static_cast<int32_t>(run->resolved_stages.size());
    out_snapshot->current_hp = run->current_hp;
    out_snapshot->total_score = run->total_score;
    out_snapshot->max_combo = run->max_combo;
    out_snapshot->total_max_pure = run->total_max_pure;
    out_snapshot->total_pure = run->total_pure;
    out_snapshot->total_far = run->total_far;
    out_snapshot->total_lost = run->total_lost;
    copy_cstr(out_snapshot->course_id, sizeof(out_snapshot->course_id), run->course_id);
    if (run->stage_index >= 0 && static_cast<size_t>(run->stage_index) < run->resolved_stages.size()) {
        const auto& st = run->resolved_stages[static_cast<size_t>(run->stage_index)];
        copy_cstr(out_snapshot->current_song_id, sizeof(out_snapshot->current_song_id), st.song_id);
        out_snapshot->current_difficulty = st.difficulty;
    }
    return true;
}

void capi_unregister_mod(const char* mod_id) {
    auto* svc = g_ext.load(std::memory_order_acquire);
    if (svc && mod_id && mod_id[0]) svc->unregister_mod(mod_id);
}

void capi_visit_active_modifiers(ArkActiveModifierVisitor visitor, void* user_data) {
    auto* svc = g_ext.load(std::memory_order_acquire);
    if (!svc || !visitor) return;
    for (const auto& id : svc->active_modifier_ids()) {
        visitor(id.c_str(), user_data);
    }
}

const ArkModesAPI kModesApi = {
    ARK_MODES_API_VERSION,
    static_cast<uint32_t>(sizeof(ArkModesAPI)),
    &capi_is_ready,
    &capi_is_course_scene_active,
    &capi_set_modifier_enabled,
    &capi_is_modifier_enabled,
    &capi_active_modifier_count,
    &capi_has_gameplay_affecting_modifiers,
    &capi_set_modifier_config,
    &capi_get_modifier_config,
    &capi_course_count,
    &capi_start_course,
    &capi_abort_course,
    &capi_get_active_course_run,
    &capi_unregister_mod,
    &capi_visit_active_modifiers,
};

constexpr ArkModMetadata kMetadata{
    "ark.modes",
    "Ark Custom Courses & Composable Modifiers Extension",
    "1.0.0",
    ARK_CAP_HUD_OVERLAY | ARK_CAP_CUSTOM_CHART | ARK_CAP_SONG_SELECT,
    0,
};

} // namespace

StandaloneModesExtension* active_extension() noexcept {
    return g_ext.load(std::memory_order_acquire);
}

// ============================================================================
// Static Helpers
// ============================================================================

std::string StandaloneModesExtension::compute_course_grade(int32_t total_score, int32_t stage_count) {
    const int32_t stages = std::max<int32_t>(1, stage_count);
    const int32_t avg = total_score / stages;
    if (avg >= 9900000) return "EX+";
    if (avg >= 9800000) return "EX";
    if (avg >= 9500000) return "AA";
    if (avg >= 9200000) return "A";
    if (avg >= 8900000) return "B";
    if (avg >= 8600000) return "C";
    return "D";
}

std::string_view StandaloneModesExtension::category_name(ArkModifierCategory cat) noexcept {
    switch (cat) {
        case ARK_MOD_CAT_VISUAL:    return "visual";
        case ARK_MOD_CAT_CHART:     return "chart";
        case ARK_MOD_CAT_TIMING:    return "timing";
        case ARK_MOD_CAT_GAUGE:     return "gauge";
        case ARK_MOD_CAT_ASSIST:    return "assist";
        case ARK_MOD_CAT_CHALLENGE: return "challenge";
    }
    return "challenge";
}

std::optional<ArkModifierCategory> StandaloneModesExtension::parse_category(std::string_view s) noexcept {
    if (s == "visual")    return ARK_MOD_CAT_VISUAL;
    if (s == "chart")     return ARK_MOD_CAT_CHART;
    if (s == "timing")    return ARK_MOD_CAT_TIMING;
    if (s == "gauge")     return ARK_MOD_CAT_GAUGE;
    if (s == "assist")    return ARK_MOD_CAT_ASSIST;
    if (s == "challenge") return ARK_MOD_CAT_CHALLENGE;
    return std::nullopt;
}

std::string_view StandaloneModesExtension::gauge_mode_name(ArkCourseGaugeMode mode) noexcept {
    switch (mode) {
        case ARK_COURSE_GAUGE_NORMAL:    return "normal";
        case ARK_COURSE_GAUGE_HARD:      return "hard";
        case ARK_COURSE_GAUGE_TEMPEST:   return "tempest";
        case ARK_COURSE_GAUGE_FATALIS:   return "fatalis";
        case ARK_COURSE_GAUGE_CARRYOVER: return "carryover";
    }
    return "carryover";
}

std::optional<ArkCourseGaugeMode> StandaloneModesExtension::parse_gauge_mode(std::string_view s) noexcept {
    if (s == "normal")    return ARK_COURSE_GAUGE_NORMAL;
    if (s == "hard")      return ARK_COURSE_GAUGE_HARD;
    if (s == "tempest")   return ARK_COURSE_GAUGE_TEMPEST;
    if (s == "fatalis")   return ARK_COURSE_GAUGE_FATALIS;
    if (s == "carryover") return ARK_COURSE_GAUGE_CARRYOVER;
    return std::nullopt;
}

// ============================================================================
// Init / Shutdown & Event Callbacks
// ============================================================================

bool StandaloneModesExtension::init(const ArkModContext* ctx, const ArkHostAPI* host) {
    if (!sdk_.bind(ctx, host) || !sdk_.lifecycle() || !sdk_.lua()) return false;

    gameplay_ = sdk_.import_api<ArkGameplayAPI>(ARK_GAMEPLAY_API_MOD_ID, ARK_GAMEPLAY_API_NAME,
                                                ARK_GAMEPLAY_API_VERSION);
    input_pipeline_ = sdk_.import_api<ArkInputPipelineAPI>(ARK_INPUT_PIPELINE_API_MOD_ID,
                                                           ARK_INPUT_PIPELINE_API_NAME,
                                                           ARK_INPUT_PIPELINE_API_VERSION);
    ui_tree_ = sdk_.import_api<ArkUiTreeAPI>(ARK_UI_TREE_API_MOD_ID, ARK_UI_TREE_API_NAME,
                                             ARK_UI_TREE_API_VERSION);
    services_ = sdk_.import_api<ArkRuntimeServicesAPI>(ARK_RUNTIME_SERVICES_API_MOD_ID,
                                                       ARK_RUNTIME_SERVICES_API_NAME,
                                                       ARK_RUNTIME_SERVICES_API_VERSION);

    sandbox_mode_.store(sdk_.sandbox_mode(), std::memory_order_release);

    seed_builtin_modifiers();

    if (services_ && services_->hooks_set_default_fallback) {
        (void)services_->hooks_set_default_fallback(kPresentationPoint,
                                                    &StandaloneModesExtension::on_presentation_fallback_cb,
                                                    this);
    }

    api_export_ = sdk_.export_api(ARK_MODES_API_NAME, ARK_MODES_API_VERSION, &kModesApi,
                                  static_cast<uint32_t>(sizeof(ArkModesAPI)));

    subs_.add(sdk_.on_scene_enter(&StandaloneModesExtension::on_scene_enter_cb, this));
    subs_.add(sdk_.on_scene_exit(&StandaloneModesExtension::on_scene_exit_cb, this));
    subs_.add(sdk_.on_binary_event(ARK_EVENT_TOPIC_SANDBOX_CHANGED,
                                   &StandaloneModesExtension::on_sandbox_changed_cb, this));
    subs_.add(sdk_.on_binary_event(ARK_EVENT_TOPIC_MOD_UNLOADED,
                                   &StandaloneModesExtension::on_mod_unloaded_cb, this));
    subs_.add(sdk_.on_binary_event(ARK_GAMEPLAY_TOPIC_CHART_READY,
                                   &StandaloneModesExtension::on_chart_ready_cb, this));
    subs_.add(sdk_.on_binary_event(ARK_GAMEPLAY_TOPIC_SETTLE,
                                   &StandaloneModesExtension::on_settle_cb, this));

    (void)register_modes_lua_bridge(sdk_.ctx(), sdk_.lua(), this);
    return true;
}

void StandaloneModesExtension::shutdown() {
    clear_builtin_gameplay_modifiers();
    clear_course_overlay();

    // Release retained Lua callbacks cleanly before unregistering namespace.
    std::vector<ArkLuaCallbackRef> to_release;
    {
        std::lock_guard lock(mutex_);
        for (const auto& e : mod_listeners_) to_release.push_back(e.cb_ref);
        for (const auto& e : course_listeners_) to_release.push_back(e.cb_ref);
        mod_listeners_.clear();
        course_listeners_.clear();
    }
    if (sdk_.bound() && sdk_.lua() && sdk_.lua()->lua_release_callback) {
        for (const auto ref : to_release) {
            if (ref != ARK_INVALID_LUA_CALLBACK_REF) sdk_.lua()->lua_release_callback(sdk_.ctx(), ref);
        }
    }

    if (services_ && services_->settings_unregister_callback_owner) {
        services_->settings_unregister_callback_owner(kCallbackOwnerId);
    }
    {
        std::lock_guard lock(mutex_);
        setting_bindings_.clear();
    }

    if (sdk_.bound()) {
        unregister_modes_lua_bridge(sdk_.ctx(), sdk_.lua());
    }
    subs_.clear();
    api_export_.reset();
    if (services_ && services_->hooks_set_default_fallback) {
        (void)services_->hooks_set_default_fallback(kPresentationPoint, nullptr, nullptr);
    }

    gameplay_ = nullptr;
    input_pipeline_ = nullptr;
    ui_tree_ = nullptr;
    services_ = nullptr;
    sdk_.reset();
}

void StandaloneModesExtension::on_scene_enter_cb(const ArkSceneEventInfo* ev, void* ud) {
    auto* self = static_cast<StandaloneModesExtension*>(ud);
    if (!self || !ev || !ev->scene_name) return;
    const uint64_t handle = ev->root_node_handle;
    const std::string_view name(ev->scene_name);
    if (name == "CourseSelectScene") {
        void* raw = (self->ui_tree_ && self->ui_tree_->raw_node_of) ? self->ui_tree_->raw_node_of(handle) : nullptr;
        if (!raw && handle != kInvalidNodeHandle) {
            raw = reinterpret_cast<void*>(static_cast<uintptr_t>(handle));
        }
        if (raw) self->attach_course_scene(raw, handle);
    }
    if (name == "NormalGameResultScene" || name == "CourseGameResultScene" || name == "WorldGameResultScene") {
        self->on_results_enter(name, handle);
    }
}

void StandaloneModesExtension::on_scene_exit_cb(const ArkSceneEventInfo* ev, void* ud) {
    auto* self = static_cast<StandaloneModesExtension*>(ud);
    if (!self || !ev || !ev->scene_name) return;
    if (std::string_view(ev->scene_name) != "CourseSelectScene") return;
    const uint64_t handle = ev->root_node_handle;
    void* raw = (self->ui_tree_ && self->ui_tree_->raw_node_of) ? self->ui_tree_->raw_node_of(handle) : nullptr;
    if (!raw && handle != kInvalidNodeHandle) {
        raw = reinterpret_cast<void*>(static_cast<uintptr_t>(handle));
    }
    {
        std::lock_guard lock(self->mutex_);
        if (raw == nullptr && self->active_course_root_ == handle) {
            raw = self->active_course_scene_;
        }
    }
    self->detach_course_scene(raw);
}

void StandaloneModesExtension::on_sandbox_changed_cb(const ArkModBinaryEvent* ev, void* ud) {
    auto* self = static_cast<StandaloneModesExtension*>(ud);
    if (!self || !ev || ev->type_tag != ARK_EVENT_TAG_SANDBOX_CHANGED ||
        !ev->payload_data || ev->struct_size < sizeof(ArkSandboxChangedEvent)) return;
    const auto* payload = static_cast<const ArkSandboxChangedEvent*>(ev->payload_data);
    self->set_sandbox_mode(payload->mode);
}

void StandaloneModesExtension::on_mod_unloaded_cb(const ArkModBinaryEvent* ev, void* ud) {
    auto* self = static_cast<StandaloneModesExtension*>(ud);
    if (!self || !ev || ev->type_tag != ARK_EVENT_TAG_MOD_UNLOADED ||
        !ev->payload_data || ev->struct_size < sizeof(ArkModUnloadedEvent)) return;
    const auto* payload = static_cast<const ArkModUnloadedEvent*>(ev->payload_data);
    self->unregister_mod(std::string_view(payload->mod_id, strnlen(payload->mod_id, sizeof(payload->mod_id))));
}

void StandaloneModesExtension::on_chart_ready_cb(const ArkModBinaryEvent* ev, void* ud) {
    auto* self = static_cast<StandaloneModesExtension*>(ud);
    if (!self || !ev || ev->type_tag != ARK_GAMEPLAY_TAG_CHART_READY ||
        !ev->payload_data || ev->struct_size < sizeof(ArkGameplayChartReadyEvent)) return;
    const auto* payload = static_cast<const ArkGameplayChartReadyEvent*>(ev->payload_data);
    self->on_gameplay_enter(payload->root_node_handle,
                            std::string_view(payload->song_id, strnlen(payload->song_id, sizeof(payload->song_id))),
                            payload->difficulty);
}

void StandaloneModesExtension::on_settle_cb(const ArkModBinaryEvent* ev, void* ud) {
    auto* self = static_cast<StandaloneModesExtension*>(ud);
    if (!self || !ev || ev->type_tag != ARK_GAMEPLAY_TAG_SETTLE ||
        !ev->payload_data || ev->struct_size < sizeof(ArkGameplaySettleEvent)) return;
    const auto* payload = static_cast<const ArkGameplaySettleEvent*>(ev->payload_data);
    if (!payload->active_game) return;
    if (!payload->has_result) {
        self->on_gameplay_exit(payload->root_node_handle, nullptr);
        return;
    }
    PlayResultInfo r{};
    r.song_id.assign(payload->result_song_id, strnlen(payload->result_song_id, sizeof(payload->result_song_id)));
    r.difficulty = payload->result_difficulty;
    r.score = payload->score;
    r.hp = payload->hp;
    r.combo = payload->max_combo;
    r.max_pure = payload->max_pure;
    r.pure = payload->pure;
    r.far = payload->far;
    r.lost = payload->lost;
    r.cleared = (payload->cleared != 0);
    r.track_lost = (payload->track_lost != 0);
    self->on_gameplay_exit(payload->root_node_handle, &r);
}

void StandaloneModesExtension::on_presentation_fallback_cb(void* ud) {
    if (auto* self = static_cast<StandaloneModesExtension*>(ud)) {
        self->clear_course_overlay();
        (void)self->set_native_course_ui_hidden(false);
    }
}

void StandaloneModesExtension::on_setting_toggled_cb(int32_t opt, void* ud) {
    auto* binding = static_cast<SettingToggleBinding*>(ud);
    if (binding && binding->self) {
        (void)binding->self->set_modifier_enabled(binding->modifier_id, opt != 0, true);
    }
}

void StandaloneModesExtension::visibility_render_transform_cb(ArkNoteRenderTransformCtx* ctx, void* ud) {
    auto* params = static_cast<VisibilityTransformParams*>(ud);
    if (!ctx || !params) return;
    const bool want_sudden = params->want_sudden.load(std::memory_order_acquire);
    const float cutoff_z = params->cutoff_z.load(std::memory_order_acquire);
    const float z = ctx->pos_z;
    if (want_sudden) {
        if (z < cutoff_z) {
            ctx->hidden = 1;
            ctx->alpha = 0.0f;
        }
    } else {
        if (z > cutoff_z) {
            const float t = std::clamp((cutoff_z - z) / std::min(-1.0f, cutoff_z), 0.0f, 1.0f);
            const float min_a = (ctx->kind == kNoteKindArc) ? 0.2f : 0.0f;
            ctx->alpha = std::max(min_a, ctx->alpha * (1.0f - t));
            if (ctx->alpha <= 0.01f) ctx->hidden = 1;
        }
    }
}

void StandaloneModesExtension::seed_builtin_modifiers() {
    auto add = [&](std::string id,
                   std::string name,
                   std::string desc,
                   ArkModifierCategory cat,
                   std::string conflict_group,
                   std::unordered_map<std::string, std::string> cfg = {}) {
        ModifierState st;
        st.spec.id = std::move(id);
        st.spec.owner_mod_id = "ark";
        st.spec.name = std::move(name);
        st.spec.description = std::move(desc);
        st.spec.category = cat;
        st.spec.affects_gameplay = true;
        st.spec.builtin = true;
        st.spec.conflict_group = std::move(conflict_group);
        st.spec.default_config = cfg;
        st.config = std::move(cfg);
        st.enabled = false;
        modifiers_.insert_or_assign(st.spec.id, std::move(st));
    };

    add("ark:sudden_plus", "Sudden+", "Hides approaching notes near the far lane horizon",
        ARK_MOD_CAT_VISUAL, "visibility", {{"ratio", "0.40"}});
    add("ark:hidden_plus", "Hidden+", "Fades approaching notes before reaching the judgement line",
        ARK_MOD_CAT_VISUAL, "visibility", {{"ratio", "0.35"}});
    add("ark:mirror", "Mirror", "Mirrors ground lanes and sky X coordinates",
        ARK_MOD_CAT_CHART, "lane_layout");
    add("ark:random_lanes", "Random", "Permutes ground lane columns deterministically per chart",
        ARK_MOD_CAT_CHART, "lane_layout");
    add("ark:s_random", "S-Random", "Randomizes per-note lanes while avoiding jack collisions",
        ARK_MOD_CAT_CHART, "lane_layout");
    add("ark:autoplay", "Autoplay", "Offline deterministic bot play (always latches NOT SAVED)",
        ARK_MOD_CAT_ASSIST, "", {{"target_delta_ms", "0"}});
    add("ark:strict_timing", "Strict Timing", "Tightens Pure/Far/Lost timing windows for accuracy training",
        ARK_MOD_CAT_TIMING, "timing_window", {{"pure_ms", "35"}, {"far_ms", "75"}, {"lost_ms", "100"}});
}

void StandaloneModesExtension::set_sandbox_mode(ArkSandboxMode mode) noexcept {
    sandbox_mode_.store(mode, std::memory_order_release);
}

ArkSandboxMode StandaloneModesExtension::sandbox_mode() const noexcept {
    return sandbox_mode_.load(std::memory_order_acquire);
}

// ============================================================================
// CourseSelectScene Lifecycle & Presentation
// ============================================================================

void StandaloneModesExtension::attach_course_scene(void* scene_ptr, uint64_t root_handle) {
    std::lock_guard lock(mutex_);
    active_course_scene_ = scene_ptr;
    active_course_root_ = root_handle;
    if (selected_course_id_.empty() && !courses_.empty()) {
        selected_course_id_ = courses_.begin()->first;
    }
}

void StandaloneModesExtension::detach_course_scene(void* scene_ptr) {
    std::vector<uint64_t> nodes;
    std::vector<std::pair<uint64_t, bool>> restore_native;
    {
        std::lock_guard lock(mutex_);
        if (scene_ptr && active_course_scene_ != scene_ptr) return;
        active_course_scene_ = nullptr;
        active_course_root_ = kInvalidNodeHandle;
        nodes.swap(overlay_nodes_);
        restore_native.swap(hidden_native_children_);
        presentation_ = {};
        presentation_owner_mod_.clear();
    }
    teardown_overlay_handles(std::move(nodes), std::move(restore_native));
}

bool StandaloneModesExtension::is_course_scene_active() const {
    std::lock_guard lock(mutex_);
    return active_course_scene_ != nullptr && active_course_root_ != kInvalidNodeHandle;
}

uint64_t StandaloneModesExtension::active_course_root() const {
    std::lock_guard lock(mutex_);
    return active_course_root_;
}

bool StandaloneModesExtension::select_course(std::string_view course_id) {
    std::lock_guard lock(mutex_);
    if (!courses_.contains(std::string(course_id))) return false;
    selected_course_id_ = std::string(course_id);
    presentation_.selected_course_id = selected_course_id_;
    return true;
}

std::string StandaloneModesExtension::selected_course_id() const {
    std::lock_guard lock(mutex_);
    return selected_course_id_;
}

void StandaloneModesExtension::teardown_overlay_handles(
    std::vector<uint64_t> nodes,
    std::vector<std::pair<uint64_t, bool>> restore_native) {
    if (!ui_tree_) return;
    for (auto it = nodes.rbegin(); it != nodes.rend(); ++it) {
        if (*it != kInvalidNodeHandle && ui_tree_->is_handle_valid && ui_tree_->is_handle_valid(*it)) {
            if (ui_tree_->remove_handle_node) (void)ui_tree_->remove_handle_node(*it);
        }
    }
    for (const auto& [child, was_visible] : restore_native) {
        if (child != kInvalidNodeHandle && ui_tree_->is_handle_valid && ui_tree_->is_handle_valid(child)) {
            if (ui_tree_->set_handle_visible) (void)ui_tree_->set_handle_visible(child, was_visible);
        }
    }
}

bool StandaloneModesExtension::set_native_course_ui_hidden(bool hidden) {
    if (!ui_tree_ || !ui_tree_->is_handle_valid || !ui_tree_->set_handle_visible) return false;
    uint64_t root = kInvalidNodeHandle;
    std::unordered_set<uint64_t> managed;
    std::vector<std::pair<uint64_t, bool>> to_restore;
    {
        std::lock_guard lock(mutex_);
        if (active_course_root_ == kInvalidNodeHandle) return false;
        root = active_course_root_;
        managed.insert(overlay_nodes_.begin(), overlay_nodes_.end());
        if (!hidden) {
            to_restore.swap(hidden_native_children_);
            presentation_.native_ui_hidden = false;
        }
    }

    if (!hidden) {
        for (const auto& [child, was_visible] : to_restore) {
            if (ui_tree_->is_handle_valid(child)) (void)ui_tree_->set_handle_visible(child, was_visible);
        }
        return true;
    }

    std::vector<uint64_t> children;
    if (ui_tree_->get_handle_children) {
        const size_t n = ui_tree_->get_handle_children(root, nullptr, 0);
        if (n > 0) {
            children.resize(n);
            const size_t got = ui_tree_->get_handle_children(root, children.data(), children.size());
            children.resize(std::min(got, children.size()));
        }
    }
    std::vector<std::pair<uint64_t, bool>> newly_hidden;
    for (const auto child : children) {
        if (child == kInvalidNodeHandle || managed.contains(child)) continue;
        bool was_vis = true;
        if (ui_tree_->is_handle_visible) (void)ui_tree_->is_handle_visible(child, &was_vis);
        newly_hidden.emplace_back(child, was_vis);
        (void)ui_tree_->set_handle_visible(child, false);
    }

    std::lock_guard lock(mutex_);
    if (hidden_native_children_.empty()) {
        hidden_native_children_ = std::move(newly_hidden);
    }
    presentation_.native_ui_hidden = true;
    return true;
}

void StandaloneModesExtension::clear_course_overlay() {
    std::vector<uint64_t> nodes;
    std::vector<std::pair<uint64_t, bool>> restore_native;
    {
        std::lock_guard lock(mutex_);
        nodes.swap(overlay_nodes_);
        restore_native.swap(hidden_native_children_);
        presentation_ = {};
        presentation_owner_mod_.clear();
    }
    teardown_overlay_handles(std::move(nodes), std::move(restore_native));
}

bool StandaloneModesExtension::render_course_overlay(std::string_view owner_mod_id,
                                                     const CoursePresentationOptions& opts,
                                                     std::string* out_error) {
    if (!ui_tree_ || !ui_tree_->create_draw_node || !ui_tree_->draw_solid_rect ||
        !ui_tree_->draw_rect || !ui_tree_->create_label || !ui_tree_->set_handle_position) {
        return fail(out_error, "Course presentation requires CocosBridge");
    }
    if (owner_mod_id.empty()) return fail(out_error, "owner_mod_id required");

    uint64_t scene_root = kInvalidNodeHandle;
    std::vector<CourseSpec> ordered;
    std::vector<CourseProgressRecord> progress_list;
    std::string sel_id;
    size_t active_mod_cnt = 0;
    {
        std::lock_guard lock(mutex_);
        if (active_course_root_ == kInvalidNodeHandle) {
            return fail(out_error, "CourseSelectScene is not active");
        }
        scene_root = active_course_root_;
        sel_id = selected_course_id_;
        ordered.reserve(courses_.size());
        for (const auto& [_, spec] : courses_) ordered.push_back(spec);
        std::sort(ordered.begin(), ordered.end(), [](const CourseSpec& a, const CourseSpec& b) {
            if (a.tier != b.tier) return a.tier < b.tier;
            return a.id < b.id;
        });
        progress_list.reserve(ordered.size());
        for (const auto& c : ordered) {
            progress_list.push_back(load_progress_locked(c.id));
        }
        for (const auto& [_, st] : modifiers_) {
            if (st.enabled) ++active_mod_cnt;
        }
    }

    clear_course_overlay();

    ArkUiVisibleRect vr{0.0f, 0.0f, 1280.0f, 720.0f};
    if (ui_tree_->get_visible_rect) (void)ui_tree_->get_visible_rect(&vr);
    const float panel_w = std::clamp(std::isfinite(opts.width) ? opts.width : 840.0f,
                                     360.0f, std::max(360.0f, vr.width - 64.0f));
    const float panel_h = std::clamp(std::isfinite(opts.height) ? opts.height : 480.0f,
                                     240.0f, std::max(240.0f, vr.height - 64.0f));
    const float panel_x = vr.origin_x + (vr.width - panel_w) * 0.5f;
    const float panel_y = vr.origin_y + (vr.height - panel_h) * 0.5f;

    const std::string owner_str(owner_mod_id);
    const uint64_t canvas = ui_tree_->create_draw_node(owner_str.c_str(), scene_root, opts.z_order);
    if (canvas == kInvalidNodeHandle) {
        return fail(out_error, "failed to create CourseSelect overlay DrawNode");
    }

    std::vector<uint64_t> created;
    created.push_back(canvas);

    (void)ui_tree_->draw_solid_rect(canvas, panel_x, panel_y, panel_w, panel_h, 14, 18, 32, 224);
    (void)ui_tree_->draw_rect(canvas, panel_x, panel_y, panel_w, panel_h, 2.0f, 120, 210, 255, 210);

    {
        std::ostringstream hdr;
        hdr << "OFFLINE CUSTOM COURSES (" << ordered.size() << ")  |  ACTIVE MODIFIERS: " << active_mod_cnt;
        const std::string hdr_str = hdr.str();
        const auto lbl = ui_tree_->create_label(owner_str.c_str(), canvas, hdr_str.c_str(), 0.68f, 2);
        if (lbl != kInvalidNodeHandle) {
            (void)ui_tree_->set_handle_position(lbl, panel_x + panel_w * 0.5f, panel_y + panel_h - 32.0f);
            created.push_back(lbl);
        }
    }

    const int32_t max_cards = std::clamp(opts.max_visible_cards, 1, 10);
    const size_t show_cnt = std::min(ordered.size(), static_cast<size_t>(max_cards));
    const float card_h = 56.0f;
    const float card_gap = 10.0f;
    const float card_w = panel_w - 44.0f;
    const float start_y = panel_y + panel_h - 72.0f - card_h;

    for (size_t i = 0; i < show_cnt; ++i) {
        const auto& c = ordered[i];
        const auto& pr = progress_list[i];
        const float cx = panel_x + 22.0f;
        const float cy = start_y - static_cast<float>(i) * (card_h + card_gap);
        const bool is_sel = (!sel_id.empty() && sel_id == c.id);
        const uint8_t fr = pr.cleared ? 24 : (is_sel ? 42 : 24);
        const uint8_t fg = pr.cleared ? 66 : (is_sel ? 54 : 28);
        const uint8_t fb = pr.cleared ? 78 : (is_sel ? 96 : 46);
        const uint8_t fa = pr.cleared ? 225 : (is_sel ? 235 : 215);
        const uint8_t br = is_sel ? 255 : (pr.cleared ? 90 : 95);
        const uint8_t bg = is_sel ? 220 : (pr.cleared ? 235 : 110);
        const uint8_t bb = is_sel ? 95 : (pr.cleared ? 220 : 145);
        const uint8_t ba = is_sel ? 255 : (pr.cleared ? 225 : 180);

        (void)ui_tree_->draw_solid_rect(canvas, cx, cy, card_w, card_h, fr, fg, fb, fa);
        (void)ui_tree_->draw_rect(canvas, cx, cy, card_w, card_h, is_sel ? 2.5f : 1.5f, br, bg, bb, ba);

        std::ostringstream line;
        line << "[T" << c.tier << "] " << (c.title.empty() ? c.id : c.title)
             << " (" << c.stages.size() << " stages, " << gauge_mode_name(c.gauge_mode) << ")";
        if (pr.cleared) {
            line << "  CLEAR " << pr.best_grade << " " << pr.best_total_score;
        } else if (!c.badge_label.empty()) {
            line << "  [" << c.badge_label << "]";
        }
        const std::string line_str = line.str();
        const auto clbl = ui_tree_->create_label(owner_str.c_str(), canvas, line_str.c_str(), 0.56f, 2);
        if (clbl != kInvalidNodeHandle) {
            (void)ui_tree_->set_handle_position(clbl, cx + card_w * 0.5f, cy + card_h * 0.5f);
            created.push_back(clbl);
        }
    }

    {
        std::lock_guard lock(mutex_);
        overlay_nodes_ = std::move(created);
        presentation_owner_mod_ = owner_str;
        presentation_.active = true;
        presentation_.visible_course_count = show_cnt;
        presentation_.selected_course_id = sel_id;
        presentation_.root_node = canvas;
    }

    if (opts.hide_native_ui) {
        (void)set_native_course_ui_hidden(true);
    }
    return true;
}

CoursePresentationState StandaloneModesExtension::presentation_state() const {
    std::lock_guard lock(mutex_);
    return presentation_;
}

// ============================================================================
// Custom Course / Medley Registry & State Machine
// ============================================================================

bool StandaloneModesExtension::register_course(CourseSpec spec, std::string* out_error) {
    if (!is_safe_id(spec.id)) return fail(out_error, "invalid course id");
    if (spec.owner_mod_id.empty()) return fail(out_error, "course owner_mod_id is required");
    if (spec.id.starts_with("ark:")) return fail(out_error, "course id cannot use reserved 'ark:' namespace");
    if (spec.stages.empty() || spec.stages.size() > 16) return fail(out_error, "course must define between 1 and 16 stages");
    if (!std::isfinite(spec.initial_hp) || spec.initial_hp <= 0.0f || spec.initial_hp > 100.0f) {
        return fail(out_error, "course initial_hp must be finite in (0, 100]");
    }
    if (!std::isfinite(spec.min_hp_clear) || spec.min_hp_clear < 0.0f || spec.min_hp_clear > 100.0f) {
        return fail(out_error, "course min_hp_clear must be finite in [0, 100]");
    }
    for (const auto& st : spec.stages) {
        if (st.song_id.empty() && st.random_pool.empty()) {
            return fail(out_error, "every course stage requires song_id or non-empty random_pool");
        }
        if (st.scroll_speed_override &&
            (!std::isfinite(*st.scroll_speed_override) || *st.scroll_speed_override <= 0.0f ||
             *st.scroll_speed_override > 10.0f)) {
            return fail(out_error, "course stage scroll_speed_override must be finite in (0, 10]");
        }
        for (const auto& pe : st.random_pool) {
            if (pe.song_id.empty()) return fail(out_error, "course random_pool entry missing song_id");
        }
    }

    const std::string cid = spec.id;
    const std::string owner = spec.owner_mod_id;
    const std::string title = spec.title.empty() ? spec.id : spec.title;
    {
        std::lock_guard lock(mutex_);
        if (auto it = courses_.find(cid); it != courses_.end() && it->second.owner_mod_id != owner) {
            return fail(out_error, "course id already registered by another mod");
        }
        courses_.insert_or_assign(cid, std::move(spec));
        if (selected_course_id_.empty()) selected_course_id_ = cid;
    }

    if (services_ && services_->registry_register_descriptor) {
        const std::string qid = (cid.find(':') != std::string::npos) ? cid : (owner + ":" + cid);
        ArkRegistryDescriptorSpec desc{};
        desc.base_id = "ark:course";
        desc.description = title.c_str();
        desc.access_tier = kAccessTierOfflineNotSaved;
        (void)services_->registry_register_descriptor(owner.c_str(), "course", qid.c_str(),
                                                      &desc, true, nullptr, 0);
    }
    return true;
}

bool StandaloneModesExtension::unregister_course(std::string_view owner_mod_id, std::string_view course_id) {
    bool removed = false;
    bool abort_active = false;
    std::string reg_id;
    {
        std::lock_guard lock(mutex_);
        auto it = courses_.find(std::string(course_id));
        if (it == courses_.end()) return false;
        if (!owner_mod_id.empty() && it->second.owner_mod_id != owner_mod_id) return false;
        reg_id = (it->first.find(':') != std::string::npos)
            ? it->first
            : (it->second.owner_mod_id + ":" + it->first);
        courses_.erase(it);
        if (selected_course_id_ == course_id) {
            selected_course_id_ = courses_.empty() ? std::string{} : courses_.begin()->first;
        }
        if (active_run_ && active_run_->active && active_run_->course_id == course_id) {
            abort_active = true;
        }
        removed = true;
    }
    if (abort_active) (void)abort_course("course_unregistered");
    if (removed && services_ && services_->registry_unregister_descriptor && !reg_id.empty()) {
        const std::string owner_str(owner_mod_id);
        (void)services_->registry_unregister_descriptor("course", reg_id.c_str(), owner_str.c_str());
    }
    return removed;
}

std::vector<CourseSpec> StandaloneModesExtension::list_courses() const {
    std::lock_guard lock(mutex_);
    std::vector<CourseSpec> out;
    out.reserve(courses_.size());
    for (const auto& [_, spec] : courses_) out.push_back(spec);
    std::sort(out.begin(), out.end(), [](const CourseSpec& a, const CourseSpec& b) {
        if (a.tier != b.tier) return a.tier < b.tier;
        return a.id < b.id;
    });
    return out;
}

std::optional<CourseSpec> StandaloneModesExtension::get_course(std::string_view course_id) const {
    std::lock_guard lock(mutex_);
    auto it = courses_.find(std::string(course_id));
    if (it == courses_.end()) return std::nullopt;
    return it->second;
}

std::optional<std::string> StandaloneModesExtension::storage_get_str(std::string_view bucket,
                                                                     std::string_view key) const {
    if (!services_ || !services_->storage_get_string) return std::nullopt;
    const std::string b(bucket);
    const std::string k(key);
    size_t len = 0;
    char stack_buf[512]{};
    if (!services_->storage_get_string(b.c_str(), k.c_str(), stack_buf, sizeof(stack_buf), &len)) {
        return std::nullopt;
    }
    if (len < sizeof(stack_buf)) return std::string(stack_buf, len);
    std::string out(len + 1, '\0');
    size_t len2 = 0;
    if (!services_->storage_get_string(b.c_str(), k.c_str(), out.data(), out.size(), &len2)) {
        return std::nullopt;
    }
    out.resize(std::min(len2, out.size() - 1));
    return out;
}

CourseProgressRecord StandaloneModesExtension::load_progress_locked(std::string_view course_id) const {
    CourseProgressRecord rec;
    rec.course_id = std::string(course_id);
    const auto raw = storage_get_str("ark.modes_courses", storage_key_for_course(course_id));
    if (!raw || raw->empty()) return rec;

    std::vector<std::string> parts;
    std::string cur;
    for (char c : *raw) {
        if (c == '|') {
            parts.push_back(cur);
            cur.clear();
        } else {
            cur.push_back(c);
        }
    }
    parts.push_back(cur);
    if (parts.size() >= 7) {
        rec.cleared = (parts[0] == "1");
        rec.attempts = parse_i32(parts[1], 0);
        rec.best_total_score = parse_i32(parts[2], 0);
        rec.best_remaining_hp = parse_finite_float(parts[3], 0.0f);
        rec.best_grade = parts[4];
        rec.badge_earned = parts[5];
        rec.last_played_at = static_cast<int64_t>(std::strtoll(parts[6].c_str(), nullptr, 10));
    }
    return rec;
}

bool StandaloneModesExtension::save_progress_locked(const CourseProgressRecord& rec) const {
    if (!services_ || !services_->storage_set_string || !services_->storage_save) return false;
    auto clean_pipe = [](std::string s) {
        for (char& c : s) {
            if (c == '|' || c == '\n' || c == '\r') c = '_';
        }
        return s;
    };
    std::ostringstream oss;
    oss << (rec.cleared ? "1" : "0") << "|"
        << rec.attempts << "|"
        << rec.best_total_score << "|"
        << std::fixed << std::setprecision(2) << rec.best_remaining_hp << "|"
        << clean_pipe(rec.best_grade) << "|"
        << clean_pipe(rec.badge_earned) << "|"
        << rec.last_played_at;
    const std::string key = storage_key_for_course(rec.course_id);
    const std::string val = oss.str();
    (void)services_->storage_set_string("ark.modes_courses", key.c_str(), val.c_str());
    return services_->storage_save("ark.modes_courses");
}

std::optional<CourseProgressRecord> StandaloneModesExtension::get_course_progress(std::string_view course_id) const {
    std::lock_guard lock(mutex_);
    if (!courses_.contains(std::string(course_id))) return std::nullopt;
    return load_progress_locked(course_id);
}

bool StandaloneModesExtension::reset_course_progress(std::string_view owner_mod_id,
                                                     std::string_view course_id,
                                                     std::string* out_error) {
    std::lock_guard lock(mutex_);
    auto it = courses_.find(std::string(course_id));
    if (it == courses_.end()) return fail(out_error, "unknown course id");
    if (!owner_mod_id.empty() && it->second.owner_mod_id != owner_mod_id) {
        return fail(out_error, "only the owning mod may reset this course's progress");
    }
    if (services_ && services_->storage_remove_key && services_->storage_save) {
        const std::string key = storage_key_for_course(course_id);
        (void)services_->storage_remove_key("ark.modes_courses", key.c_str());
        (void)services_->storage_save("ark.modes_courses");
    }
    return true;
}

std::vector<ResolvedCourseStage> StandaloneModesExtension::resolve_course_stages(
    const CourseSpec& spec, uint64_t seed) const {
    uint64_t rng = (seed != 0) ? seed : hash_fnv1a64(spec.id);
    std::unordered_set<std::string> used_songs;
    std::vector<ResolvedCourseStage> out;
    out.reserve(spec.stages.size());

    for (const auto& st : spec.stages) {
        ResolvedCourseStage rs;
        rs.title_override = st.title_override;
        rs.scroll_speed_override = st.scroll_speed_override;
        rs.aff_override = st.aff_override;

        if (!st.random_pool.empty()) {
            std::vector<const CoursePoolEntry*> fresh;
            fresh.reserve(st.random_pool.size());
            for (const auto& pe : st.random_pool) {
                if (!used_songs.contains(pe.song_id)) fresh.push_back(&pe);
            }
            if (!fresh.empty()) {
                const size_t idx = static_cast<size_t>(splitmix64(rng) % fresh.size());
                rs.song_id = fresh[idx]->song_id;
                rs.difficulty = fresh[idx]->difficulty;
            } else {
                const size_t idx = static_cast<size_t>(splitmix64(rng) % st.random_pool.size());
                rs.song_id = st.random_pool[idx].song_id;
                rs.difficulty = st.random_pool[idx].difficulty;
            }
        } else {
            rs.song_id = st.song_id;
            rs.difficulty = st.difficulty;
        }
        used_songs.insert(rs.song_id);
        out.push_back(std::move(rs));
    }
    return out;
}

bool StandaloneModesExtension::launch_stage_unlocked(const ResolvedCourseStage& stage,
                                                     const ActiveCourseRun& run,
                                                     std::string* out_error) {
    if (gameplay_ && gameplay_->latch_chart_not_saved) {
        (void)gameplay_->latch_chart_not_saved("modes:custom_course");
    }
    if (!gameplay_ || !gameplay_->launch_song_ex) return true;

    std::string title;
    if (!stage.title_override.empty()) {
        title = stage.title_override;
    } else if (!run.title.empty()) {
        title = run.title + " [" + std::to_string(run.stage_index + 1) + "/" +
                std::to_string(run.resolved_stages.size()) + "]";
    }

    ArkPlayLaunchOptions opts{};
    opts.game_mode = 0;
    if (stage.scroll_speed_override) {
        opts.has_scroll_speed = 1;
        opts.scroll_speed = *stage.scroll_speed_override;
    }
    opts.aff_override = stage.aff_override.empty() ? nullptr : stage.aff_override.c_str();
    opts.title_override = title.empty() ? nullptr : title.c_str();

    char err_buf[256]{};
    if (!gameplay_->launch_song_ex(stage.song_id.c_str(), stage.difficulty, &opts, err_buf, sizeof(err_buf))) {
        return fail(out_error, err_buf[0] ? std::string_view(err_buf) : "failed to launch course stage song");
    }
    return true;
}

bool StandaloneModesExtension::start_course(std::string_view course_id,
                                            uint64_t seed,
                                            bool auto_launch_stage,
                                            std::string* out_error) {
    if (sandbox_mode_.load(std::memory_order_acquire) != ARK_SANDBOX_OFFLINE) {
        return fail(out_error, "custom courses require ARK_SANDBOX_OFFLINE");
    }

    ActiveCourseRun run_copy;
    ResolvedCourseStage first_stage;
    {
        std::lock_guard lock(mutex_);
        auto it = courses_.find(std::string(course_id));
        if (it == courses_.end()) return fail(out_error, "unknown custom course id");
        if (active_run_ && active_run_->active) return fail(out_error, "another custom course run is already active");

        const CourseSpec& spec = it->second;
        ActiveCourseRun run;
        run.active = true;
        run.run_id = next_run_id_++;
        run.seed = (seed != 0) ? seed : hash_fnv1a64(spec.id);
        run.course_id = spec.id;
        run.owner_mod_id = spec.owner_mod_id;
        run.title = spec.title.empty() ? spec.id : spec.title;
        run.badge_label = spec.badge_label;
        run.gauge_mode = spec.gauge_mode;
        run.carryover_hp = spec.carryover_hp;
        run.initial_hp = spec.initial_hp;
        run.min_hp_clear = spec.min_hp_clear;
        run.min_total_score = spec.min_total_score;
        run.stage_index = 0;
        run.current_hp = spec.initial_hp;
        run.resolved_stages = resolve_course_stages(spec, run.seed);
        if (run.resolved_stages.empty()) return fail(out_error, "course resolved to zero stages");
        first_stage = run.resolved_stages[0];
        active_run_ = run;
        run_copy = std::move(run);
    }

    if (gameplay_ && gameplay_->latch_chart_not_saved) {
        (void)gameplay_->latch_chart_not_saved("modes:custom_course");
    }

    if (auto_launch_stage) {
        std::string launch_err;
        if (!launch_stage_unlocked(first_stage, run_copy, &launch_err)) {
            std::lock_guard lock(mutex_);
            if (active_run_ && active_run_->run_id == run_copy.run_id) {
                active_run_.reset();
            }
            return fail(out_error, launch_err);
        }
    }

    notify_course_event("course_started", run_copy);
    return true;
}

bool StandaloneModesExtension::advance_next_stage(std::string* out_error) {
    ActiveCourseRun run_copy;
    ResolvedCourseStage next_stage;
    {
        std::lock_guard lock(mutex_);
        if (!active_run_ || !active_run_->active || !active_run_->awaiting_next_stage) {
            return fail(out_error, "no pending next course stage to launch");
        }
        if (active_run_->stage_index < 0 ||
            static_cast<size_t>(active_run_->stage_index) >= active_run_->resolved_stages.size()) {
            return fail(out_error, "course stage index out of range");
        }
        active_run_->awaiting_next_stage = false;
        next_stage = active_run_->resolved_stages[static_cast<size_t>(active_run_->stage_index)];
        run_copy = *active_run_;
    }

    std::string launch_err;
    if (!launch_stage_unlocked(next_stage, run_copy, &launch_err)) {
        std::lock_guard lock(mutex_);
        if (active_run_ && active_run_->run_id == run_copy.run_id) {
            active_run_->awaiting_next_stage = true;
        }
        return fail(out_error, launch_err);
    }

    notify_course_event("stage_launched", run_copy);
    return true;
}

bool StandaloneModesExtension::abort_course(std::string_view) {
    ActiveCourseRun ended;
    {
        std::lock_guard lock(mutex_);
        if (!active_run_ || !active_run_->active) return false;
        active_run_->active = false;
        active_run_->failed = true;
        active_run_->awaiting_next_stage = false;
        active_run_->active_root = kInvalidNodeHandle;
        ended = *active_run_;
        last_run_ = ended;
        active_run_.reset();
    }
    notify_course_event("course_aborted", ended);
    return true;
}

std::optional<ActiveCourseRun> StandaloneModesExtension::active_course_run() const {
    std::lock_guard lock(mutex_);
    if (!active_run_ || !active_run_->active) return std::nullopt;
    return active_run_;
}

std::optional<ActiveCourseRun> StandaloneModesExtension::last_course_run() const {
    std::lock_guard lock(mutex_);
    return last_run_;
}

// ============================================================================
// Composable Modifier Registry
// ============================================================================

bool StandaloneModesExtension::modifiers_conflict_locked(const ModifierSpec& a, const ModifierSpec& b) const {
    if (a.id == b.id) return false;
    if (!a.conflict_group.empty() && a.conflict_group == b.conflict_group) return true;
    for (const auto& cid : a.conflicts_with) {
        if (cid == b.id) return true;
    }
    for (const auto& cid : b.conflicts_with) {
        if (cid == a.id) return true;
    }
    return false;
}

bool StandaloneModesExtension::register_modifier(ModifierSpec spec, std::string* out_error) {
    if (!is_safe_id(spec.id)) return fail(out_error, "invalid modifier id");
    if (spec.owner_mod_id.empty()) return fail(out_error, "modifier owner_mod_id is required");
    if (!spec.builtin && spec.id.starts_with("ark:")) {
        return fail(out_error, "custom modifier id cannot use reserved 'ark:' namespace");
    }
    if (spec.category != ARK_MOD_CAT_VISUAL) spec.affects_gameplay = true;

    const std::string mid = spec.id;
    const std::string owner = spec.owner_mod_id;
    const std::string mname = spec.name.empty() ? spec.id : spec.name;
    const std::string mdesc = spec.description;
    const bool expose_settings = spec.expose_in_settings;
    const bool affects_gp = spec.affects_gameplay;
    const std::string setting_id = setting_id_for_modifier(mid);

    SettingToggleBinding* binding_ptr = nullptr;
    {
        std::lock_guard lock(mutex_);
        if (auto it = modifiers_.find(mid); it != modifiers_.end()) {
            if (it->second.spec.builtin || it->second.spec.owner_mod_id != owner) {
                return fail(out_error, "modifier id already registered");
            }
        }
        ModifierState st;
        st.config = spec.default_config;
        st.spec = std::move(spec);
        st.enabled = false;
        modifiers_.insert_or_assign(mid, std::move(st));
        if (expose_settings) {
            auto binding = std::make_unique<SettingToggleBinding>(SettingToggleBinding{this, mid});
            binding_ptr = binding.get();
            setting_bindings_[setting_id] = std::move(binding);
        }
    }

    if (services_ && services_->registry_register_descriptor) {
        const std::string qid = (mid.find(':') != std::string::npos) ? mid : (owner + ":" + mid);
        const std::string& desc_str = mdesc.empty() ? mname : mdesc;
        ArkRegistryDescriptorSpec desc{};
        desc.base_id = "ark:modifier";
        desc.description = desc_str.c_str();
        desc.access_tier = affects_gp ? kAccessTierOfflineNotSaved : kAccessTierStandard;
        (void)services_->registry_register_descriptor(owner.c_str(), "modifier", qid.c_str(),
                                                      &desc, true, nullptr, 0);
    }

    if (expose_settings && binding_ptr && services_ &&
        services_->settings_register_category && services_->settings_register_toggle) {
        (void)services_->settings_register_category("modifiers", "Modifiers", 130);
        (void)services_->settings_register_toggle(
            kCallbackOwnerId, owner.c_str(), setting_id.c_str(), "modifiers",
            mname.c_str(), mdesc.c_str(), 0,
            &StandaloneModesExtension::on_setting_toggled_cb, binding_ptr);
    }
    return true;
}

bool StandaloneModesExtension::unregister_modifier(std::string_view owner_mod_id, std::string_view modifier_id) {
    bool was_enabled = false;
    std::string reg_id;
    std::string setting_id;
    std::vector<std::string> active_after;
    std::unique_ptr<SettingToggleBinding> removed_binding;
    {
        std::lock_guard lock(mutex_);
        auto it = modifiers_.find(std::string(modifier_id));
        if (it == modifiers_.end() || it->second.spec.builtin) return false;
        if (!owner_mod_id.empty() && it->second.spec.owner_mod_id != owner_mod_id) return false;
        was_enabled = it->second.enabled;
        reg_id = (it->first.find(':') != std::string::npos)
            ? it->first
            : (it->second.spec.owner_mod_id + ":" + it->first);
        setting_id = setting_id_for_modifier(it->first);
        if (auto sit = setting_bindings_.find(setting_id); sit != setting_bindings_.end()) {
            removed_binding = std::move(sit->second);
            setting_bindings_.erase(sit);
        }
        modifiers_.erase(it);

        for (auto& [_, st] : modifiers_) {
            if (!st.enabled) continue;
            for (const auto& req : st.spec.requires_ids) {
                if (req == modifier_id) {
                    st.enabled = false;
                    was_enabled = true;
                    break;
                }
            }
        }
        if (was_enabled) {
            for (const auto& [id, st] : modifiers_) {
                if (st.enabled) active_after.push_back(id);
            }
            std::sort(active_after.begin(), active_after.end());
        }
    }

    if (removed_binding && services_ && services_->settings_unregister_item) {
        (void)services_->settings_unregister_item(setting_id.c_str());
    }
    if (services_ && services_->registry_unregister_descriptor && !reg_id.empty()) {
        const std::string owner_str(owner_mod_id);
        (void)services_->registry_unregister_descriptor("modifier", reg_id.c_str(), owner_str.c_str());
    }
    if (was_enabled) notify_modifiers_changed(active_after);
    return true;
}

std::vector<ModifierState> StandaloneModesExtension::list_modifiers(
    std::optional<ArkModifierCategory> filter) const {
    std::lock_guard lock(mutex_);
    std::vector<ModifierState> out;
    for (const auto& [_, st] : modifiers_) {
        if (filter && st.spec.category != *filter) continue;
        out.push_back(st);
    }
    std::sort(out.begin(), out.end(), [](const ModifierState& a, const ModifierState& b) {
        if (a.spec.priority != b.spec.priority) return a.spec.priority < b.spec.priority;
        return a.spec.id < b.spec.id;
    });
    return out;
}

std::optional<ModifierState> StandaloneModesExtension::get_modifier(std::string_view modifier_id) const {
    std::lock_guard lock(mutex_);
    auto it = modifiers_.find(std::string(modifier_id));
    if (it == modifiers_.end()) return std::nullopt;
    return it->second;
}

std::vector<std::string> StandaloneModesExtension::active_modifier_ids() const {
    std::lock_guard lock(mutex_);
    std::vector<std::string> out;
    for (const auto& [id, st] : modifiers_) {
        if (st.enabled) out.push_back(id);
    }
    std::sort(out.begin(), out.end());
    return out;
}

bool StandaloneModesExtension::is_modifier_enabled(std::string_view modifier_id) const {
    std::lock_guard lock(mutex_);
    auto it = modifiers_.find(std::string(modifier_id));
    return it != modifiers_.end() && it->second.enabled;
}

bool StandaloneModesExtension::has_gameplay_affecting_modifiers() const {
    std::lock_guard lock(mutex_);
    for (const auto& [_, st] : modifiers_) {
        if (st.enabled && st.spec.affects_gameplay) return true;
    }
    return false;
}

std::vector<std::string> StandaloneModesExtension::list_conflicts_for(std::string_view modifier_id) const {
    std::lock_guard lock(mutex_);
    std::vector<std::string> out;
    auto it = modifiers_.find(std::string(modifier_id));
    if (it == modifiers_.end()) return out;
    for (const auto& [other_id, other] : modifiers_) {
        if (modifiers_conflict_locked(it->second.spec, other.spec)) out.push_back(other_id);
    }
    std::sort(out.begin(), out.end());
    return out;
}

ModifierToggleResult StandaloneModesExtension::set_modifier_enabled(std::string_view modifier_id,
                                                                    bool enabled,
                                                                    bool replace_conflicts) {
    ModifierToggleResult res;
    std::vector<std::string> active_after;
    std::vector<ModifierState> active_states;
    bool need_reapply_gameplay = false;
    bool need_latch_not_saved = false;

    {
        std::lock_guard lock(mutex_);
        auto it = modifiers_.find(std::string(modifier_id));
        if (it == modifiers_.end()) {
            res.error = "unknown modifier id";
            return res;
        }
        ModifierState& target = it->second;

        if (enabled) {
            if (target.spec.affects_gameplay &&
                sandbox_mode_.load(std::memory_order_acquire) != ARK_SANDBOX_OFFLINE) {
                res.error = "offline sandbox required for gameplay-affecting modifier";
                return res;
            }
            for (const auto& req : target.spec.requires_ids) {
                auto rit = modifiers_.find(req);
                if (rit == modifiers_.end() || !rit->second.enabled) {
                    res.error = "missing required active modifier: " + req;
                    return res;
                }
            }
            std::vector<std::string> conflicts;
            for (const auto& [other_id, other] : modifiers_) {
                if (other.enabled && modifiers_conflict_locked(target.spec, other.spec)) {
                    conflicts.push_back(other_id);
                }
            }
            std::sort(conflicts.begin(), conflicts.end());
            if (!conflicts.empty() && !replace_conflicts) {
                res.error = "modifier conflicts with active modifier: " + conflicts.front();
                return res;
            }
            for (const auto& cid : conflicts) {
                modifiers_[cid].enabled = false;
                res.disabled_conflicts.push_back(cid);
            }
            target.enabled = true;
            if (target.spec.affects_gameplay && gameplay_active_) {
                need_latch_not_saved = true;
            }
        } else {
            target.enabled = false;
            bool changed = true;
            while (changed) {
                changed = false;
                for (auto& [other_id, other] : modifiers_) {
                    if (!other.enabled) continue;
                    for (const auto& req : other.spec.requires_ids) {
                        auto rit = modifiers_.find(req);
                        if (rit == modifiers_.end() || !rit->second.enabled) {
                            other.enabled = false;
                            res.disabled_dependents.push_back(other_id);
                            changed = true;
                            break;
                        }
                    }
                }
            }
            std::sort(res.disabled_dependents.begin(), res.disabled_dependents.end());
        }

        for (const auto& [id, st] : modifiers_) {
            if (st.enabled) {
                active_after.push_back(id);
                active_states.push_back(st);
            }
        }
        std::sort(active_after.begin(), active_after.end());
        need_reapply_gameplay = gameplay_active_;
        res.ok = true;
    }

    if (need_latch_not_saved && gameplay_ && gameplay_->latch_chart_not_saved) {
        (void)gameplay_->latch_chart_not_saved("modes:modifier");
    }
    if (need_reapply_gameplay) {
        clear_builtin_gameplay_modifiers();
        apply_builtin_gameplay_modifiers(active_states);
    }
    notify_modifiers_changed(active_after);
    return res;
}

bool StandaloneModesExtension::set_modifier_config(std::string_view modifier_id,
                                                   std::string_view key,
                                                   std::string_view value,
                                                   std::string* out_error) {
    if (key.empty() || key.size() > 64) return fail(out_error, "invalid modifier config key");
    if (value.size() > 256) return fail(out_error, "modifier config value too long");

    if (key == "ratio" || key == "pure_ms" || key == "far_ms" || key == "lost_ms" ||
        key == "target_delta_ms" || key == "scroll_speed_mul" || key == "score_multiplier") {
        std::string tmp(value);
        char* end = nullptr;
        const float v = std::strtof(tmp.c_str(), &end);
        if (end == tmp.c_str() || !std::isfinite(v)) return fail(out_error, "numeric modifier config must be finite");
        if (key == "ratio" && (v < 0.0f || v > 0.95f)) {
            return fail(out_error, "visibility ratio must be in [0.0, 0.95]");
        }
    }

    bool reapply = false;
    std::vector<ModifierState> active_states;
    {
        std::lock_guard lock(mutex_);
        auto it = modifiers_.find(std::string(modifier_id));
        if (it == modifiers_.end()) return fail(out_error, "unknown modifier id");
        it->second.config[std::string(key)] = std::string(value);
        if (gameplay_active_ && it->second.enabled) {
            reapply = true;
            for (const auto& [_, st] : modifiers_) {
                if (st.enabled) active_states.push_back(st);
            }
        }
    }

    if (reapply) {
        clear_builtin_gameplay_modifiers();
        apply_builtin_gameplay_modifiers(active_states);
    }
    return true;
}

std::optional<std::string> StandaloneModesExtension::get_modifier_config(std::string_view modifier_id,
                                                                         std::string_view key) const {
    std::lock_guard lock(mutex_);
    auto it = modifiers_.find(std::string(modifier_id));
    if (it == modifiers_.end()) return std::nullopt;
    auto kit = it->second.config.find(std::string(key));
    if (kit == it->second.config.end()) return std::nullopt;
    return kit->second;
}

// ============================================================================
// Gameplay Lifecycle Integration
// ============================================================================

void StandaloneModesExtension::apply_builtin_gameplay_modifiers(const std::vector<ModifierState>& active_mods) {
    bool want_autoplay = false;
    int32_t autoplay_delta = 0;
    bool want_timing = false;
    ArkTimingWindowOverride timing_ov{};
    bool want_sudden = false;
    bool want_hidden = false;
    float vis_ratio = 0.40f;
    bool any_gameplay = false;

    for (const auto& st : active_mods) {
        if (!st.enabled) continue;
        if (st.spec.affects_gameplay) any_gameplay = true;
        if (st.spec.id == "ark:autoplay") {
            want_autoplay = true;
            if (auto it = st.config.find("target_delta_ms"); it != st.config.end()) {
                autoplay_delta = std::clamp(parse_i32(it->second, 0), -100, 100);
            }
        } else if (st.spec.id == "ark:strict_timing") {
            want_timing = true;
            timing_ov.max_pure_ms = 18;
            timing_ov.pure_ms = 35;
            timing_ov.far_ms = 75;
            timing_ov.lost_ms = 100;
            if (auto it = st.config.find("pure_ms"); it != st.config.end()) {
                timing_ov.pure_ms = std::clamp(parse_i32(it->second, 35), 10, 120);
                timing_ov.max_pure_ms = std::max<int32_t>(5, timing_ov.pure_ms / 2);
            }
            if (auto it = st.config.find("far_ms"); it != st.config.end()) {
                timing_ov.far_ms = std::clamp(parse_i32(it->second, 75), timing_ov.pure_ms, 200);
            }
            if (auto it = st.config.find("lost_ms"); it != st.config.end()) {
                timing_ov.lost_ms = std::clamp(parse_i32(it->second, 100), timing_ov.far_ms, 250);
            }
        } else if (st.spec.id == "ark:sudden_plus") {
            want_sudden = true;
            if (auto it = st.config.find("ratio"); it != st.config.end()) {
                vis_ratio = std::clamp(parse_finite_float(it->second, 0.40f), 0.05f, 0.90f);
            }
        } else if (st.spec.id == "ark:hidden_plus") {
            want_hidden = true;
            if (auto it = st.config.find("ratio"); it != st.config.end()) {
                vis_ratio = std::clamp(parse_finite_float(it->second, 0.35f), 0.05f, 0.90f);
            }
        }
    }

    if (any_gameplay && gameplay_ && gameplay_->latch_chart_not_saved) {
        (void)gameplay_->latch_chart_not_saved("modes:modifier");
    }

    if (want_autoplay && input_pipeline_ && input_pipeline_->set_autoplay &&
        sandbox_mode_.load(std::memory_order_acquire) == ARK_SANDBOX_OFFLINE) {
        if (input_pipeline_->set_autoplay(kCallbackOwnerId, true, autoplay_delta)) {
            std::lock_guard lock(mutex_);
            applied_autoplay_ = true;
        }
    }

    if (want_timing && input_pipeline_ && input_pipeline_->set_timing_window_override &&
        sandbox_mode_.load(std::memory_order_acquire) == ARK_SANDBOX_OFFLINE) {
        if (input_pipeline_->set_timing_window_override(kCallbackOwnerId, &timing_ov)) {
            std::lock_guard lock(mutex_);
            applied_timing_override_ = true;
        }
    }

    if ((want_sudden || want_hidden) && gameplay_ && gameplay_->add_note_render_transform) {
        const float lane_far_z = -18000.0f;
        const float cutoff_z = want_sudden ? lane_far_z * (1.0f - vis_ratio) : lane_far_z * vis_ratio;
        vis_params_.want_sudden.store(want_sudden, std::memory_order_release);
        vis_params_.cutoff_z.store(cutoff_z, std::memory_order_release);
        const uint64_t tid = gameplay_->add_note_render_transform(
            kCallbackOwnerId, 50, &StandaloneModesExtension::visibility_render_transform_cb, &vis_params_);
        std::lock_guard lock(mutex_);
        visibility_render_transform_id_ = tid;
    }
}

void StandaloneModesExtension::clear_builtin_gameplay_modifiers() {
    bool undo_autoplay = false;
    bool undo_timing = false;
    uint64_t tid = 0;
    {
        std::lock_guard lock(mutex_);
        undo_autoplay = applied_autoplay_;
        undo_timing = applied_timing_override_;
        tid = visibility_render_transform_id_;
        applied_autoplay_ = false;
        applied_timing_override_ = false;
        visibility_render_transform_id_ = 0;
    }
    if (undo_autoplay && input_pipeline_ && input_pipeline_->set_autoplay) {
        (void)input_pipeline_->set_autoplay(kCallbackOwnerId, false, 0);
    }
    if (undo_timing && input_pipeline_ && input_pipeline_->clear_timing_window_override) {
        (void)input_pipeline_->clear_timing_window_override(kCallbackOwnerId);
    }
    if (tid != 0 && gameplay_ && gameplay_->remove_note_render_transform) {
        (void)gameplay_->remove_note_render_transform(kCallbackOwnerId, tid);
    }
}

void StandaloneModesExtension::on_gameplay_enter(uint64_t root, std::string_view song_id, int32_t difficulty) {
    std::vector<ModifierState> active_mods;
    bool course_bound = false;
    float apply_hp = -1.0f;
    {
        std::lock_guard lock(mutex_);
        gameplay_active_ = true;
        for (const auto& [_, st] : modifiers_) {
            if (st.enabled) active_mods.push_back(st);
        }
        if (active_run_ && active_run_->active &&
            active_run_->stage_index >= 0 &&
            static_cast<size_t>(active_run_->stage_index) < active_run_->resolved_stages.size()) {
            const auto& st = active_run_->resolved_stages[static_cast<size_t>(active_run_->stage_index)];
            if (st.song_id == song_id && st.difficulty == difficulty) {
                active_run_->active_root = root;
                active_run_->awaiting_next_stage = false;
                course_bound = true;
                if (active_run_->carryover_hp) apply_hp = active_run_->current_hp;
            }
        }
    }

    if (course_bound && gameplay_ && gameplay_->latch_chart_not_saved) {
        (void)gameplay_->latch_chart_not_saved("modes:custom_course");
    }
    if (course_bound && apply_hp >= 0.0f && gameplay_ && gameplay_->get_gameplay_snapshot && gameplay_->set_hp) {
        ArkGameplaySnapshot snap{};
        if (gameplay_->get_gameplay_snapshot(&snap) && snap.active) {
            (void)gameplay_->set_hp(apply_hp);
        }
    }
    if (!active_mods.empty()) {
        apply_builtin_gameplay_modifiers(active_mods);
    }
}

void StandaloneModesExtension::on_gameplay_exit(uint64_t root, const PlayResultInfo* result) {
    clear_builtin_gameplay_modifiers();

    std::optional<std::pair<std::string, ActiveCourseRun>> event_to_emit;
    {
        std::lock_guard lock(mutex_);
        gameplay_active_ = false;
        if (active_run_ && active_run_->active &&
            active_run_->active_root != kInvalidNodeHandle &&
            active_run_->active_root == root) {
            active_run_->active_root = kInvalidNodeHandle;
            if (!result) {
                active_run_->active = false;
                active_run_->failed = true;
                active_run_->awaiting_next_stage = false;
                auto prog = load_progress_locked(active_run_->course_id);
                prog.attempts += 1;
                prog.last_played_at = now_unix_sec();
                (void)save_progress_locked(prog);
                last_run_ = *active_run_;
                event_to_emit = std::make_pair(std::string("course_failed"), *active_run_);
                active_run_.reset();
            } else {
                const int32_t st_idx = active_run_->stage_index;
                CourseStageResult sr;
                sr.stage_index = st_idx;
                sr.song_id = result->song_id;
                sr.difficulty = result->difficulty;
                sr.score = result->score;
                sr.hp = std::clamp(std::isfinite(result->hp) ? result->hp : 0.0f, 0.0f, 100.0f);
                sr.max_combo = result->combo;
                sr.max_pure = result->max_pure;
                sr.pure = result->pure;
                sr.far = result->far;
                sr.lost = result->lost;

                const bool stage_survived = (active_run_->gauge_mode == ARK_COURSE_GAUGE_NORMAL)
                    ? (sr.hp >= 70.0f && result->cleared)
                    : (sr.hp > 0.0f && !result->track_lost);
                sr.cleared = stage_survived;

                active_run_->stage_results.push_back(sr);
                active_run_->total_score += sr.score;
                active_run_->max_combo = std::max(active_run_->max_combo, sr.max_combo);
                active_run_->total_max_pure += sr.max_pure;
                active_run_->total_pure += sr.pure;
                active_run_->total_far += sr.far;
                active_run_->total_lost += sr.lost;
                active_run_->current_hp = sr.hp;

                const size_t total_stages = active_run_->resolved_stages.size();
                if (!stage_survived) {
                    active_run_->active = false;
                    active_run_->failed = true;
                    active_run_->completed = false;
                    active_run_->grade = compute_course_grade(
                        active_run_->total_score, static_cast<int32_t>(total_stages));
                    auto prog = load_progress_locked(active_run_->course_id);
                    prog.attempts += 1;
                    prog.last_played_at = now_unix_sec();
                    (void)save_progress_locked(prog);
                    last_run_ = *active_run_;
                    event_to_emit = std::make_pair(std::string("course_failed"), *active_run_);
                    active_run_.reset();
                } else if (static_cast<size_t>(st_idx + 1) < total_stages) {
                    active_run_->stage_index = st_idx + 1;
                    active_run_->awaiting_next_stage = true;
                    event_to_emit = std::make_pair(std::string("stage_cleared"), *active_run_);
                } else {
                    const bool passed_final =
                        (active_run_->current_hp >= active_run_->min_hp_clear) &&
                        (active_run_->total_score >= active_run_->min_total_score);
                    active_run_->active = false;
                    active_run_->completed = passed_final;
                    active_run_->failed = !passed_final;
                    active_run_->awaiting_next_stage = false;
                    active_run_->grade = compute_course_grade(
                        active_run_->total_score, static_cast<int32_t>(total_stages));

                    auto prog = load_progress_locked(active_run_->course_id);
                    prog.attempts += 1;
                    prog.last_played_at = now_unix_sec();
                    if (passed_final) {
                        prog.cleared = true;
                        if (active_run_->total_score >= prog.best_total_score) {
                            prog.best_total_score = active_run_->total_score;
                            prog.best_grade = active_run_->grade;
                        }
                        if (active_run_->current_hp > prog.best_remaining_hp) {
                            prog.best_remaining_hp = active_run_->current_hp;
                        }
                        if (!active_run_->badge_label.empty()) {
                            prog.badge_earned = active_run_->badge_label;
                        }
                    }
                    (void)save_progress_locked(prog);
                    last_run_ = *active_run_;
                    event_to_emit = std::make_pair(
                        std::string(passed_final ? "course_cleared" : "course_failed"),
                        *active_run_);
                    active_run_.reset();
                }
            }
        }
    }

    if (event_to_emit) {
        notify_course_event(event_to_emit->first, event_to_emit->second);
    }
}

void StandaloneModesExtension::on_results_enter(std::string_view, uint64_t) {}

// ============================================================================
// Lua Callback Listeners & Mod Teardown
// ============================================================================

uint64_t StandaloneModesExtension::add_modifiers_changed_lua_listener(std::string mod_id, ArkLuaCallbackRef cb_ref) {
    if (cb_ref == ARK_INVALID_LUA_CALLBACK_REF) return 0;
    std::lock_guard lock(mutex_);
    const uint64_t id = next_listener_id_++;
    mod_listeners_.push_back({id, std::move(mod_id), cb_ref});
    return id;
}

bool StandaloneModesExtension::remove_modifiers_changed_lua_listener(uint64_t handle) {
    ArkLuaCallbackRef to_release = ARK_INVALID_LUA_CALLBACK_REF;
    {
        std::lock_guard lock(mutex_);
        for (auto it = mod_listeners_.begin(); it != mod_listeners_.end(); ++it) {
            if (it->id == handle) {
                to_release = it->cb_ref;
                mod_listeners_.erase(it);
                break;
            }
        }
    }
    if (to_release == ARK_INVALID_LUA_CALLBACK_REF) return false;
    if (sdk_.bound() && sdk_.lua() && sdk_.lua()->lua_release_callback) {
        sdk_.lua()->lua_release_callback(sdk_.ctx(), to_release);
    }
    return true;
}

uint64_t StandaloneModesExtension::add_course_event_lua_listener(std::string mod_id, ArkLuaCallbackRef cb_ref) {
    if (cb_ref == ARK_INVALID_LUA_CALLBACK_REF) return 0;
    std::lock_guard lock(mutex_);
    const uint64_t id = next_listener_id_++;
    course_listeners_.push_back({id, std::move(mod_id), cb_ref});
    return id;
}

bool StandaloneModesExtension::remove_course_event_lua_listener(uint64_t handle) {
    ArkLuaCallbackRef to_release = ARK_INVALID_LUA_CALLBACK_REF;
    {
        std::lock_guard lock(mutex_);
        for (auto it = course_listeners_.begin(); it != course_listeners_.end(); ++it) {
            if (it->id == handle) {
                to_release = it->cb_ref;
                course_listeners_.erase(it);
                break;
            }
        }
    }
    if (to_release == ARK_INVALID_LUA_CALLBACK_REF) return false;
    if (sdk_.bound() && sdk_.lua() && sdk_.lua()->lua_release_callback) {
        sdk_.lua()->lua_release_callback(sdk_.ctx(), to_release);
    }
    return true;
}

void StandaloneModesExtension::notify_modifiers_changed(const std::vector<std::string>& active_ids) {
    if (!sdk_.bound() || !sdk_.lua() || !sdk_.lua()->lua_invoke_callback) return;
    std::vector<ArkLuaCallbackRef> refs;
    {
        std::lock_guard lock(mutex_);
        refs.reserve(mod_listeners_.size());
        for (const auto& e : mod_listeners_) refs.push_back(e.cb_ref);
    }
    struct Payload {
        const ArkHostLuaBridgeAPI* lua;
        const std::vector<std::string>* ids;
    } payload{sdk_.lua(), &active_ids};

    for (const auto ref : refs) {
        (void)sdk_.lua()->lua_invoke_callback(
            sdk_.ctx(), ref,
            [](ArkLuaCallContext* call, void* ud) {
                auto* p = static_cast<Payload*>(ud);
                push_string_array_arg(call, p->lua, *p->ids);
            },
            &payload);
    }
}

void StandaloneModesExtension::notify_course_event(std::string_view event_type, const ActiveCourseRun& run) {
    if (!sdk_.bound() || !sdk_.lua() || !sdk_.lua()->lua_invoke_callback) return;
    std::vector<ArkLuaCallbackRef> refs;
    {
        std::lock_guard lock(mutex_);
        refs.reserve(course_listeners_.size());
        for (const auto& e : course_listeners_) refs.push_back(e.cb_ref);
    }
    struct Payload {
        const ArkHostLuaBridgeAPI* lua;
        std::string_view ev_type;
        const ActiveCourseRun* run;
    } payload{sdk_.lua(), event_type, &run};

    for (const auto ref : refs) {
        (void)sdk_.lua()->lua_invoke_callback(
            sdk_.ctx(), ref,
            [](ArkLuaCallContext* call, void* ud) {
                auto* p = static_cast<Payload*>(ud);
                const ArkValue ev = ark::sdk::val::string(p->ev_type);
                (void)p->lua->lua_push_result(call, &ev);
                push_course_run_arg(call, p->lua, *p->run);
            },
            &payload);
    }
}

void StandaloneModesExtension::unregister_mod(std::string_view mod_id) {
    if (mod_id.empty()) return;

    bool clear_overlay = false;
    bool abort_active = false;
    bool mods_changed = false;
    std::vector<std::string> active_after;
    std::vector<std::pair<std::string, std::string>> reg_removals;
    std::vector<std::pair<std::string, std::unique_ptr<SettingToggleBinding>>> removed_settings;
    std::vector<ArkLuaCallbackRef> release_refs;
    {
        std::lock_guard lock(mutex_);
        for (auto it = mod_listeners_.begin(); it != mod_listeners_.end();) {
            if (it->owner_mod_id == mod_id) {
                release_refs.push_back(it->cb_ref);
                it = mod_listeners_.erase(it);
            } else {
                ++it;
            }
        }
        for (auto it = course_listeners_.begin(); it != course_listeners_.end();) {
            if (it->owner_mod_id == mod_id) {
                release_refs.push_back(it->cb_ref);
                it = course_listeners_.erase(it);
            } else {
                ++it;
            }
        }
        if (presentation_owner_mod_ == mod_id) clear_overlay = true;
        if (active_run_ && active_run_->active && active_run_->owner_mod_id == mod_id) abort_active = true;

        for (auto it = courses_.begin(); it != courses_.end();) {
            if (it->second.owner_mod_id == mod_id) {
                const std::string rid = (it->first.find(':') != std::string::npos)
                    ? it->first
                    : (std::string(mod_id) + ":" + it->first);
                reg_removals.emplace_back("course", rid);
                if (selected_course_id_ == it->first) selected_course_id_.clear();
                it = courses_.erase(it);
            } else {
                ++it;
            }
        }
        if (selected_course_id_.empty() && !courses_.empty()) {
            selected_course_id_ = courses_.begin()->first;
        }

        std::unordered_set<std::string> removed_mods;
        for (auto it = modifiers_.begin(); it != modifiers_.end();) {
            if (!it->second.spec.builtin && it->second.spec.owner_mod_id == mod_id) {
                if (it->second.enabled) mods_changed = true;
                removed_mods.insert(it->first);
                const std::string sid = setting_id_for_modifier(it->first);
                if (auto sit = setting_bindings_.find(sid); sit != setting_bindings_.end()) {
                    removed_settings.emplace_back(sid, std::move(sit->second));
                    setting_bindings_.erase(sit);
                }
                const std::string rid = (it->first.find(':') != std::string::npos)
                    ? it->first
                    : (std::string(mod_id) + ":" + it->first);
                reg_removals.emplace_back("modifier", rid);
                it = modifiers_.erase(it);
            } else {
                ++it;
            }
        }
        if (!removed_mods.empty()) {
            for (auto& [_, st] : modifiers_) {
                if (!st.enabled) continue;
                for (const auto& req : st.spec.requires_ids) {
                    if (removed_mods.contains(req)) {
                        st.enabled = false;
                        mods_changed = true;
                        break;
                    }
                }
            }
        }
        if (mods_changed) {
            for (const auto& [id, st] : modifiers_) {
                if (st.enabled) active_after.push_back(id);
            }
            std::sort(active_after.begin(), active_after.end());
        }
    }

    if (sdk_.bound() && sdk_.lua() && sdk_.lua()->lua_release_callback) {
        for (const auto ref : release_refs) {
            if (ref != ARK_INVALID_LUA_CALLBACK_REF) sdk_.lua()->lua_release_callback(sdk_.ctx(), ref);
        }
    }
    if (services_ && services_->settings_unregister_item) {
        for (const auto& [sid, _] : removed_settings) {
            (void)services_->settings_unregister_item(sid.c_str());
        }
    }
    if (clear_overlay) clear_course_overlay();
    if (abort_active) (void)abort_course("mod_unloaded");
    if (services_ && services_->registry_unregister_descriptor) {
        const std::string owner_str(mod_id);
        for (const auto& [kind, rid] : reg_removals) {
            (void)services_->registry_unregister_descriptor(kind.c_str(), rid.c_str(), owner_str.c_str());
        }
    }
    if (mods_changed) notify_modifiers_changed(active_after);
}

} // namespace ark_modes_ext

ARK_SDK_PLUGIN_EXPORT uint32_t ark_mod_min_api_version(void) {
    return ARK_API_VERSION_PACKED;
}

ARK_SDK_PLUGIN_EXPORT bool ark_mod_init(const ArkModContext* ctx,
                                        const ArkHostAPI* host,
                                        const ArkModMetadata** out_meta) {
    if (!ctx || !host || !out_meta ||
        !ARK_API_HAS_FIELD(host, ArkHostAPI, import_mod_api) ||
        !host->import_mod_api || !host->export_mod_api) {
        return false;
    }

    auto inst = std::make_unique<ark_modes_ext::StandaloneModesExtension>();
    ark_modes_ext::g_ext.store(inst.get(), std::memory_order_release);
    if (!inst->init(ctx, host)) {
        ark_modes_ext::g_ext.store(nullptr, std::memory_order_release);
        return false;
    }
    ark_modes_ext::g_owned_ext = std::move(inst);
    *out_meta = &ark_modes_ext::kMetadata;
    return true;
}

ARK_SDK_PLUGIN_EXPORT void ark_mod_shutdown(void) {
    auto inst = std::move(ark_modes_ext::g_owned_ext);
    ark_modes_ext::g_ext.store(nullptr, std::memory_order_release);
    if (inst) {
        inst->shutdown();
    }
}
