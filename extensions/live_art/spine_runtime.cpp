/**
 * Standalone Live-Art Extension — Arcaea 7.3.1 Built-in Spine 4.2.43 Runtime Backend.
 *
 * Uses zero inline hooks (100% W^X safe direct calls via verified BindingProfile symbols):
 *   - spine::SkeletonAnimation::createWithJsonFile(const std::string&, const std::string&, float)
 *   - spine::SkeletonAnimation::setAnimation(int, const std::string&, bool)
 *   - spine::SkeletonAnimation::addAnimation(int, const std::string&, bool, float)
 *   - spine::SkeletonRenderer::setSkin(const std::string&)
 *   - spine::SkeletonRenderer::setTwoColorTint(bool)
 *
 * Note: Arcaea 7.3.1 links SkeletonJson (.json + .atlas + .png) only; .skel binary files are
 * explicitly validated and rejected with an actionable diagnostic message.
 */

#include "live_art_engine.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace ark_live_art_ext {
namespace {

using SpineCreateJsonFn = void* (*)(const void*, const void*, float);
using SpineSetAnimationFn = void* (*)(void*, int32_t, const void*, bool);
using SpineAddAnimationFn = void* (*)(void*, int32_t, const void*, bool, float);
using SpineSetSkinFn = bool (*)(void*, const void*);
using SpineSetTwoColorTintFn = void (*)(void*, bool);
using SpineSetTimeScaleFn = void (*)(void*, float);

bool ends_with_ci(std::string_view s, std::string_view suffix) noexcept {
    if (s.size() < suffix.size()) return false;
    const size_t off = s.size() - suffix.size();
    for (size_t i = 0; i < suffix.size(); ++i) {
        char a = s[off + i];
        char b = suffix[i];
        if (a >= 'A' && a <= 'Z') a = static_cast<char>(a - 'A' + 'a');
        if (b >= 'A' && b <= 'Z') b = static_cast<char>(b - 'A' + 'a');
        if (a != b) return false;
    }
    return true;
}

LiveArtSpec spec_from_c_spine(const ArkLiveArtSpineSpec& c) {
    LiveArtSpec spec{};
    spec.backend = LiveArtBackendKind::Spine;
    spec.x = std::isfinite(c.x) ? c.x : 0.0f;
    spec.y = std::isfinite(c.y) ? c.y : 0.0f;
    spec.scale_x = (std::isfinite(c.scale_x) && c.scale_x != 0.0f) ? c.scale_x : 1.0f;
    spec.scale_y = (std::isfinite(c.scale_y) && c.scale_y != 0.0f) ? c.scale_y : 1.0f;
    spec.rotation = std::isfinite(c.rotation) ? c.rotation : 0.0f;
    spec.z_order = c.z_order;
    spec.spine_scale = (std::isfinite(c.spine_scale) && c.spine_scale > 0.005f) ? c.spine_scale : 0.25f;
    spec.spine_two_color_tint = c.two_color_tint != 0;
    spec.spine_loop_initial = c.loop_initial != 0;
    if (c.skeleton_json_path) spec.model_path = c.skeleton_json_path;
    if (c.atlas_path) spec.spine_atlas_path = c.atlas_path;
    if (c.initial_animation && c.initial_animation[0]) {
        spec.spine_initial_animation = c.initial_animation;
        spec.spine_idle_animation = c.initial_animation;
    }
    if (c.initial_skin) spec.spine_skin = c.initial_skin;
    return spec;
}

} // namespace

void* StandaloneLiveArtExtension::create_spine_raw(std::string_view skeleton_json_vfs_path,
                                                   std::string_view atlas_vfs_path,
                                                   float spine_scale) const {
    if (skeleton_json_vfs_path.empty() || atlas_vfs_path.empty()) return nullptr;
    if (ends_with_ci(skeleton_json_vfs_path, ".skel")) {
        log(ARK_LOG_WARN,
            "Spine .skel binary files are not supported by Arcaea 7.3.1 (only SkeletonJson .json + .atlas is linked): " +
                std::string(skeleton_json_vfs_path));
        return nullptr;
    }
    if (!spine_create_json_addr_ || !services_ || !services_->init_game_std_string || !services_->destroy_game_std_string) {
        return nullptr;
    }

    const float eff_scale = (std::isfinite(spine_scale) && spine_scale > 0.005f && spine_scale <= 10.0f)
                                ? spine_scale
                                : 0.25f;
    alignas(8) uint8_t gs_json[24]{};
    alignas(8) uint8_t gs_atlas[24]{};
    if (!services_->init_game_std_string(gs_json, skeleton_json_vfs_path.data(), skeleton_json_vfs_path.size())) {
        return nullptr;
    }
    if (!services_->init_game_std_string(gs_atlas, atlas_vfs_path.data(), atlas_vfs_path.size())) {
        (void)services_->destroy_game_std_string(gs_json);
        return nullptr;
    }
    void* node = reinterpret_cast<SpineCreateJsonFn>(spine_create_json_addr_)(gs_json, gs_atlas, eff_scale);
    (void)services_->destroy_game_std_string(gs_atlas);
    (void)services_->destroy_game_std_string(gs_json);
    return node;
}

uint64_t StandaloneLiveArtExtension::spawn_spine(std::string_view mod_id,
                                                 uint64_t parent,
                                                 const ArkLiveArtSpineSpec& c_spec) {
    if (c_spec.struct_size != 0 && c_spec.struct_size < sizeof(ArkLiveArtSpineSpec)) return 0;
    if (!c_spec.skeleton_json_path || !c_spec.skeleton_json_path[0] ||
        !c_spec.atlas_path || !c_spec.atlas_path[0]) {
        return 0;
    }
    return spawn(mod_id, parent, spec_from_c_spine(c_spec));
}

uint64_t StandaloneLiveArtExtension::bind_partner_spine(std::string_view mod_id,
                                                        int32_t partner_id,
                                                        bool hide_static_art,
                                                        const ArkLiveArtSpineSpec& c_spec) {
    if (c_spec.struct_size != 0 && c_spec.struct_size < sizeof(ArkLiveArtSpineSpec)) return 0;
    if (!c_spec.skeleton_json_path || !c_spec.skeleton_json_path[0] ||
        !c_spec.atlas_path || !c_spec.atlas_path[0]) {
        return 0;
    }
    return bind_background_character(mod_id, partner_id, hide_static_art, spec_from_c_spine(c_spec));
}

void StandaloneLiveArtExtension::apply_spine_time_scale_locked(const LiveArtInstance& inst) const {
    if (inst.spec.backend != LiveArtBackendKind::Spine || !inst.spine_raw || !spine_set_time_scale_addr_) {
        return;
    }
    if (inst.spine_handle == kInvalidNodeHandle || !ui_tree_ || !ui_tree_->is_handle_valid ||
        !ui_tree_->is_handle_valid(inst.spine_handle)) {
        return;
    }
    const float effective_scale = inst.spec.paused ? 0.0f : std::clamp(inst.spec.speed, 0.0f, 10.0f);
    reinterpret_cast<SpineSetTimeScaleFn>(spine_set_time_scale_addr_)(inst.spine_raw, effective_scale);
}

bool StandaloneLiveArtExtension::spine_set_animation(uint64_t art_handle,
                                                     int32_t track_index,
                                                     std::string_view anim_name,
                                                     bool loop) {
    if (art_handle == 0 || track_index < 0 || anim_name.empty() || !spine_set_anim_addr_ ||
        !services_ || !services_->init_game_std_string || !services_->destroy_game_std_string) {
        return false;
    }
    void* spine_raw = nullptr;
    uint64_t spine_h = kInvalidNodeHandle;
    {
        std::lock_guard lock(mutex_);
        for (const auto& inst : instances_) {
            if (inst.handle == art_handle && inst.spec.backend == LiveArtBackendKind::Spine) {
                spine_raw = inst.spine_raw;
                spine_h = inst.spine_handle;
                break;
            }
        }
    }
    if (!spine_raw || spine_h == kInvalidNodeHandle ||
        !ui_tree_ || !ui_tree_->is_handle_valid || !ui_tree_->is_handle_valid(spine_h)) {
        return false;
    }
    alignas(8) uint8_t gs_anim[24]{};
    if (!services_->init_game_std_string(gs_anim, anim_name.data(), anim_name.size())) return false;
    void* entry = reinterpret_cast<SpineSetAnimationFn>(spine_set_anim_addr_)(spine_raw, track_index, gs_anim, loop);
    (void)services_->destroy_game_std_string(gs_anim);
    return entry != nullptr;
}

bool StandaloneLiveArtExtension::spine_add_animation(uint64_t art_handle,
                                                     int32_t track_index,
                                                     std::string_view anim_name,
                                                     bool loop,
                                                     float delay_sec) {
    if (art_handle == 0 || track_index < 0 || anim_name.empty() || !spine_add_anim_addr_ ||
        !services_ || !services_->init_game_std_string || !services_->destroy_game_std_string) {
        return false;
    }
    void* spine_raw = nullptr;
    uint64_t spine_h = kInvalidNodeHandle;
    {
        std::lock_guard lock(mutex_);
        for (const auto& inst : instances_) {
            if (inst.handle == art_handle && inst.spec.backend == LiveArtBackendKind::Spine) {
                spine_raw = inst.spine_raw;
                spine_h = inst.spine_handle;
                break;
            }
        }
    }
    if (!spine_raw || spine_h == kInvalidNodeHandle ||
        !ui_tree_ || !ui_tree_->is_handle_valid || !ui_tree_->is_handle_valid(spine_h)) {
        return false;
    }
    alignas(8) uint8_t gs_anim[24]{};
    if (!services_->init_game_std_string(gs_anim, anim_name.data(), anim_name.size())) return false;
    const float delay = std::isfinite(delay_sec) ? delay_sec : 0.0f;
    void* entry = reinterpret_cast<SpineAddAnimationFn>(spine_add_anim_addr_)(spine_raw, track_index, gs_anim, loop, delay);
    (void)services_->destroy_game_std_string(gs_anim);
    return entry != nullptr;
}

bool StandaloneLiveArtExtension::spine_set_skin(uint64_t art_handle, std::string_view skin_name) {
    if (art_handle == 0 || skin_name.empty() || !spine_set_skin_addr_ ||
        !services_ || !services_->init_game_std_string || !services_->destroy_game_std_string) {
        return false;
    }
    void* spine_raw = nullptr;
    uint64_t spine_h = kInvalidNodeHandle;
    {
        std::lock_guard lock(mutex_);
        for (const auto& inst : instances_) {
            if (inst.handle == art_handle && inst.spec.backend == LiveArtBackendKind::Spine) {
                spine_raw = inst.spine_raw;
                spine_h = inst.spine_handle;
                break;
            }
        }
    }
    if (!spine_raw || spine_h == kInvalidNodeHandle ||
        !ui_tree_ || !ui_tree_->is_handle_valid || !ui_tree_->is_handle_valid(spine_h)) {
        return false;
    }
    alignas(8) uint8_t gs_skin[24]{};
    if (!services_->init_game_std_string(gs_skin, skin_name.data(), skin_name.size())) return false;
    const bool ok = reinterpret_cast<SpineSetSkinFn>(spine_set_skin_addr_)(spine_raw, gs_skin);
    (void)services_->destroy_game_std_string(gs_skin);
    return ok;
}

bool StandaloneLiveArtExtension::spine_set_two_color_tint(uint64_t art_handle, bool enabled) {
    if (art_handle == 0 || !spine_set_two_color_addr_) return false;
    void* spine_raw = nullptr;
    uint64_t spine_h = kInvalidNodeHandle;
    {
        std::lock_guard lock(mutex_);
        for (const auto& inst : instances_) {
            if (inst.handle == art_handle && inst.spec.backend == LiveArtBackendKind::Spine) {
                spine_raw = inst.spine_raw;
                spine_h = inst.spine_handle;
                break;
            }
        }
    }
    if (!spine_raw || spine_h == kInvalidNodeHandle ||
        !ui_tree_ || !ui_tree_->is_handle_valid || !ui_tree_->is_handle_valid(spine_h)) {
        return false;
    }
    reinterpret_cast<SpineSetTwoColorTintFn>(spine_set_two_color_addr_)(spine_raw, enabled);
    return true;
}

uint64_t StandaloneLiveArtExtension::get_partner_instance_handle(int32_t partner_id,
                                                                 std::string_view scene_name) const {
    std::lock_guard lock(mutex_);
    for (auto it = instances_.rbegin(); it != instances_.rend(); ++it) {
        if (it->partner_binding_id == 0) continue;
        if (partner_id >= 0 && it->bound_partner_id != partner_id) continue;
        if (!scene_name.empty() && it->attached_scene_name != scene_name) continue;
        return it->handle;
    }
    return 0;
}

} // namespace ark_live_art_ext
