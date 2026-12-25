/**
 * Standalone First-Party Offline World Mode Extension (`ark.world`).
 *
 * Compiles strictly against `sdk/c_api/` ONLY with zero links to any internal
 * ArkModLoader library. Exports ONLY the three frozen plugin entry symbols:
 * `ark_mod_min_api_version`, `ark_mod_init`, `ark_mod_shutdown`.
 */

#include "world_engine.hpp"
#include "ark_partner_api.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <iomanip>
#include <limits>
#include <locale>
#include <memory>
#include <sstream>
#include <unordered_set>

namespace ark_world_ext {
namespace {

constexpr std::string_view kProgressBucket = "ark.world_progress";
constexpr const char* kFormulaPoint = "ark:world.step_formula";
constexpr const char* kPresentationPoint = "ark:world.map_presentation";
constexpr float kMaxStepProgress = 1'000'000.0f;

constexpr uint32_t kAccessTierOfflineNotSaved = 1u;
constexpr uint32_t kTweenPropPosition = 0u;
constexpr uint32_t kTweenPropScale = 1u;
constexpr uint32_t kEaseOutCubic = 5u;
constexpr uint32_t kEaseOutBack = 8u;

ark::sdk::ExtensionCallGate<StandaloneWorldExtension> g_ext;
std::unique_ptr<StandaloneWorldExtension> g_owned_ext;

bool is_world_scene(std::string_view name) noexcept {
    return name == "ChapterSelectScene" || name == "MapSelectScene" || name == "MapScene";
}

const char* diff_short_label(int32_t diff) noexcept {
    switch (diff) {
        case 0: return "PST";
        case 1: return "PRS";
        case 2: return "FTR";
        case 3: return "BYD";
        case 4: return "ETR";
        default: return "";
    }
}

bool fail(std::string* error, std::string message) {
    if (error) *error = std::move(message);
    return false;
}

bool is_valid_mod_id(std::string_view mod_id) noexcept {
    if (mod_id.empty() || mod_id.size() > 96) return false;
    if (mod_id == "." || mod_id == ".." || mod_id.find("..") != std::string_view::npos) {
        return false;
    }
    for (unsigned char c : mod_id) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                        (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.';
        if (!ok) return false;
    }
    return true;
}

bool is_valid_storage_key(std::string_view key) noexcept {
    if (key.empty() || key.size() > 128) return false;
    for (unsigned char c : key) {
        if (c < 0x21 || c > 0x7E || c == '=' || c == '\\') return false;
    }
    return true;
}

bool is_valid_local_name(std::string_view local_name) noexcept {
    if (local_name.empty() || local_name.size() > 96) return false;
    for (unsigned char c : local_name) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                        (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.';
        if (!ok) return false;
    }
    return true;
}

std::optional<std::string> qualify(std::string_view owner, std::string_view id, std::string* error) {
    if (!is_valid_mod_id(owner)) {
        fail(error, "invalid world content owner");
        return std::nullopt;
    }
    if (id.empty()) {
        fail(error, "descriptor local_name must not be empty");
        return std::nullopt;
    }
    const size_t colon = id.find(':');
    if (colon != std::string_view::npos) {
        const std::string_view ns = id.substr(0, colon);
        const std::string_view local = id.substr(colon + 1);
        if (ns == "ark") {
            fail(error, "namespace 'ark:' is reserved for built-in descriptors");
            return std::nullopt;
        }
        if (ns != owner) {
            fail(error, "descriptor namespace '" + std::string(ns) +
                        "' does not match owning mod '" + std::string(owner) + "'");
            return std::nullopt;
        }
        if (!is_valid_local_name(local)) {
            fail(error, "invalid local_name in qualified descriptor id");
            return std::nullopt;
        }
        return std::string(ns) + ":" + std::string(local);
    }
    if (!is_valid_local_name(id)) {
        fail(error, "invalid local_name in descriptor id");
        return std::nullopt;
    }
    return std::string(owner) + ":" + std::string(id);
}

float base_steps(int32_t score, bool cleared, float partner_step_stat) {
    const float points = static_cast<float>(std::clamp(score, 0, 10005000));
    float rating = points / 1533333.0f;
    if (points >= 9800000.0f) {
        rating = 9.0f + (points - 9800000.0f) / 100000.0f;
    } else if (points >= 9200000.0f) {
        rating = 6.0f + (points - 9200000.0f) / 200000.0f;
    }
    if (!cleared) rating *= 0.4f;
    const float stat = std::isfinite(partner_step_stat) ? partner_step_stat : 50.0f;
    return (2.5f + 2.45f * std::sqrt(rating)) * std::clamp(stat, 1.0f, 300.0f) / 50.0f;
}

constexpr ArkModMetadata kMetadata{
    "ark.world",
    "Ark Offline World Mode Extension",
    "1.0.0",
    ARK_CAP_HUD_OVERLAY | ARK_CAP_SONG_SELECT,
    0,
};

} // namespace

ark::sdk::ExtensionCallGate<StandaloneWorldExtension>::Lease active_extension() noexcept {
    return g_ext.acquire();
}

bool StandaloneWorldExtension::init(const ArkModContext* ctx, const ArkHostAPI* host) {
    if (!sdk_.bind(ctx, host) || !sdk_.lifecycle() || !sdk_.lua()) return false;

    gameplay_ = sdk_.import_api<ArkGameplayAPI>(ARK_GAMEPLAY_API_MOD_ID, ARK_GAMEPLAY_API_NAME,
                                                ARK_GAMEPLAY_API_VERSION);
    ui_tree_ = sdk_.import_api<ArkUiTreeAPI>(ARK_UI_TREE_API_MOD_ID, ARK_UI_TREE_API_NAME,
                                             ARK_UI_TREE_API_VERSION);
    services_ = sdk_.runtime_services();

    sandbox_mode_.store(sdk_.sandbox_mode(), std::memory_order_release);

    if (services_ && services_->hooks_set_default_fallback) {
        (void)services_->hooks_set_default_fallback(kPresentationPoint,
                                                    &StandaloneWorldExtension::on_presentation_fallback_cb,
                                                    g_ext.callback_token());
    }

    subs_.add(sdk_.on_scene_enter(&StandaloneWorldExtension::on_scene_enter_cb, g_ext.callback_token()));
    subs_.add(sdk_.on_scene_exit(&StandaloneWorldExtension::on_scene_exit_cb, g_ext.callback_token()));
    subs_.add(sdk_.on_binary_event(ARK_EVENT_TOPIC_SANDBOX_CHANGED,
                                   &StandaloneWorldExtension::on_sandbox_changed_cb, g_ext.callback_token()));
    subs_.add(sdk_.on_binary_event(ARK_EVENT_TOPIC_MOD_UNLOADED,
                                   &StandaloneWorldExtension::on_mod_unloaded_cb, g_ext.callback_token()));
    subs_.add(sdk_.on_binary_event(ARK_GAMEPLAY_TOPIC_CHART_READY,
                                   &StandaloneWorldExtension::on_chart_ready_cb, g_ext.callback_token()));
    subs_.add(sdk_.on_binary_event(ARK_GAMEPLAY_TOPIC_SETTLE,
                                   &StandaloneWorldExtension::on_settle_cb, g_ext.callback_token()));

    (void)register_world_lua_bridge(sdk_.ctx(), sdk_.lua(), this);
    return true;
}

void StandaloneWorldExtension::shutdown() {
    clear_map_overlay();
    if (sdk_.bound()) {
        unregister_world_lua_bridge(sdk_.ctx(), sdk_.lua());
    }
    subs_.clear();
    if (services_ && services_->hooks_set_default_fallback) {
        (void)services_->hooks_set_default_fallback(kPresentationPoint, nullptr, nullptr);
    }
    gameplay_ = nullptr;
    ui_tree_ = nullptr;
    services_ = nullptr;
    sdk_.reset();
}

void StandaloneWorldExtension::on_scene_enter_cb(const ArkSceneEventInfo* ev, void* ud) {
    auto self = g_ext.acquire_callback(ud);
    if (!self || !ev || !ev->scene_name || !is_world_scene(ev->scene_name)) return;
    const uint64_t handle = ev->root_node_handle;
    void* raw = (self->ui_tree_ && self->ui_tree_->raw_node_of) ? self->ui_tree_->raw_node_of(handle) : nullptr;
    if (!raw && handle != kInvalidNodeHandle) {
        // Fallback sentinel for headless mock scenes where handle != 0 without a raw ptr
        raw = reinterpret_cast<void*>(static_cast<uintptr_t>(handle));
    }
    if (raw) {
        self->attach_scene(ev->scene_name, raw, handle);
    }
}

void StandaloneWorldExtension::on_scene_exit_cb(const ArkSceneEventInfo* ev, void* ud) {
    auto self = g_ext.acquire_callback(ud);
    if (!self || !ev || !ev->scene_name || !is_world_scene(ev->scene_name)) return;
    const uint64_t handle = ev->root_node_handle;
    void* raw = (self->ui_tree_ && self->ui_tree_->raw_node_of) ? self->ui_tree_->raw_node_of(handle) : nullptr;
    if (!raw && handle != kInvalidNodeHandle) {
        raw = reinterpret_cast<void*>(static_cast<uintptr_t>(handle));
    }
    // Also match by active_root_ in case raw_node_of is already invalidated on exit.
    {
        std::lock_guard lock(self->mutex_);
        if (raw == nullptr && self->active_root_ == handle) {
            raw = self->active_scene_;
        }
    }
    if (raw) {
        self->detach_scene(raw);
    }
}

void StandaloneWorldExtension::on_sandbox_changed_cb(const ArkModBinaryEvent* ev, void* ud) {
    auto self = g_ext.acquire_callback(ud);
    if (!self || !ev || ev->type_tag != ARK_EVENT_TAG_SANDBOX_CHANGED ||
        !ev->payload_data || ev->struct_size < sizeof(ArkSandboxChangedEvent)) return;
    const auto* payload = static_cast<const ArkSandboxChangedEvent*>(ev->payload_data);
    self->set_sandbox_mode(payload->mode);
}

void StandaloneWorldExtension::on_mod_unloaded_cb(const ArkModBinaryEvent* ev, void* ud) {
    auto self = g_ext.acquire_callback(ud);
    if (!self || !ev || ev->type_tag != ARK_EVENT_TAG_MOD_UNLOADED ||
        !ev->payload_data || ev->struct_size < sizeof(ArkModUnloadedEvent)) return;
    const auto* payload = static_cast<const ArkModUnloadedEvent*>(ev->payload_data);
    const size_t len = strnlen(payload->mod_id, sizeof(payload->mod_id));
    self->unregister_mod(std::string_view(payload->mod_id, len));
}

void StandaloneWorldExtension::on_chart_ready_cb(const ArkModBinaryEvent* ev, void* ud) {
    auto self = g_ext.acquire_callback(ud);
    if (!self || !ev || ev->type_tag != ARK_GAMEPLAY_TAG_CHART_READY ||
        !ev->payload_data || ev->struct_size < sizeof(ArkGameplayChartReadyEvent)) return;
    const auto* payload = static_cast<const ArkGameplayChartReadyEvent*>(ev->payload_data);
    const size_t len = strnlen(payload->song_id, sizeof(payload->song_id));
    self->on_gameplay_enter(payload->root_node_handle, std::string_view(payload->song_id, len), payload->difficulty);
}

void StandaloneWorldExtension::on_settle_cb(const ArkModBinaryEvent* ev, void* ud) {
    auto self = g_ext.acquire_callback(ud);
    if (!self || !ev || ev->type_tag != ARK_GAMEPLAY_TAG_SETTLE ||
        !ev->payload_data || ev->struct_size < sizeof(ArkGameplaySettleEvent)) return;
    const auto* payload = static_cast<const ArkGameplaySettleEvent*>(ev->payload_data);
    if (!payload->has_result) {
        self->on_gameplay_exit(payload->root_node_handle, nullptr);
        return;
    }
    PlayResultInfo r{};
    r.song_id.assign(payload->chart_song_id, strnlen(payload->chart_song_id, sizeof(payload->chart_song_id)));
    r.difficulty = payload->chart_difficulty;
    r.score = payload->score;
    r.cleared = (payload->cleared != 0);
    self->on_gameplay_exit(payload->root_node_handle, &r);
}

void StandaloneWorldExtension::on_presentation_fallback_cb(void* ud) {
    if (auto self = g_ext.acquire_callback(ud)) {
        self->clear_map_overlay();
    }
}

void StandaloneWorldExtension::on_marker_tween_complete_cb(void* ud) {
    if (auto self = g_ext.acquire_callback(ud)) {
        std::lock_guard lock(self->mutex_);
        self->presentation_.animating = false;
    }
}

void StandaloneWorldExtension::set_sandbox_mode(ArkSandboxMode mode) noexcept {
    sandbox_mode_.store(mode, std::memory_order_release);
    if (mode != ARK_SANDBOX_OFFLINE) {
        std::lock_guard lock(mutex_);
        clear_attempt_locked();
    }
}

ArkSandboxMode StandaloneWorldExtension::sandbox_mode() const noexcept {
    return sandbox_mode_.load(std::memory_order_acquire);
}

void StandaloneWorldExtension::attach_scene(std::string_view, void* scene_ptr, uint64_t root_handle) {
    std::lock_guard lock(mutex_);
    active_scene_ = scene_ptr;
    active_root_ = root_handle;
    view_.active = scene_ptr && root_handle != kInvalidNodeHandle;
}

void StandaloneWorldExtension::detach_scene(void* scene_ptr) {
    std::vector<uint64_t> nodes;
    std::vector<uint64_t> tweens;
    {
        std::lock_guard lock(mutex_);
        if (active_scene_ != scene_ptr) return;
        active_scene_ = nullptr;
        active_root_ = kInvalidNodeHandle;
        view_.active = false;
        nodes.swap(overlay_nodes_);
        tweens.swap(active_tweens_);
        hidden_native_children_.clear();
        presentation_ = {};
        presentation_owner_mod_.clear();
    }
    teardown_presentation_handles(std::move(nodes), std::move(tweens), {});
}

bool StandaloneWorldExtension::is_scene_active() const {
    std::lock_guard lock(mutex_);
    return view_.active;
}

uint64_t StandaloneWorldExtension::active_root_handle() const {
    std::lock_guard lock(mutex_);
    return active_root_;
}

bool StandaloneWorldExtension::register_chapter(WorldChapterSpec spec, std::string* error) {
    auto id = qualify(spec.owner_mod_id, spec.id, error);
    if (!id) return false;
    spec.id = *id;
    std::lock_guard lock(mutex_);
    if (chapters_.contains(*id)) return fail(error, "world chapter already registered: " + *id);
    if (services_ && services_->registry_register_descriptor) {
        ArkRegistryDescriptorSpec desc{};
        desc.description = spec.title.c_str();
        desc.access_tier = kAccessTierOfflineNotSaved;
        char err_buf[256]{};
        if (!services_->registry_register_descriptor(spec.owner_mod_id.c_str(), "world_chapter",
                                                     id->c_str(), &desc, false, err_buf, sizeof(err_buf))) {
            return fail(error, err_buf[0] ? std::string(err_buf) : "failed to register world chapter");
        }
    }
    chapters_.emplace(*id, std::move(spec));
    return true;
}

bool StandaloneWorldExtension::register_map(WorldMapSpec spec, std::string* error) {
    auto id = qualify(spec.owner_mod_id, spec.id, error);
    auto chapter_id = qualify(spec.owner_mod_id, spec.chapter_id, error);
    if (!id || !chapter_id) return false;
    spec.id = *id;
    spec.chapter_id = *chapter_id;
    if (!is_valid_storage_key("map." + spec.id)) {
        return fail(error, "qualified map id is too long for progress storage");
    }
    if (spec.steps.empty() || spec.steps.size() > static_cast<size_t>(std::numeric_limits<int32_t>::max())) {
        return fail(error, "world map requires a non-empty steps array");
    }
    std::unordered_set<std::string> reward_ids;
    for (size_t i = 0; i < spec.steps.size(); ++i) {
        auto& step = spec.steps[i];
        step.index = static_cast<int32_t>(i);
        if (!std::isfinite(step.required_steps) || step.required_steps <= 0.0f ||
            step.required_steps > kMaxStepProgress) {
            return fail(error, "required_steps must be finite and between 0 (exclusive) and 1000000");
        }
        if (step.restrict_difficulty < -1 || step.restrict_difficulty > 4) {
            return fail(error, "restrict_difficulty must be between -1 and 4");
        }
        if (step.reward && (!is_valid_local_name(step.reward->id) ||
                            step.reward->amount < 1 || !reward_ids.insert(step.reward->id).second)) {
            return fail(error, "world rewards require unique local ids and positive amounts");
        }
    }
    std::lock_guard lock(mutex_);
    if (!chapters_.contains(*chapter_id)) return fail(error, "unknown world chapter: " + *chapter_id);
    if (maps_.contains(*id)) return fail(error, "world map already registered: " + *id);
    if (services_ && services_->registry_register_descriptor) {
        const std::string step_count_str = std::to_string(spec.steps.size());
        const ArkRegistryAttrPair attrs[] = {
            {"chapter_id", chapter_id->c_str()},
            {"step_count", step_count_str.c_str()},
        };
        ArkRegistryDescriptorSpec desc{};
        desc.description = spec.title.c_str();
        desc.access_tier = kAccessTierOfflineNotSaved;
        desc.attributes = attrs;
        desc.attribute_count = 2;
        char err_buf[256]{};
        if (!services_->registry_register_descriptor(spec.owner_mod_id.c_str(), "world_map",
                                                     id->c_str(), &desc, false, err_buf, sizeof(err_buf))) {
            return fail(error, err_buf[0] ? std::string(err_buf) : "failed to register world map");
        }
    }
    maps_.emplace(*id, std::move(spec));
    return true;
}

void StandaloneWorldExtension::unregister_mod(std::string_view mod_id) {
    if (mod_id.empty()) return;
    bool clear_overlay = false;
    std::vector<std::string> removed_chapters;
    std::vector<std::string> removed_maps;
    {
        std::lock_guard lock(mutex_);
        for (auto it = chapters_.begin(); it != chapters_.end();) {
            if (it->second.owner_mod_id == mod_id) {
                removed_chapters.push_back(it->first);
                it = chapters_.erase(it);
            } else {
                ++it;
            }
        }
        for (auto it = maps_.begin(); it != maps_.end();) {
            if (it->second.owner_mod_id == mod_id) {
                removed_maps.push_back(it->first);
                it = maps_.erase(it);
            } else {
                ++it;
            }
        }
        if (!chapters_.contains(view_.chapter_id)) view_.chapter_id.clear();
        if (!maps_.contains(view_.map_id)) {
            view_.map_id.clear();
            view_.selected_step_index = 0;
        }
        if (attempt_ && !maps_.contains(attempt_->map_id)) clear_attempt_locked();
        if (pending_anim_outcome_ && !maps_.contains(pending_anim_outcome_->map_id)) {
            pending_anim_outcome_.reset();
        }
        clear_overlay = (presentation_owner_mod_ == mod_id) ||
                        (!presentation_.rendered_map_id.empty() && !maps_.contains(presentation_.rendered_map_id));
    }
    if (services_ && services_->registry_unregister_descriptor) {
        const std::string owner_str(mod_id);
        for (const auto& id : removed_chapters) {
            (void)services_->registry_unregister_descriptor("world_chapter", id.c_str(), owner_str.c_str());
        }
        for (const auto& id : removed_maps) {
            (void)services_->registry_unregister_descriptor("world_map", id.c_str(), owner_str.c_str());
        }
    }
    if (clear_overlay) clear_map_overlay();
}

std::vector<WorldChapterSpec> StandaloneWorldExtension::list_chapters() const {
    std::lock_guard lock(mutex_);
    std::vector<WorldChapterSpec> out;
    out.reserve(chapters_.size());
    for (const auto& entry : chapters_) out.push_back(entry.second);
    std::sort(out.begin(), out.end(), [](const auto& a, const auto& b) {
        if (a.order != b.order) return a.order < b.order;
        return a.id < b.id;
    });
    return out;
}

std::vector<WorldMapSpec> StandaloneWorldExtension::list_maps(std::string_view chapter_id) const {
    std::lock_guard lock(mutex_);
    std::vector<WorldMapSpec> out;
    for (const auto& entry : maps_) {
        const auto& map = entry.second;
        if (chapter_id.empty() || map.chapter_id == chapter_id) out.push_back(map);
    }
    std::sort(out.begin(), out.end(), [](const auto& a, const auto& b) { return a.id < b.id; });
    return out;
}

std::optional<WorldMapSpec> StandaloneWorldExtension::get_map(std::string_view map_id) const {
    std::lock_guard lock(mutex_);
    const auto it = maps_.find(std::string(map_id));
    if (it == maps_.end()) return std::nullopt;
    return it->second;
}

bool StandaloneWorldExtension::select_chapter(std::string_view chapter_id) {
    std::lock_guard lock(mutex_);
    if (!chapters_.contains(std::string(chapter_id))) return false;
    if (view_.chapter_id != chapter_id) {
        view_.chapter_id = chapter_id;
        view_.map_id.clear();
        view_.selected_step_index = 0;
    }
    return true;
}

bool StandaloneWorldExtension::select_map(std::string_view map_id) {
    std::lock_guard lock(mutex_);
    const auto it = maps_.find(std::string(map_id));
    if (it == maps_.end()) return false;
    view_.map_id = it->first;
    view_.chapter_id = it->second.chapter_id;
    view_.selected_step_index = load_progress_locked(it->second).current_step_index;
    return true;
}

bool StandaloneWorldExtension::select_step(int32_t step_index) {
    std::lock_guard lock(mutex_);
    const auto it = maps_.find(view_.map_id);
    if (it == maps_.end() || step_index < 0 ||
        static_cast<size_t>(step_index) >= it->second.steps.size()) return false;
    view_.selected_step_index = step_index;
    return true;
}

WorldViewState StandaloneWorldExtension::view_state() const {
    std::lock_guard lock(mutex_);
    return view_;
}

std::optional<std::string> StandaloneWorldExtension::storage_get_str(std::string_view bucket,
                                                                     std::string_view key) const {
    if (!services_ || !services_->storage_get_string) return std::nullopt;
    const std::string b(bucket);
    const std::string k(key);
    size_t len = 0;
    char stack_buf[512]{};
    if (!services_->storage_get_string(b.c_str(), k.c_str(), stack_buf, sizeof(stack_buf), &len)) {
        return std::nullopt;
    }
    if (len < sizeof(stack_buf)) {
        return std::string(stack_buf, len);
    }
    std::string out(len + 1, '\0');
    size_t len2 = 0;
    if (!services_->storage_get_string(b.c_str(), k.c_str(), out.data(), out.size(), &len2)) {
        return std::nullopt;
    }
    out.resize(std::min(len2, out.size() - 1));
    return out;
}

WorldMapProgress StandaloneWorldExtension::load_progress_locked(const WorldMapSpec& map) const {
    WorldMapProgress fresh;
    fresh.map_id = map.id;
    const auto saved = storage_get_str(kProgressBucket, "map." + map.id);
    if (!saved) return fresh;
    std::istringstream record(*saved);
    record.imbue(std::locale::classic());
    WorldMapProgress progress = fresh;
    if (!(record >> progress.current_step_index >> progress.step_progress >> progress.total_steps_climbed) ||
        progress.current_step_index < 0 || progress.step_progress < 0.0f ||
        progress.total_steps_climbed < 0.0f || !std::isfinite(progress.step_progress) ||
        !std::isfinite(progress.total_steps_climbed)) {
        return fresh;
    }
    std::string reward;
    while (record >> reward) {
        if (is_valid_local_name(reward)) progress.claimed_reward_ids.push_back(reward);
    }
    const int32_t count = static_cast<int32_t>(map.steps.size());
    if (progress.current_step_index >= count) {
        progress.completed = !map.repeatable;
        progress.current_step_index = map.repeatable ? 0 : count;
        progress.step_progress = 0.0f;
    } else {
        const auto& step = map.steps[static_cast<size_t>(progress.current_step_index)];
        progress.step_progress = std::min(progress.step_progress, step.required_steps);
    }
    return progress;
}

bool StandaloneWorldExtension::save_progress_locked(const WorldMapProgress& progress) const {
    if (!services_ || !services_->storage_set_string || !services_->storage_save) return false;
    std::ostringstream record;
    record.imbue(std::locale::classic());
    record << progress.current_step_index << ' ' << std::setprecision(std::numeric_limits<float>::max_digits10)
           << progress.step_progress << ' ' << progress.total_steps_climbed;
    for (const auto& reward : progress.claimed_reward_ids) record << ' ' << reward;
    const std::string key = "map." + progress.map_id;
    const std::string bucket(kProgressBucket);
    const auto previous = storage_get_str(kProgressBucket, key);
    if (!services_->storage_set_string(bucket.c_str(), key.c_str(), record.str().c_str())) return false;
    if (services_->storage_save(bucket.c_str())) return true;
    if (previous) {
        (void)services_->storage_set_string(bucket.c_str(), key.c_str(), previous->c_str());
    } else if (services_->storage_remove_key) {
        (void)services_->storage_remove_key(bucket.c_str(), key.c_str());
    }
    return false;
}

std::optional<WorldMapProgress> StandaloneWorldExtension::get_progress(std::string_view map_id) const {
    std::lock_guard lock(mutex_);
    const auto it = maps_.find(std::string(map_id));
    if (it == maps_.end()) return std::nullopt;
    return load_progress_locked(it->second);
}

bool StandaloneWorldExtension::reset_progress(std::string_view owner_mod_id, std::string_view map_id,
                                              std::string* error) {
    std::lock_guard lock(mutex_);
    const auto it = maps_.find(std::string(map_id));
    if (it == maps_.end() || it->second.owner_mod_id != owner_mod_id) {
        return fail(error, "progress reset requires an owned custom world map");
    }
    if (sandbox_mode() != ARK_SANDBOX_OFFLINE) return fail(error, "progress reset requires offline sandbox");
    if (attempt_ && attempt_->map_id == map_id) return fail(error, "world map has an active attempt");
    WorldMapProgress fresh;
    fresh.map_id = map_id;
    if (!save_progress_locked(fresh)) return fail(error, "failed to save world progress");
    if (view_.map_id == map_id) view_.selected_step_index = 0;
    return true;
}

float StandaloneWorldExtension::compute_step_progress(WorldStepFormulaContext& ctx) const {
    ctx.base_progress = base_steps(ctx.score, ctx.cleared, ctx.partner_step_stat);
    ctx.final_progress = ctx.base_progress;
    if (sandbox_mode() == ARK_SANDBOX_OFFLINE) {
        // WP-2.3.0-B: Query partner world step multiplier strictly in Offline custom world mode.
        // Dynamic ModBus import ensures zero startup-order coupling and immediate 1.0x fallback on unload.
        const auto* partners = sdk_.import_api<ArkPartnerSkillAPI>(
            ARK_PARTNER_API_MOD_ID, ARK_PARTNER_API_NAME, 0x00010001u);
        if (!partners) {
            partners = sdk_.import_api<ArkPartnerSkillAPI>(
                "ark.partners", ARK_PARTNER_API_NAME, 0x00010001u);
        }
        if (partners && ARK_API_HAS_FIELD(partners, ArkPartnerSkillAPI, get_active_world_step_multiplier) &&
            partners->get_active_world_step_multiplier) {
            const float mult = partners->get_active_world_step_multiplier();
            if (std::isfinite(mult) && mult > 0.0f) {
                ctx.final_progress *= std::clamp(mult, 0.01f, 100.0f);
            }
        }
        if (services_) {
            if (services_->hooks_dispatch_observers) {
                (void)services_->hooks_dispatch_observers(kFormulaPoint, "world_step_formula", &ctx);
            }
            const bool replaced = services_->hooks_invoke_replacement &&
                                  services_->hooks_invoke_replacement(kFormulaPoint, "world_step_formula", &ctx);
            if (!replaced && services_->hooks_run_modifiers) {
                (void)services_->hooks_run_modifiers(kFormulaPoint, "world_step_formula", &ctx);
            }
        }
    }
    if (!std::isfinite(ctx.final_progress)) ctx.final_progress = ctx.base_progress;
    ctx.final_progress = std::clamp(ctx.final_progress, 0.0f, kMaxStepProgress);
    return ctx.final_progress;
}

bool StandaloneWorldExtension::start_attempt(std::string_view map_id, std::string_view song_id,
                                             int32_t difficulty, std::string* error) {
    const auto can_launch = [&] {
        if (sandbox_mode() != ARK_SANDBOX_OFFLINE) return fail(error, "world launch requires offline sandbox");
        if (!gameplay_ || !gameplay_->launch_song_ex || !gameplay_->is_isolation_inline_hooks_installed ||
            !services_ || !services_->catalog_get_local_custom_song || !services_->storage_save ||
            !gameplay_->is_isolation_inline_hooks_installed()) {
            return fail(error, "world launch requires native gameplay and result isolation");
        }
        // Standalone embedders may omit the registry. When the host publishes
        // readiness, the extension must also honor a withdrawal or degradation.
        if (ARK_API_HAS_FIELD(services_, ArkRuntimeServicesAPI, registry_has_capability) &&
            services_->registry_has_capability && !services_->registry_has_capability("world_play")) {
            return fail(error, "world playback is unavailable on this host");
        }
        return true;
    };
    if (!can_launch()) return false;
    ArkLocalCustomSongInfo song{};
    const std::string song_str(song_id);
    if (!services_->catalog_get_local_custom_song(song_str.c_str(), &song) || !song.found ||
        difficulty < 0 || difficulty >= 32 ||
        (song.difficulty_mask & (1u << static_cast<uint32_t>(difficulty))) == 0) {
        return fail(error, "world launch requires a registered custom chart at the requested difficulty");
    }
    const std::string_view song_pack(song.pack_id, strnlen(song.pack_id, sizeof(song.pack_id)));
    uint64_t attempt_id = 0;
    {
        std::lock_guard lock(mutex_);
        if (attempt_) return fail(error, "another world attempt is pending or active");
        const auto it = maps_.find(std::string(map_id));
        if (it == maps_.end()) return fail(error, "unknown custom world map");
        const auto& map = it->second;
        const auto progress = load_progress_locked(map);
        if (progress.completed) return fail(error, "world map is already completed");
        const auto& step = map.steps[static_cast<size_t>(progress.current_step_index)];
        if ((!step.restrict_song_id.empty() && step.restrict_song_id != song_id) ||
            (!step.restrict_pack_id.empty() && step.restrict_pack_id != song_pack) ||
            (step.restrict_difficulty >= 0 && step.restrict_difficulty != difficulty) ||
            (!step.random_pool.empty() && std::find(step.random_pool.begin(), step.random_pool.end(), song_id) ==
                                         step.random_pool.end())) {
            return fail(error, "chart does not satisfy the active world step restrictions");
        }
        attempt_id = next_attempt_id_++;
        attempt_ = Attempt{attempt_id, it->first, song_str, difficulty};
        view_.active_attempt_map_id = it->first;
    }
    ArkPlayLaunchOptions opts{};
    opts.game_mode = 0;
    char err_buf[256]{};
    // Catalog and progress callbacks can change the live sandbox or provider
    // state. A failed recheck follows the same reservation cleanup as a failed launch.
    bool launched = false;
    if (can_launch()) {
        {
            std::lock_guard lock(mutex_);
            if (!attempt_ || attempt_->id != attempt_id) return fail(error, "world attempt was cancelled");
        }
        launched = gameplay_->launch_song_ex(song_str.c_str(), difficulty, &opts, err_buf, sizeof(err_buf));
    }
    if (!launched && error && err_buf[0]) {
        *error = err_buf;
    }
    std::lock_guard lock(mutex_);
    if (attempt_ && attempt_->id == attempt_id) {
        if (!launched) {
            clear_attempt_locked();
        } else {
            const auto& map = maps_.at(attempt_->map_id);
            view_.map_id = map.id;
            view_.chapter_id = map.chapter_id;
            view_.selected_step_index = load_progress_locked(map).current_step_index;
        }
    }
    return launched;
}

void StandaloneWorldExtension::clear_attempt_locked() {
    attempt_.reset();
    view_.active_attempt_map_id.clear();
}

bool StandaloneWorldExtension::cancel_pending_attempt(std::string_view owner_mod_id) {
    std::lock_guard lock(mutex_);
    if (!attempt_ || attempt_->root != kInvalidNodeHandle ||
        maps_.at(attempt_->map_id).owner_mod_id != owner_mod_id) return false;
    clear_attempt_locked();
    return true;
}

void StandaloneWorldExtension::on_gameplay_enter(uint64_t root, std::string_view song_id, int32_t difficulty) {
    if (root == kInvalidNodeHandle) return;
    std::lock_guard lock(mutex_);
    if (!attempt_ || attempt_->root == root) return;
    if (attempt_->root != kInvalidNodeHandle || attempt_->song_id != song_id ||
        attempt_->difficulty != difficulty || sandbox_mode() != ARK_SANDBOX_OFFLINE) {
        clear_attempt_locked();
        return;
    }
    attempt_->root = root;
    if (gameplay_ && gameplay_->latch_chart_not_saved) {
        (void)gameplay_->latch_chart_not_saved("offline_world_mode");
    }
}

void StandaloneWorldExtension::on_gameplay_exit(uint64_t root, const PlayResultInfo* result) {
    uint64_t attempt_id = 0;
    WorldStepFormulaContext formula;
    WorldMapProgress progress;
    {
        std::lock_guard lock(mutex_);
        if (!attempt_ || attempt_->root != root || attempt_->settling || root == kInvalidNodeHandle) return;
        if (!result || result->song_id != attempt_->song_id || result->difficulty != attempt_->difficulty ||
            sandbox_mode() != ARK_SANDBOX_OFFLINE) {
            clear_attempt_locked();
            return;
        }
        attempt_->settling = true;
        attempt_id = attempt_->id;
        const auto& map = maps_.at(attempt_->map_id);
        progress = load_progress_locked(map);
        formula.map_id = map.id;
        formula.step_index = progress.current_step_index;
        formula.song_id = result->song_id;
        formula.difficulty = result->difficulty;
        formula.score = result->score;
        formula.cleared = result->cleared;
    }
    const float delta = compute_step_progress(formula);
    WorldAttemptOutcome outcome;
    {
        std::lock_guard lock(mutex_);
        if (!attempt_ || attempt_->id != attempt_id || sandbox_mode() != ARK_SANDBOX_OFFLINE) return;
        const auto& map = maps_.at(attempt_->map_id);
        const auto count = static_cast<int32_t>(map.steps.size());
        outcome.map_id = map.id;
        outcome.from_step = progress.current_step_index;
        float remaining = progress.step_progress + delta;
        while (progress.current_step_index < count) {
            const auto& step = map.steps[static_cast<size_t>(progress.current_step_index)];
            if (remaining < step.required_steps) break;
            remaining -= step.required_steps;
            if (step.reward &&
                std::find(progress.claimed_reward_ids.begin(), progress.claimed_reward_ids.end(), step.reward->id) ==
                    progress.claimed_reward_ids.end()) {
                progress.claimed_reward_ids.push_back(step.reward->id);
                outcome.newly_claimed_rewards.push_back(*step.reward);
            }
            ++progress.current_step_index;
        }
        const bool finished_lap = progress.current_step_index == count;
        progress.completed = finished_lap && !map.repeatable;
        if (finished_lap && map.repeatable) progress.current_step_index = 0;
        progress.step_progress = finished_lap ? 0.0f : remaining;
        outcome.progress_added = finished_lap ? std::max(0.0f, delta - remaining) : delta;
        progress.total_steps_climbed += outcome.progress_added;
        outcome.ok = save_progress_locked(progress);
        outcome.to_step = outcome.ok ? progress.current_step_index : outcome.from_step;
        outcome.map_completed = outcome.ok && progress.completed;
        if (!outcome.ok) {
            outcome.progress_added = 0.0f;
            outcome.newly_claimed_rewards.clear();
            outcome.error = "failed to save world progress";
        } else {
            if (view_.map_id == map.id) {
                view_.selected_step_index = progress.current_step_index;
            }
            pending_anim_outcome_ = outcome;
        }
        clear_attempt_locked();
    }
    if (services_ && services_->hooks_dispatch_observers) {
        (void)services_->hooks_dispatch_observers("ark:world.attempt_result", "world_attempt_result", &outcome);
    }
}

void StandaloneWorldExtension::teardown_presentation_handles(
    std::vector<uint64_t> nodes,
    std::vector<uint64_t> tweens,
    std::vector<std::pair<uint64_t, bool>> restore_native) {
    if (ui_tree_ && ui_tree_->cancel_tween) {
        for (const auto tw : tweens) {
            if (tw != kInvalidTweenHandle) (void)ui_tree_->cancel_tween(tw);
        }
    }
    if (ui_tree_) {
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
}

Vec2f StandaloneWorldExtension::tile_center_for_step_locked(int32_t step_index) const noexcept {
    const int32_t max_vis = std::max<int32_t>(1, presentation_.visible_tile_count);
    const int32_t rel = std::clamp(step_index - presentation_.window_start_step, 0, max_vis - 1);
    const float x = presentation_opts_.origin_x +
                    static_cast<float>(rel) * (presentation_opts_.tile_width + presentation_opts_.tile_spacing) +
                    presentation_opts_.tile_width * 0.5f;
    const float y = presentation_opts_.origin_y + presentation_opts_.tile_height * 0.5f;
    return {x, y};
}

bool StandaloneWorldExtension::set_native_map_hidden(bool hidden) {
    if (!ui_tree_ || !ui_tree_->set_handle_visible || !ui_tree_->is_handle_valid) return false;
    uint64_t root = kInvalidNodeHandle;
    std::unordered_set<uint64_t> managed;
    std::vector<std::pair<uint64_t, bool>> to_restore;
    {
        std::lock_guard lock(mutex_);
        if (!view_.active || active_root_ == kInvalidNodeHandle) return false;
        root = active_root_;
        managed.insert(overlay_nodes_.begin(), overlay_nodes_.end());
        if (!hidden) {
            to_restore.swap(hidden_native_children_);
            presentation_.native_map_hidden = false;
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
        if (ui_tree_->is_handle_visible) {
            (void)ui_tree_->is_handle_visible(child, &was_vis);
        }
        newly_hidden.emplace_back(child, was_vis);
        (void)ui_tree_->set_handle_visible(child, false);
    }
    std::lock_guard lock(mutex_);
    if (hidden_native_children_.empty()) {
        hidden_native_children_ = std::move(newly_hidden);
    }
    presentation_.native_map_hidden = true;
    return true;
}

void StandaloneWorldExtension::clear_map_overlay() {
    std::vector<uint64_t> nodes;
    std::vector<uint64_t> tweens;
    std::vector<std::pair<uint64_t, bool>> restore_native;
    {
        std::lock_guard lock(mutex_);
        nodes.swap(overlay_nodes_);
        tweens.swap(active_tweens_);
        restore_native.swap(hidden_native_children_);
        presentation_ = {};
        presentation_owner_mod_.clear();
    }
    teardown_presentation_handles(std::move(nodes), std::move(tweens), std::move(restore_native));
}

bool StandaloneWorldExtension::render_map_overlay(std::string_view owner_mod_id,
                                                  const WorldPresentationOptions& opts,
                                                  std::string* out_error) {
    if (!ui_tree_ || !ui_tree_->create_draw_node || !ui_tree_->draw_solid_rect ||
        !ui_tree_->draw_rect || !ui_tree_->draw_line || !ui_tree_->create_label ||
        !ui_tree_->set_handle_position) {
        return fail(out_error, "World presentation requires CocosBridge");
    }
    if (owner_mod_id.empty()) return fail(out_error, "owner_mod_id required");

    uint64_t scene_root = kInvalidNodeHandle;
    WorldMapSpec map_copy;
    WorldMapProgress progress_copy;
    std::optional<WorldAttemptOutcome> pending_anim;
    {
        std::lock_guard lock(mutex_);
        if (!view_.active || active_root_ == kInvalidNodeHandle) {
            return fail(out_error, "WorldMap scene is not active");
        }
        scene_root = active_root_;
        const std::string target_map_id = opts.map_id.empty() ? view_.map_id : opts.map_id;
        const auto it = maps_.find(target_map_id);
        if (it == maps_.end()) {
            return fail(out_error, "unknown or unselected custom world map");
        }
        map_copy = it->second;
        progress_copy = load_progress_locked(map_copy);
        if (pending_anim_outcome_ && pending_anim_outcome_->map_id == map_copy.id) {
            pending_anim = *pending_anim_outcome_;
            pending_anim_outcome_.reset();
        }
    }

    clear_map_overlay();

    WorldPresentationOptions clean = opts;
    clean.map_id = map_copy.id;
    clean.tile_width = std::clamp(std::isfinite(clean.tile_width) ? clean.tile_width : 132.0f, 48.0f, 320.0f);
    clean.tile_height = std::clamp(std::isfinite(clean.tile_height) ? clean.tile_height : 84.0f, 40.0f, 220.0f);
    clean.tile_spacing = std::clamp(std::isfinite(clean.tile_spacing) ? clean.tile_spacing : 18.0f, 4.0f, 80.0f);
    clean.max_visible_tiles = std::clamp(clean.max_visible_tiles, 1, 16);

    const int32_t total_steps = static_cast<int32_t>(map_copy.steps.size());
    const int32_t clamped_cur = std::clamp(progress_copy.current_step_index, 0, std::max<int32_t>(0, total_steps - 1));
    const int32_t visible_cnt = std::min<int32_t>(total_steps, clean.max_visible_tiles);
    int32_t win_start = std::max<int32_t>(0, clamped_cur - visible_cnt / 2);
    if (win_start + visible_cnt > total_steps) {
        win_start = std::max<int32_t>(0, total_steps - visible_cnt);
    }

    const std::string owner_str(owner_mod_id);
    const uint64_t canvas = ui_tree_->create_draw_node(owner_str.c_str(), scene_root, clean.z_order);
    if (canvas == kInvalidNodeHandle) {
        return fail(out_error, "failed to create World Map overlay DrawNode");
    }

    std::vector<uint64_t> created_nodes;
    created_nodes.push_back(canvas);

    const float strip_w = static_cast<float>(visible_cnt) * clean.tile_width +
                          static_cast<float>(std::max<int32_t>(0, visible_cnt - 1)) * clean.tile_spacing;
    const float pad = 22.0f;
    const float panel_x = clean.origin_x - pad;
    const float panel_y = clean.origin_y - 36.0f;
    const float panel_w = strip_w + pad * 2.0f;
    const float panel_h = clean.tile_height + 92.0f;

    (void)ui_tree_->draw_solid_rect(canvas, panel_x, panel_y, panel_w, panel_h, 14, 18, 34, 215);
    (void)ui_tree_->draw_rect(canvas, panel_x, panel_y, panel_w, panel_h, 2.0f, 110, 210, 255, 195);

    {
        std::ostringstream hdr;
        hdr << (map_copy.title.empty() ? map_copy.id : map_copy.title)
            << "  [" << (progress_copy.completed ? total_steps : clamped_cur + 1)
            << "/" << total_steps << "]";
        const std::string hdr_str = hdr.str();
        const auto title_lbl = ui_tree_->create_label(owner_str.c_str(), canvas, hdr_str.c_str(), 0.72f, 2);
        if (title_lbl != kInvalidNodeHandle) {
            (void)ui_tree_->set_handle_position(title_lbl, clean.origin_x + strip_w * 0.5f,
                                                clean.origin_y + clean.tile_height + 30.0f);
            created_nodes.push_back(title_lbl);
        }
    }

    const std::unordered_set<std::string> claimed_set(progress_copy.claimed_reward_ids.begin(),
                                                      progress_copy.claimed_reward_ids.end());

    for (int32_t rel = 0; rel < visible_cnt; ++rel) {
        const int32_t step_idx = win_start + rel;
        const auto& step = map_copy.steps[static_cast<size_t>(step_idx)];
        const float tx = clean.origin_x + static_cast<float>(rel) * (clean.tile_width + clean.tile_spacing);
        const float ty = clean.origin_y;

        if (rel > 0) {
            const float prev_right = tx - clean.tile_spacing;
            const float mid_y = ty + clean.tile_height * 0.5f;
            const bool link_done = progress_copy.completed || step_idx <= progress_copy.current_step_index;
            (void)ui_tree_->draw_line(canvas, prev_right, mid_y, tx, mid_y, 3.0f,
                                      link_done ? 90 : 85, link_done ? 235 : 95,
                                      link_done ? 220 : 125, link_done ? 230 : 175);
        }

        const bool is_done = progress_copy.completed || step_idx < progress_copy.current_step_index;
        const bool is_cur = !progress_copy.completed && step_idx == progress_copy.current_step_index;
        const uint8_t fr = is_done ? 28 : (is_cur ? 44 : 24);
        const uint8_t fg = is_done ? 74 : (is_cur ? 62 : 28);
        const uint8_t fb = is_done ? 88 : (is_cur ? 110 : 46);
        const uint8_t fa = is_done ? 220 : (is_cur ? 235 : 210);
        const uint8_t br = is_cur ? 255 : (is_done ? 90 : 100);
        const uint8_t bg = is_cur ? 220 : (is_done ? 235 : 115);
        const uint8_t bb = is_cur ? 95 : (is_done ? 220 : 150);
        const uint8_t ba = is_cur ? 255 : (is_done ? 230 : 180);

        (void)ui_tree_->draw_solid_rect(canvas, tx, ty, clean.tile_width, clean.tile_height, fr, fg, fb, fa);
        (void)ui_tree_->draw_rect(canvas, tx, ty, clean.tile_width, clean.tile_height,
                                  is_cur ? 3.0f : 1.5f, br, bg, bb, ba);

        const float ratio = is_done ? 1.0f
                          : (is_cur ? std::clamp(progress_copy.step_progress / step.required_steps, 0.0f, 1.0f) : 0.0f);
        if (ratio > 0.001f) {
            (void)ui_tree_->draw_solid_rect(canvas, tx + 6.0f, ty + 6.0f, (clean.tile_width - 12.0f) * ratio, 8.0f,
                                            is_done ? 90 : 255, is_done ? 240 : 215,
                                            is_done ? 210 : 85, is_done ? 230 : 240);
        }

        if (step.reward) {
            const bool claimed = claimed_set.contains(step.reward->id);
            (void)ui_tree_->draw_solid_rect(canvas, tx + clean.tile_width - 16.0f, ty + clean.tile_height - 16.0f,
                                            10.0f, 10.0f,
                                            claimed ? 110 : 255, claimed ? 245 : 185,
                                            claimed ? 165 : 65, claimed ? 240 : 255);
            const std::string& rlabel = step.reward->label.empty() ? step.reward->id : step.reward->label;
            const auto r_lbl = ui_tree_->create_label(owner_str.c_str(), canvas, rlabel.c_str(), 0.45f, 2);
            if (r_lbl != kInvalidNodeHandle) {
                (void)ui_tree_->set_handle_position(r_lbl, tx + clean.tile_width * 0.5f, ty - 14.0f);
                created_nodes.push_back(r_lbl);
            }
        }

        std::ostringstream sl;
        sl << "#" << (step_idx + 1) << " (" << static_cast<int32_t>(std::ceil(step.required_steps)) << ")";
        if (step.restrict_difficulty >= 0) {
            sl << " " << diff_short_label(step.restrict_difficulty);
        }
        const std::string sl_str = sl.str();
        const auto step_lbl = ui_tree_->create_label(owner_str.c_str(), canvas, sl_str.c_str(), 0.52f, 2);
        if (step_lbl != kInvalidNodeHandle) {
            (void)ui_tree_->set_handle_position(step_lbl, tx + clean.tile_width * 0.5f, ty + clean.tile_height * 0.62f);
            created_nodes.push_back(step_lbl);
        }
    }

    const uint64_t marker = ui_tree_->create_draw_node(owner_str.c_str(), canvas, 4);
    if (marker != kInvalidNodeHandle) {
        (void)ui_tree_->draw_solid_rect(marker, -10.0f, -10.0f, 20.0f, 20.0f, 255, 240, 120, 245);
        (void)ui_tree_->draw_rect(marker, -12.0f, -12.0f, 24.0f, 24.0f, 2.0f, 255, 255, 255, 255);
        created_nodes.push_back(marker);
    }

    {
        std::lock_guard lock(mutex_);
        presentation_opts_ = clean;
        presentation_owner_mod_ = owner_str;
        overlay_nodes_ = std::move(created_nodes);
        presentation_.active = true;
        presentation_.rendered_map_id = map_copy.id;
        presentation_.window_start_step = win_start;
        presentation_.visible_tile_count = visible_cnt;
        presentation_.marker_step_index = clamped_cur;
        presentation_.animating = false;
        presentation_.root_node = canvas;
        presentation_.marker_node = marker;
        if (marker != kInvalidNodeHandle) {
            const Vec2f pos = tile_center_for_step_locked(clamped_cur);
            (void)ui_tree_->set_handle_position(marker, pos.x, pos.y);
        }
    }

    if (clean.hide_native_map) {
        (void)set_native_map_hidden(true);
    }

    if (pending_anim && (pending_anim->from_step != pending_anim->to_step ||
                         !pending_anim->newly_claimed_rewards.empty())) {
        (void)play_step_animation(pending_anim->from_step, pending_anim->to_step, 0.70f,
                                  !pending_anim->newly_claimed_rewards.empty());
    }

    if (services_ && services_->hooks_dispatch_observers) {
        WorldPresentationState st = presentation_state();
        (void)services_->hooks_dispatch_observers(kPresentationPoint, "world_map_presentation", &st);
    }
    return true;
}

bool StandaloneWorldExtension::play_step_animation(int32_t from_step,
                                                   int32_t to_step,
                                                   float duration_sec,
                                                   bool reward_pulse) {
    if (!ui_tree_ || !ui_tree_->start_tween || !ui_tree_->cancel_tween ||
        !ui_tree_->is_handle_valid || !ui_tree_->set_handle_position) {
        return false;
    }
    uint64_t marker = kInvalidNodeHandle;
    Vec2f from_pos{};
    Vec2f to_pos{};
    std::vector<uint64_t> old_tweens;
    {
        std::lock_guard lock(mutex_);
        if (!presentation_.active || presentation_.marker_node == kInvalidNodeHandle) return false;
        marker = presentation_.marker_node;
        from_pos = tile_center_for_step_locked(from_step);
        to_pos = tile_center_for_step_locked(to_step);
        presentation_.marker_step_index = to_step;
        presentation_.animating = true;
        old_tweens.swap(active_tweens_);
    }

    for (const auto tw : old_tweens) {
        if (tw != kInvalidTweenHandle) (void)ui_tree_->cancel_tween(tw);
    }
    if (!ui_tree_->is_handle_valid(marker)) return false;

    const float dur = std::clamp(std::isfinite(duration_sec) ? duration_sec : 0.65f, 0.05f, 5.0f);
    (void)ui_tree_->set_handle_position(marker, from_pos.x, from_pos.y);

    ArkTweenHandleSpec move_spec{};
    move_spec.node_handle = marker;
    move_spec.prop = kTweenPropPosition;
    move_spec.ease = kEaseOutCubic;
    move_spec.from_x = from_pos.x;
    move_spec.from_y = from_pos.y;
    move_spec.to_x = to_pos.x;
    move_spec.to_y = to_pos.y;
    move_spec.duration_sec = dur;
    move_spec.repeat_count = 1;
    move_spec.has_from = 1;
    move_spec.on_complete = &StandaloneWorldExtension::on_marker_tween_complete_cb;
    move_spec.user_data = g_ext.callback_token();
    const uint64_t move_tw = ui_tree_->start_tween(&move_spec);

    uint64_t pulse_tw = kInvalidTweenHandle;
    if (reward_pulse) {
        ArkTweenHandleSpec pulse_spec{};
        pulse_spec.node_handle = marker;
        pulse_spec.prop = kTweenPropScale;
        pulse_spec.ease = kEaseOutBack;
        pulse_spec.from_x = 1.0f;
        pulse_spec.from_y = 1.0f;
        pulse_spec.to_x = 1.45f;
        pulse_spec.to_y = 1.45f;
        pulse_spec.duration_sec = 0.25f;
        pulse_spec.delay_sec = dur * 0.7f;
        pulse_spec.repeat_count = 1;
        pulse_spec.ping_pong = 1;
        pulse_spec.has_from = 1;
        pulse_tw = ui_tree_->start_tween(&pulse_spec);
    }

    std::lock_guard lock(mutex_);
    if (move_tw != kInvalidTweenHandle) active_tweens_.push_back(move_tw);
    if (pulse_tw != kInvalidTweenHandle) active_tweens_.push_back(pulse_tw);
    return move_tw != kInvalidTweenHandle;
}

WorldPresentationState StandaloneWorldExtension::presentation_state() const {
    std::lock_guard lock(mutex_);
    return presentation_;
}

} // namespace ark_world_ext

ARK_SDK_PLUGIN_EXPORT uint32_t ark_mod_min_api_version(void) {
    return ARK_API_MAKE_VERSION(2u, 0u);
}

ARK_SDK_PLUGIN_EXPORT bool ark_mod_init(const ArkModContext* ctx,
                                        const ArkHostAPI* host,
                                        const ArkModMetadata** out_meta) {
    if (!ctx || !host || !out_meta ||
        !ARK_API_HAS_FIELD(host, ArkHostAPI, import_mod_api) ||
        !host->import_mod_api) {
        return false;
    }

    auto inst = std::make_unique<ark_world_ext::StandaloneWorldExtension>();
    ark_world_ext::g_ext.publish(inst.get());
    if (!inst->init(ctx, host)) {
        ark_world_ext::g_ext.close_and_wait();
        return false;
    }
    ark_world_ext::g_owned_ext = std::move(inst);
    *out_meta = &ark_world_ext::kMetadata;
    return true;
}

ARK_SDK_PLUGIN_EXPORT void ark_mod_shutdown(void) {
    auto inst = std::move(ark_world_ext::g_owned_ext);
    ark_world_ext::g_ext.close_and_wait();
    if (inst) {
        inst->shutdown();
    }
}
