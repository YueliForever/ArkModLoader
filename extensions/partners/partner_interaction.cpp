#include "partner_interaction.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <random>

namespace ark_partners_ext {
namespace {

constexpr int32_t kMainMenuPartnerSpriteZ = 2147483647; // 0x7fffffff (MainMenuScene::m_partnerSprite)
constexpr int32_t kMainMenuPartnerShadowZ = 2147483646; // 0x7ffffffe (MainMenuScene::m_partnerShadow)

bool is_result_scene(std::string_view name) noexcept {
    return name == "NormalGameResultScene" ||
           name == "WorldGameResultScene" ||
           name == "CourseGameResultScene" ||
           name == "ParallelGameResultScene" ||
           name == "BeyondGameResultScene" ||
           name == "BreachedGameResultScene" ||
           name == "LinkPlayGameResultScene" ||
           name == "ParallelLinkPlayGameResultScene";
}

bool is_interactive_partner_scene(std::string_view name) noexcept {
    return name == "MainMenuScene" ||
           name == "PartnerSelectDialog" ||
           name == "PartnerSelectExpandedViewLayer" ||
           is_result_scene(name);
}

const std::vector<std::string>* find_voice_pool(const StoredPartnerRecord& rec,
                                                std::string_view group) {
    auto lookup = [&](std::string_view key) -> const std::vector<std::string>* {
        auto it = rec.voices.find(std::string(key));
        if (it != rec.voices.end() && !it->second.empty()) return &it->second;
        return nullptr;
    };
    if (const auto* exact = lookup(group)) return exact;
    if (group == "result_pm") {
        if (const auto* fr = lookup("result_fr")) return fr;
        return lookup("result_clear");
    }
    if (group == "result_fr") {
        return lookup("result_clear");
    }
    if (group == "skill_banner") {
        return lookup("game_start");
    }
    if (group.size() > 4 && group.substr(0, 4) == "tap_") {
        return lookup("tap");
    }
    return nullptr;
}

} // namespace

void PartnerInteractionEngine::bind(const ark::sdk::HostClient* sdk,
                                    const ArkUiTreeAPI* ui_tree,
                                    const ArkRuntimeServicesAPI* services,
                                    PartnerStore* store,
                                    InteractCallback on_interact) {
    std::lock_guard lock(mutex_);
    sdk_ = sdk;
    ui_tree_ = ui_tree;
    services_ = services;
    live_art_ = nullptr;
    scene_api_ = nullptr;
    store_ = store;
    on_interact_ = std::move(on_interact);
}

void PartnerInteractionEngine::unbind() {
    (void)end_drag_calibration(false);
    stop_voice();
    clear_spine_bindings();
    std::lock_guard lock(mutex_);
    clear_scene_touch_zones_locked();
    sdk_ = nullptr;
    ui_tree_ = nullptr;
    services_ = nullptr;
    live_art_ = nullptr;
    scene_api_ = nullptr;
    store_ = nullptr;
    on_interact_ = nullptr;
    active_scene_name_.clear();
    active_scene_root_ = 0;
    active_raw_scene_ = nullptr;
    scene_visual_ = {};
    suspended_scenes_.clear();
    restored_official_id_.reset();
    preview_.reset();
    zone_last_trigger_.clear();
    last_voice_index_.clear();
    last_song_select_id_.clear();
    has_last_song_select_voice_ = false;
    game_start_voice_fired_ = false;
    pending_greeting_ = false;
    pending_greeting_elapsed_sec_ = 0.0f;
    pending_greeting_partner_id_.clear();
    pending_greeting_root_ = 0;
    greeting_armed_root_ = 0;
}

const ArkLiveArtAPI* PartnerInteractionEngine::resolve_live_art_locked() {
    if (live_art_) return live_art_;
    if (!sdk_ || !sdk_->bound()) return nullptr;
    live_art_ = sdk_->import_api<ArkLiveArtAPI>(ARK_LIVE_ART_API_MOD_ID,
                                                ARK_LIVE_ART_API_NAME,
                                                0x00010002u);
    return live_art_;
}

const ArkSceneAPI* PartnerInteractionEngine::resolve_scene_api_locked() {
    if (scene_api_) return scene_api_;
    if (!sdk_ || !sdk_->bound()) return nullptr;
    scene_api_ = sdk_->import_api<ArkSceneAPI>(ARK_SCENE_API_MOD_ID,
                                               ARK_SCENE_API_NAME,
                                               ARK_SCENE_API_VERSION);
    return scene_api_;
}

void PartnerInteractionEngine::clear_spine_bindings() {
    std::vector<uint64_t> ids;
    const ArkLiveArtAPI* la = nullptr;
    {
        std::lock_guard lock(mutex_);
        ids.swap(spine_binding_ids_);
        la = resolve_live_art_locked();
    }
    if (la && ARK_API_HAS_FIELD(la, ArkLiveArtAPI, unbind_partner_binding) && la->unbind_partner_binding) {
        for (uint64_t id : ids) {
            (void)la->unbind_partner_binding("ark.partners", id);
        }
    }
}

void PartnerInteractionEngine::sync_spine_bindings() {
    clear_spine_bindings();

    PartnerGlobalToggles toggles{};
    std::vector<StoredPartnerRecord> partners;
    const ArkLiveArtAPI* la = nullptr;
    {
        std::lock_guard lock(mutex_);
        if (!store_ || !store_->is_open()) return;
        toggles = store_->global_toggles();
        if (!toggles.spine_enabled) return;
        la = resolve_live_art_locked();
        if (!la || !ARK_API_HAS_FIELD(la, ArkLiveArtAPI, bind_partner_spine) || !la->bind_partner_spine) {
            return;
        }
        partners = store_->list();
    }

    std::vector<uint64_t> bound_ids;
    for (const auto& rec : partners) {
        if (!rec.dynamic_art.enabled || rec.dynamic_art.backend != "spine") continue;
        if (rec.native_id < kPartnerNativeIdMin) continue;
        if (rec.dynamic_art.spine_model_rel.empty() || rec.dynamic_art.spine_atlas_rel.empty()) continue;

        const std::string nid = std::to_string(rec.native_id);
        const bool use_uncap = rec.awakened &&
                               !rec.dynamic_art.spine_model_uncap_rel.empty() &&
                               !rec.dynamic_art.spine_atlas_uncap_rel.empty();
        const std::string& model_rel = use_uncap ? rec.dynamic_art.spine_model_uncap_rel : rec.dynamic_art.spine_model_rel;
        const std::string& atlas_rel = use_uncap ? rec.dynamic_art.spine_atlas_uncap_rel : rec.dynamic_art.spine_atlas_rel;
        const std::string prefix = std::string("models/char/") + nid + (use_uncap ? "u/" : "/");
        const std::string model_vfs = prefix + std::filesystem::path(model_rel).filename().string();
        const std::string atlas_vfs = prefix + std::filesystem::path(atlas_rel).filename().string();
        const std::string& skin = (rec.awakened && !rec.dynamic_art.spine_skin_uncap.empty())
                                      ? rec.dynamic_art.spine_skin_uncap
                                      : rec.dynamic_art.spine_skin;
        const std::string idle = rec.dynamic_art.anim_idle.empty() ? "idle" : rec.dynamic_art.anim_idle;

        ArkLiveArtSpineSpec sp{};
        sp.struct_size = static_cast<uint32_t>(sizeof(ArkLiveArtSpineSpec));
        // The owning scene supplies its calibrated transform once attached.
        sp.scale_x = sp.scale_y = 1;
        sp.z_order = 5;
        sp.spine_scale = rec.dynamic_art.spine_scale > 0.01f ? rec.dynamic_art.spine_scale : 0.25f;
        sp.two_color_tint = rec.dynamic_art.two_color_tint ? 1u : 0u;
        sp.loop_initial = 1u;
        sp.skeleton_json_path = model_vfs.c_str();
        sp.atlas_path = atlas_vfs.c_str();
        sp.initial_animation = idle.c_str();
        sp.initial_skin = skin.empty() ? nullptr : skin.c_str();

        const uint64_t bid = la->bind_partner_spine("ark.partners", rec.native_id, true, &sp);
        if (bid != 0) bound_ids.push_back(bid);
    }

    std::lock_guard lock(mutex_);
    spine_binding_ids_ = std::move(bound_ids);
}

void PartnerInteractionEngine::clear_scene_touch_zones_locked() {
    if (ui_tree_ && ui_tree_->remove_handle_node) {
        for (auto node : touch_button_ids_) {
            if (ui_tree_->is_handle_valid(node)) (void)ui_tree_->remove_handle_node(node);
        }
    }
    touch_anchor_ = 0;
    touch_button_ids_.clear();
    touch_zone_contexts_.clear();
}

void PartnerInteractionEngine::on_touch_zone_click_cb(void* ud) {
    auto* ctx = static_cast<TouchZoneContext*>(ud);
    if (!ctx || !ctx->engine) return;
    (void)ctx->engine->trigger_interaction(ctx->partner_id, ctx->zone_id, ctx->scene_name);
}

void PartnerInteractionEngine::resolve_scene_visual_targets_locked(bool rescan) {
    if (!ui_tree_ || !active_scene_root_ || !active_raw_scene_ ||
        !ui_tree_->is_handle_valid || !ui_tree_->is_handle_valid(active_scene_root_)) {
        scene_visual_ = {};
        return;
    }
    auto& v = scene_visual_;
    if (v.scene_root != active_scene_root_) {
        v = {};
        v.scene_root = active_scene_root_;
    }
    auto handle_alive = [&](uint64_t h) { return h && ui_tree_->is_handle_valid(h); };
    if (rescan) {
        v.live_art_h = 0;
        const auto* la = resolve_live_art_locked();
        if (v.native_id >= kPartnerNativeIdMin && ARK_API_HAS_FIELD(la, ArkLiveArtAPI, get_instance_art_node) &&
            la->get_instance_art_node && la->get_partner_instance_handle) {
            const auto instance = la->get_partner_instance_handle(v.native_id, active_scene_name_.c_str());
            if (instance) v.live_art_h = la->get_instance_art_node(instance);
        }
    }
    auto inspect_handle = [&](uint64_t h, ArkUiNodeInfo& info) {
        if (!handle_alive(h) || !ui_tree_->raw_node_of || !ui_tree_->inspect_node) return false;
        void* raw = ui_tree_->raw_node_of(h);
        return raw && ui_tree_->inspect_node(raw, &info);
    };
    // Native code can replace a sprite in a still-live scene. Resolve from
    // the current children, and never take a second baseline from a node to
    // which our transform has already been applied.
    if (active_scene_name_ == "MainMenuScene") {
        if ((rescan || !handle_alive(v.main_sp_h)) && ui_tree_->get_handle_children) {
            auto children = [&](uint64_t parent) {
                std::vector<uint64_t> nodes(ui_tree_->get_handle_children(parent, nullptr, 0));
                if (!nodes.empty()) {
                    const size_t got = ui_tree_->get_handle_children(parent, nodes.data(), nodes.size());
                    nodes.resize(std::min(got, nodes.size()));
                }
                return nodes;
            };
            uint64_t main = 0, shadow = 0;
            auto parents = children(active_scene_root_);
            const auto known = std::find(parents.begin(), parents.end(), v.container_h);
            if (known != parents.end()) std::iter_swap(known, parents.begin());
            v.container_h = 0;
            for (auto parent : parents) {
                uint64_t candidate_shadow = 0;
                for (auto child : children(parent)) {
                    ArkUiNodeInfo info{};
                    if (!inspect_handle(child, info) || !std::strstr(info.rtti_class, "Sprite")) continue;
                    if (info.local_z == kMainMenuPartnerSpriteZ) main = child;
                    if (info.local_z == kMainMenuPartnerShadowZ) candidate_shadow = child;
                }
                if (main) {
                    v.container_h = parent;
                    shadow = candidate_shadow;
                    break;
                }
            }
            auto capture = [&](uint64_t target, uint64_t& handle, bool& valid, float& x, float& y,
                               float& sx, float& sy, float& rotation, bool* applied_flag) {
                if (target == handle && valid) return;
                handle = target;
                if (applied_flag) *applied_flag = false;
                ArkUiNodeInfo info{};
                valid = inspect_handle(target, info);
                if (!valid) return;
                x = info.x;
                y = info.y;
                sx = std::abs(info.scale_x) > 1e-3f ? info.scale_x : 1.0f;
                sy = std::abs(info.scale_y) > 1e-3f ? info.scale_y : 1.0f;
                rotation = info.rotation;
            };
            capture(main, v.main_sp_h, v.has_main_base, v.main_x, v.main_y, v.main_sx, v.main_sy, v.main_rot,
                    &v.main_tf_applied);
            capture(shadow, v.shadow_sp_h, v.has_shadow_base, v.shadow_x, v.shadow_y,
                    v.shadow_sx, v.shadow_sy, v.shadow_rot, nullptr);
        }
    }

    // Resolve TopBar partner avatar sprite (real 7.3.1c hierarchy: TopBar -> character_icon_container -> Sprite;
    // keep legacy direct-name fallbacks for tests / alternate layouts).
    if ((rescan || !handle_alive(scene_visual_.top_icon_h)) &&
        ARK_API_HAS_FIELD(ui_tree_, ArkUiTreeAPI, find_child_recursive_handle) &&
        ui_tree_->find_child_recursive_handle) {
        uint64_t found_icon = 0;
        const uint64_t container =
            ui_tree_->find_child_recursive_handle(active_scene_root_, "character_icon_container", 12);
        if (handle_alive(container) && ui_tree_->get_handle_children) {
            const size_t n = ui_tree_->get_handle_children(container, nullptr, 0);
            if (n > 0) {
                std::vector<uint64_t> kids(n);
                const size_t got = ui_tree_->get_handle_children(container, kids.data(), kids.size());
                kids.resize(std::min(got, kids.size()));
                for (auto kid : kids) {
                    ArkUiNodeInfo kinfo{};
                    if (inspect_handle(kid, kinfo) && std::strstr(kinfo.rtti_class, "Sprite")) {
                        found_icon = kid;
                        break;
                    }
                }
            }
        }
        if (!found_icon) {
            for (const char* name : {"partner_icon", "character_icon", "partner_portrait"}) {
                const uint64_t h = ui_tree_->find_child_recursive_handle(active_scene_root_, name, 10);
                if (handle_alive(h)) {
                    found_icon = h;
                    break;
                }
            }
        }
        if (found_icon != scene_visual_.top_icon_h || !scene_visual_.has_icon_base) {
            scene_visual_.has_icon_base = false;
            scene_visual_.top_icon_h = found_icon;
            ArkUiNodeInfo iinfo{};
            if (found_icon && inspect_handle(found_icon, iinfo)) {
                scene_visual_.has_icon_base = true;
                scene_visual_.icon_vis_w = iinfo.width * std::abs(iinfo.scale_x);
                scene_visual_.icon_vis_h = iinfo.height * std::abs(iinfo.scale_y);
                scene_visual_.icon_is_sprite = (std::strstr(iinfo.rtti_class, "Sprite") != nullptr);
            }
        }
    }

    if (active_scene_name_ != "MainMenuScene" && (rescan || !handle_alive(v.bg_char_h))) {
        uint64_t bh = 0;
        bool is_sprite = false;
        if (ui_tree_->find_by_rtti && ui_tree_->wrap_borrowed_node) {
            void* raw_bg = ui_tree_->find_by_rtti(active_raw_scene_, "BackgroundCharacter", 14);
            if (raw_bg) {
                bh = ui_tree_->wrap_borrowed_node(raw_bg, active_raw_scene_);
            }
        }
        // ResultScenes (Results.csb / WorldResult.csb / Results_CourseMode.csb / etc.) and
        // PartnerSelectDialog render the partner portrait on a cocos2d::Sprite child named "character"
        // rather than a BackgroundCharacter node.
        if (!handle_alive(bh) &&
            ARK_API_HAS_FIELD(ui_tree_, ArkUiTreeAPI, find_child_recursive_handle) &&
            ui_tree_->find_child_recursive_handle) {
            const uint64_t ch = ui_tree_->find_child_recursive_handle(active_scene_root_, "character", 12);
            ArkUiNodeInfo cinfo{};
            if (handle_alive(ch) && inspect_handle(ch, cinfo) && std::strstr(cinfo.rtti_class, "Sprite")) {
                bh = ch;
                is_sprite = true;
            }
        }
        if (bh != v.bg_char_h || !v.has_bg_base) {
            v.has_bg_base = false;
            v.bg_tf_applied = false;
            v.bg_is_sprite = is_sprite;
            v.bg_char_h = bh;
            if (handle_alive(bh)) {
                ArkUiNodeInfo binfo{};
                if (inspect_handle(bh, binfo)) {
                    v.has_bg_base = true;
                    v.bg_x = binfo.x;
                    v.bg_y = binfo.y;
                    v.bg_sx = std::abs(binfo.scale_x) > 1e-3f ? binfo.scale_x : 1.0f;
                    v.bg_sy = std::abs(binfo.scale_y) > 1e-3f ? binfo.scale_y : 1.0f;
                    v.bg_rot = binfo.rotation;
                    v.bg_ax = binfo.anchor_x;
                    v.bg_ay = binfo.anchor_y;
                    v.bg_w = binfo.width;
                    v.bg_h = binfo.height;
                    v.bg_is_sprite = is_sprite || (std::strstr(binfo.rtti_class, "Sprite") != nullptr);
                }
            }
        }
    }
}

void PartnerInteractionEngine::apply_static_transform_locked(const PartnerTransform& tf) {
    if (!ui_tree_) return;
    resolve_scene_visual_targets_locked();
    auto alive = [&](uint64_t h) -> bool {
        return h != 0 && ui_tree_->is_handle_valid && ui_tree_->is_handle_valid(h);
    };
    const float sc = std::clamp(std::isfinite(tf.scale) ? tf.scale : 1.0f, 0.1f, 5.0f);
    const float ox = std::isfinite(tf.offset_x) ? tf.offset_x : 0.0f;
    const float oy = std::isfinite(tf.offset_y) ? tf.offset_y : 0.0f;
    const float rot = std::isfinite(tf.rotation) ? tf.rotation : 0.0f;

    if (scene_visual_.has_main_base && alive(scene_visual_.main_sp_h)) {
        if (ui_tree_->set_handle_position) {
            (void)ui_tree_->set_handle_position(scene_visual_.main_sp_h,
                                                scene_visual_.main_x + ox,
                                                scene_visual_.main_y + oy);
        }
        if (ui_tree_->set_handle_scale) {
            (void)ui_tree_->set_handle_scale(scene_visual_.main_sp_h,
                                             scene_visual_.main_sx * sc,
                                             scene_visual_.main_sy * sc);
        }
        if (ui_tree_->set_handle_rotation) {
            (void)ui_tree_->set_handle_rotation(scene_visual_.main_sp_h, scene_visual_.main_rot + rot);
        }
        scene_visual_.main_tf_applied = true;
    }
    if (scene_visual_.has_shadow_base && alive(scene_visual_.shadow_sp_h)) {
        if (ui_tree_->set_handle_position) {
            (void)ui_tree_->set_handle_position(scene_visual_.shadow_sp_h,
                                                scene_visual_.shadow_x + ox,
                                                scene_visual_.shadow_y + oy);
        }
        if (ui_tree_->set_handle_scale) {
            (void)ui_tree_->set_handle_scale(scene_visual_.shadow_sp_h,
                                             scene_visual_.shadow_sx * sc,
                                             scene_visual_.shadow_sy * sc);
        }
        if (ui_tree_->set_handle_rotation) {
            (void)ui_tree_->set_handle_rotation(scene_visual_.shadow_sp_h, scene_visual_.shadow_rot + rot);
        }
    }
    if (scene_visual_.has_bg_base && alive(scene_visual_.bg_char_h)) {
        // Compensate anchor differences relative to MainMenu's (0.0, 1.0) top-left anchor so
        // ResultScenes (anchor 0, 1) and PartnerSelectDialog (anchor 0.5, 1) match MainMenu 1:1.
        float eff_ox = ox;
        float eff_oy = oy;
        if (scene_visual_.bg_is_sprite && scene_visual_.bg_w > 1.0f && scene_visual_.bg_h > 1.0f) {
            eff_ox += scene_visual_.bg_w * std::abs(scene_visual_.bg_sx) * (sc - 1.0f) * (scene_visual_.bg_ax - 0.0f);
            eff_oy += scene_visual_.bg_h * std::abs(scene_visual_.bg_sy) * (sc - 1.0f) * (scene_visual_.bg_ay - 1.0f);
        }
        if (ui_tree_->set_handle_position) {
            (void)ui_tree_->set_handle_position(scene_visual_.bg_char_h,
                                                scene_visual_.bg_x + eff_ox,
                                                scene_visual_.bg_y + eff_oy);
        }
        if (ui_tree_->set_handle_scale) {
            (void)ui_tree_->set_handle_scale(scene_visual_.bg_char_h,
                                             scene_visual_.bg_sx * sc,
                                             scene_visual_.bg_sy * sc);
        }
        if (ui_tree_->set_handle_rotation) {
            (void)ui_tree_->set_handle_rotation(scene_visual_.bg_char_h, scene_visual_.bg_rot + rot);
        }
        scene_visual_.bg_tf_applied = true;
    }
}

void PartnerInteractionEngine::refresh_live_partner_visuals(const StoredPartnerRecord& rec, bool reload_textures) {
    if (rec.native_id < kPartnerNativeIdMin || rec.native_id > kPartnerNativeIdMax) return;
    PartnerTransform tf{};
    std::string scene;
    const ArkUiTreeAPI* ui = nullptr;
    const ark::sdk::HostClient* sdk = nullptr;
    const ArkRuntimeServicesAPI* svcs = nullptr;
    uint64_t main_sp_h = 0;
    uint64_t shadow_sp_h = 0;
    uint64_t bg_sp_h = 0;
    uint64_t top_icon_h = 0;
    bool has_icon_base = false;
    bool icon_is_sprite = false;
    float icon_vis_w = 0.0f;
    float icon_vis_h = 0.0f;
    std::string art_host_path;
    std::string icon_host_path;
    uint64_t bust_seq = 0;
    {
        std::lock_guard lock(mutex_);
        if (!ui_tree_ || active_scene_root_ == 0) return;
        ui = ui_tree_;
        sdk = sdk_;
        svcs = services_;
        scene = active_scene_name_;
        restored_official_id_.reset();
        scene_visual_.scene_root = active_scene_root_;
        scene_visual_.native_id = rec.native_id;
        resolve_scene_visual_targets_locked(true);
        if (store_) tf = store_->get_transform(rec.id, scene);
        if (drag_active_ && drag_partner_id_ == rec.id &&
            (drag_scene_key_ == "default" || drag_scene_key_ == normalize_scene_key(scene))) {
            preview_ = drag_working_tf_;
        }
        if (preview_) tf = *preview_;

        main_sp_h = scene_visual_.main_sp_h;
        shadow_sp_h = scene_visual_.shadow_sp_h;
        bg_sp_h = scene_visual_.bg_is_sprite ? scene_visual_.bg_char_h : 0;
        top_icon_h = scene_visual_.top_icon_h;
        has_icon_base = scene_visual_.has_icon_base;
        icon_is_sprite = scene_visual_.icon_is_sprite;
        icon_vis_w = scene_visual_.icon_vis_w;
        icon_vis_h = scene_visual_.icon_vis_h;
        if (reload_textures && store_) {
            const auto standing_p = store_->resolve_asset_path(rec, rec.standing_art);
            const auto awakened_p = rec.awakened_art.empty()
                                        ? standing_p
                                        : store_->resolve_asset_path(rec, rec.awakened_art);
            const auto primary_p = (rec.awakened && !awakened_p.empty()) ? awakened_p : standing_p;
            const auto icon_p = rec.icon.empty() ? primary_p : store_->resolve_asset_path(rec, rec.icon);
            if (!primary_p.empty()) art_host_path = primary_p.string();
            if (!icon_p.empty()) icon_host_path = icon_p.string();
            bust_seq = tex_bust_seq_++;
        }
        sync_zones_locked(rec);
    }

    if (reload_textures && ui && ui->set_handle_sprite_texture) {
        const std::string nid = std::to_string(rec.native_id);
        const std::string art_vfs = rec.awakened
                                        ? ("char/1080/" + nid + "u.png")
                                        : ("char/1080/" + nid + ".png");
        const std::string icon_vfs = "char/" + nid + "_icon.png";
        auto alive = [&](uint64_t h) -> bool {
            return h != 0 && ui->is_handle_valid && ui->is_handle_valid(h);
        };
        auto apply_textures = [&](const std::string& art_path, const std::string& icon_path) {
            if (!art_path.empty()) {
                if (alive(main_sp_h)) (void)ui->set_handle_sprite_texture(main_sp_h, art_path.c_str());
                if (alive(shadow_sp_h)) (void)ui->set_handle_sprite_texture(shadow_sp_h, art_path.c_str());
                if (alive(bg_sp_h)) (void)ui->set_handle_sprite_texture(bg_sp_h, art_path.c_str());
            }
            if (!icon_path.empty() && alive(top_icon_h)) {
                if (ui->set_handle_sprite_texture(top_icon_h, icon_path.c_str()) &&
                    has_icon_base && icon_is_sprite &&
                    icon_vis_w > 4.0f && icon_vis_h > 4.0f &&
                    ui->raw_node_of && ui->inspect_node && ui->set_handle_scale) {
                    ArkUiNodeInfo new_info{};
                    if (void* raw = ui->raw_node_of(top_icon_h);
                        raw && ui->inspect_node(raw, &new_info) &&
                        new_info.width > 4.0f && new_info.height > 4.0f) {
                        const float sx = icon_vis_w / new_info.width;
                        const float sy = icon_vis_h / new_info.height;
                        (void)ui->set_handle_scale(top_icon_h, sx, sy);
                    }
                }
            }
        };

        // Bust Cocos2d-x TextureCache cleanly without restarting:
        // 1) Mount short-lived VFS aliases -> swap live sprites to aliases so old cached
        //    Texture2D* refcounts drop to 1.
        // 2) Call lifecycle_purge_caches() -> TextureCache::removeUnusedTextures() evicts
        //    the stale canonical keys ("char/150_icon.png", "char/1080/150.png").
        // 3) Swap live sprites back to canonical keys -> fresh PNGs load immediately.
        // 4) Unmount aliases & purge again so zero temporary textures remain in VRAM.
        const bool can_bust = sdk && sdk->bound() && sdk->vfs() &&
                              sdk->vfs()->mount_file_scoped && sdk->vfs()->unmount_scoped &&
                              svcs && ARK_API_HAS_FIELD(svcs, ArkRuntimeServicesAPI, lifecycle_purge_caches) &&
                              svcs->lifecycle_purge_caches &&
                              (!art_host_path.empty() || !icon_host_path.empty());
        if (can_bust) {
            constexpr const char* kBustScope = "partner_tex_bust";
            std::string art_bust;
            std::string icon_bust;
            if (!art_host_path.empty()) {
                art_bust = "char/1080/__ark_bust_" + nid + "_" + std::to_string(bust_seq) + ".png";
                (void)sdk->vfs()->mount_file_scoped(sdk->ctx(), kBustScope, 275, art_bust.c_str(),
                                                    art_host_path.c_str());
            }
            if (!icon_host_path.empty()) {
                icon_bust = "char/__ark_bust_" + nid + "_icon_" + std::to_string(bust_seq) + ".png";
                (void)sdk->vfs()->mount_file_scoped(sdk->ctx(), kBustScope, 275, icon_bust.c_str(),
                                                    icon_host_path.c_str());
            }
            apply_textures(art_bust, icon_bust);
            (void)svcs->lifecycle_purge_caches();
            apply_textures(art_vfs, icon_vfs);
            sdk->vfs()->unmount_scoped(sdk->ctx(), kBustScope);
            (void)svcs->lifecycle_purge_caches();
        } else {
            apply_textures(art_vfs, icon_vfs);
        }
    }
    apply_transform_to_live_node(rec.native_id, scene, tf);
}

uint64_t PartnerInteractionEngine::touch_anchor_locked() const {
    if (scene_visual_.live_art_h && ui_tree_ && ui_tree_->is_handle_valid(scene_visual_.live_art_h))
        return scene_visual_.live_art_h;
    const auto h = scene_visual_.main_sp_h ? scene_visual_.main_sp_h : scene_visual_.bg_char_h;
    return h && ui_tree_ && ui_tree_->is_handle_valid(h) ? h : 0;
}

void PartnerInteractionEngine::sync_zones_locked(const StoredPartnerRecord& rec) {
    if (drag_active_) {
        clear_scene_touch_zones_locked();
        bind_drag_locked();
    } else if (store_ && store_->global_toggles().interaction_enabled && rec.dynamic_art.touch_enabled) {
        register_scene_touch_zones_locked(rec, active_scene_name_, active_scene_root_);
    } else {
        clear_scene_touch_zones_locked();
    }
}

void PartnerInteractionEngine::refresh_scene_if_needed(float dt) {
    // Tick deferred MainMenu greeting voice every frame (independent of 250ms visual poll)
    // so greeting fires cleanly right after the incoming transition shutter / curtain completes.
    std::optional<StoredPartnerRecord> greeting_rec;
    PartnerGlobalToggles greeting_toggles{};
    {
        std::lock_guard lock(mutex_);
        if (pending_greeting_) {
            if (!store_ || !store_->is_open() || drag_active_ ||
                active_scene_name_ != "MainMenuScene" || active_scene_root_ != pending_greeting_root_ ||
                store_->selected_partner_id() != pending_greeting_partner_id_) {
                pending_greeting_ = false;
                pending_greeting_elapsed_sec_ = 0.0f;
                pending_greeting_partner_id_.clear();
                pending_greeting_root_ = 0;
            } else {
                pending_greeting_elapsed_sec_ += std::clamp(dt, 0.0f, 0.1f);
                bool transition_done = true;
                float min_wait_sec = 0.55f;
                if (const auto* sc_api = resolve_scene_api_locked();
                    sc_api && sc_api->get_current_scene && sdk_ && sdk_->ctx()) {
                    ArkSceneSnapshot snap{};
                    snap.struct_size = static_cast<uint32_t>(sizeof(snap));
                    if (sc_api->get_current_scene(sdk_->ctx(), &snap) == ARK_SCENE_OK &&
                        snap.main_root == pending_greeting_root_) {
                        min_wait_sec = 0.45f;
                        transition_done = (snap.transition_state == ARK_SCENE_COMPLETED);
                    }
                }
                const bool ready_to_greet =
                    (pending_greeting_elapsed_sec_ >= min_wait_sec && transition_done) ||
                    pending_greeting_elapsed_sec_ >= 1.8f;
                if (ready_to_greet) {
                    pending_greeting_ = false;
                    pending_greeting_elapsed_sec_ = 0.0f;
                    greeting_rec = store_->get(pending_greeting_partner_id_);
                    greeting_toggles = store_->global_toggles();
                    pending_greeting_partner_id_.clear();
                    pending_greeting_root_ = 0;
                }
            }
        }
    }
    if (greeting_rec) {
        if (greeting_toggles.spine_enabled && greeting_rec->dynamic_art.enabled &&
            greeting_rec->dynamic_art.backend == "spine") {
            play_spine_one_shot(greeting_rec->native_id, "MainMenuScene",
                                greeting_rec->dynamic_art.anim_greeting,
                                greeting_rec->dynamic_art.anim_idle);
        }
        (void)play_voice_group(greeting_rec->id, "greeting");
    }

    std::optional<StoredPartnerRecord> rec;
    {
        std::lock_guard lock(mutex_);
        if (!store_ || !ui_tree_ || !active_scene_root_ || !active_raw_scene_) return;
        if (fast_guard_sec_ > 0.0f) {
            fast_guard_sec_ = std::max(0.0f, fast_guard_sec_ - dt);
            refresh_delay_ = 0.0f;
        } else {
            refresh_delay_ -= dt;
            if (refresh_delay_ > 0) return;
            refresh_delay_ = 0.25f;
        }
        const auto selected = store_->selected_partner_id();
        if (selected.empty() || !ui_tree_->is_handle_valid(active_scene_root_)) return;
        const auto prev = scene_visual_;
        resolve_scene_visual_targets_locked(true);
        const auto& v = scene_visual_;
        const auto anchor = touch_anchor_locked();
        if (!anchor) {
            clear_scene_touch_zones_locked();
            return;
        }
        // Rebuild only on attachment changes, never on an ordinary animation frame.
        bool changed = prev.main_sp_h != v.main_sp_h || prev.shadow_sp_h != v.shadow_sp_h ||
                       prev.live_art_h != v.live_art_h ||
                       prev.bg_char_h != v.bg_char_h || prev.top_icon_h != v.top_icon_h ||
                       (touch_anchor_ && touch_anchor_ != anchor);
        for (const auto h : touch_button_ids_) changed |= !ui_tree_->is_handle_valid(h);
        if (!changed) {
            if ((!v.has_main_base && !v.has_bg_base) || !ui_tree_->inspect_node) return;
            // Native layout can reset position or zoom without resetting rotation.
            const auto tf = preview_.value_or(store_->get_transform(selected, active_scene_name_));
            if (tf.offset_x == 0 && tf.offset_y == 0 && tf.scale == 1 && tf.rotation == 0) return;
            auto is_node_reset = [&](uint64_t h, float bx, float by, float bsx, float bsy, float brot,
                                     bool check_pos) -> bool {
                if (!h || !ui_tree_->is_handle_valid(h)) return false;
                void* raw = ui_tree_->raw_node_of(h);
                ArkUiNodeInfo info{};
                if (!raw || !ui_tree_->inspect_node(raw, &info)) return false;
                const bool pos_r = check_pos &&
                    (std::abs(tf.offset_x) > 0.01f || std::abs(tf.offset_y) > 0.01f) &&
                    std::abs(info.x - bx) < 0.01f && std::abs(info.y - by) < 0.01f;
                const bool sc_r = (std::abs(bsx * (tf.scale - 1.0f)) > 0.001f ||
                                   std::abs(bsy * (tf.scale - 1.0f)) > 0.001f) &&
                    std::abs(info.scale_x - bsx) < 0.001f && std::abs(info.scale_y - bsy) < 0.001f;
                const bool rot_r = std::abs(tf.rotation) > 0.01f && std::abs(info.rotation - brot) < 0.01f;
                return pos_r || sc_r || rot_r;
            };
            const bool main_reset = v.has_main_base &&
                is_node_reset(v.main_sp_h, v.main_x, v.main_y, v.main_sx, v.main_sy, v.main_rot, true);
            const bool shadow_reset = v.has_shadow_base &&
                is_node_reset(v.shadow_sp_h, v.shadow_x, v.shadow_y, v.shadow_sx, v.shadow_sy, v.shadow_rot, true);
            // ResultScene runs MoveBy(-200, 0) on "character"; avoid falsely snapping X if offset_x == +200.
            const bool bg_reset = v.has_bg_base &&
                is_node_reset(v.bg_char_h, v.bg_x, v.bg_y, v.bg_sx, v.bg_sy, v.bg_rot,
                              !is_result_scene(active_scene_name_));
            if (main_reset || shadow_reset || bg_reset) {
                apply_static_transform_locked(tf);
            }
            return;
        }
        rec = store_->get(selected);
    }
    if (rec) refresh_live_partner_visuals(*rec, /*reload_textures=*/false);
}

void PartnerInteractionEngine::restore_live_partner_visuals(int32_t official_fallback_id) {
    std::lock_guard lock(mutex_);
    restored_official_id_ = official_fallback_id;
    if (!ui_tree_ || active_scene_root_ == 0) return;
    preview_.reset();
    scene_visual_.native_id = -1;
    resolve_scene_visual_targets_locked(true);
    const int32_t oid = std::max<int32_t>(0, official_fallback_id);
    const std::string art_vfs = "char/1080/" + std::to_string(oid) + ".png";
    const std::string icon_vfs = "char/" + std::to_string(oid) + "_icon.png";
    auto alive = [&](uint64_t h) -> bool {
        return h != 0 && ui_tree_->is_handle_valid && ui_tree_->is_handle_valid(h);
    };
    if (ui_tree_->set_handle_sprite_texture) {
        if (alive(scene_visual_.main_sp_h)) {
            (void)ui_tree_->set_handle_sprite_texture(scene_visual_.main_sp_h, art_vfs.c_str());
        }
        if (alive(scene_visual_.shadow_sp_h)) {
            (void)ui_tree_->set_handle_sprite_texture(scene_visual_.shadow_sp_h, art_vfs.c_str());
        }
        if (alive(scene_visual_.top_icon_h)) {
            (void)ui_tree_->set_handle_sprite_texture(scene_visual_.top_icon_h, icon_vfs.c_str());
        }
    }
    apply_static_transform_locked(PartnerTransform{});
}

void PartnerInteractionEngine::register_scene_touch_zones_locked(const StoredPartnerRecord& rec,
                                                                 std::string_view scene_name,
                                                                 uint64_t scene_root) {
    clear_scene_touch_zones_locked();
    if (!ui_tree_ || !scene_root || !ARK_API_HAS_FIELD(ui_tree_, ArkUiTreeAPI, create_touch_region) ||
        !ui_tree_->create_touch_region) return;
    touch_anchor_ = touch_anchor_locked();
    if (!touch_anchor_) return;
    ArkUiNodeInfo info{};
    if (!ui_tree_->inspect_node(ui_tree_->raw_node_of(touch_anchor_), &info)) return;

    std::vector<PartnerHitZone> zones = rec.dynamic_art.hit_zones;
    if (zones.empty()) {
        PartnerHitZone def_zone{};
        def_zone.id = "body";
        def_zone.x = 0.26f;
        def_zone.y = 0.28f;
        def_zone.w = 0.48f;
        def_zone.h = 0.42f;
        def_zone.motion = !rec.dynamic_art.anim_tap.empty() ? rec.dynamic_art.anim_tap[0] : rec.dynamic_art.anim_greeting;
        def_zone.voice_group = "tap";
        def_zone.cooldown_ms = rec.dynamic_art.cooldown_ms;
        zones.push_back(std::move(def_zone));
    }

    for (const auto& hz : zones) {
        ArkUiDesignRect rect{};
        const bool is_norm = hz.x >= -0.05f && hz.x <= 1.05f &&
                             hz.y >= -0.05f && hz.y <= 1.05f &&
                             hz.w > 0.0f && hz.w <= 1.05f &&
                             hz.h > 0.0f && hz.h <= 1.05f;
        if (is_norm) {
            // Studio saves top-left image coordinates. Cocos uses bottom-left
            // local coordinates, independent of the sprite's anchor/scale.
            rect = {hz.x + hz.w * 0.5f, 1.0f - hz.y - hz.h * 0.5f, hz.w, hz.h};
        } else {
            if (info.width <= 0 || info.height <= 0) continue;
            // Legacy zones use design units around the unscaled art center.
            const float w = info.width * std::abs(scene_visual_.has_main_base ?
                                                   scene_visual_.main_sx : scene_visual_.bg_sx);
            const float h = info.height * std::abs(scene_visual_.has_main_base ?
                                                    scene_visual_.main_sy : scene_visual_.bg_sy);
            if (w <= 0 || h <= 0) continue;
            rect = {0.5f + (hz.x + hz.w * 0.5f) / w, 0.5f + (hz.y + hz.h * 0.5f) / h,
                    hz.w / w, hz.h / h};
        }

        auto zctx = std::make_unique<TouchZoneContext>();
        zctx->engine = this;
        zctx->partner_id = rec.id;
        zctx->zone_id = hz.id;
        zctx->scene_name = std::string(scene_name);

        const uint64_t bid = ui_tree_->create_touch_region(
            "ark.partners", touch_anchor_, &rect, &PartnerInteractionEngine::on_touch_zone_click_cb, zctx.get());
        if (bid != 0) {
            touch_button_ids_.push_back(bid);
            touch_zone_contexts_.push_back(std::move(zctx));
        }
    }
}

void PartnerInteractionEngine::apply_transform_to_live_node(int32_t native_id,
                                                            std::string_view scene_name,
                                                            const PartnerTransform& tf) {
    const ArkLiveArtAPI* la = nullptr;
    bool mirrored = false;
    {
        std::lock_guard lock(mutex_);
        apply_static_transform_locked(tf);
        // A rig inside BackgroundCharacter inherits its parent's transform.
        // On the main menu the rig mirrors the sprite's translated center.
        if (scene_visual_.has_bg_base) return;
        mirrored = scene_visual_.has_main_base;
        la = resolve_live_art_locked();
    }
    if (!la || !ARK_API_HAS_FIELD(la, ArkLiveArtAPI, get_partner_instance_handle) ||
        !la->get_partner_instance_handle || !la->set_instance_transform) {
        return;
    }
    const std::string sname(scene_name);
    uint64_t h = la->get_partner_instance_handle(native_id, sname.empty() ? nullptr : sname.c_str());
    if (h != 0) {
        (void)la->set_instance_transform(h, mirrored ? 0 : tf.offset_x, mirrored ? 0 : tf.offset_y,
                                         tf.scale, tf.scale, tf.rotation);
    }
}

void PartnerInteractionEngine::play_spine_one_shot(int32_t native_id,
                                                   std::string_view scene_name,
                                                   std::string_view anim_name,
                                                   std::string_view idle_anim) {
    if (anim_name.empty()) return;
    const ArkLiveArtAPI* la = nullptr;
    {
        std::lock_guard lock(mutex_);
        la = resolve_live_art_locked();
    }
    if (!la || !ARK_API_HAS_FIELD(la, ArkLiveArtAPI, get_partner_instance_handle) ||
        !la->get_partner_instance_handle || !la->spine_set_animation) {
        return;
    }
    const std::string sname(scene_name);
    uint64_t h = la->get_partner_instance_handle(native_id, sname.empty() ? nullptr : sname.c_str());
    if (h == 0 && !sname.empty()) {
        h = la->get_partner_instance_handle(native_id, nullptr);
    }
    if (h == 0) return;

    const std::string anim(anim_name);
    if (la->spine_set_animation(h, 0, anim.c_str(), false) &&
        !idle_anim.empty() && idle_anim != anim_name && la->spine_add_animation) {
        const std::string idle(idle_anim);
        (void)la->spine_add_animation(h, 0, idle.c_str(), true, 0.0f);
    }
}

void PartnerInteractionEngine::on_partner_selected(std::string_view partner_id) {
    (void)end_drag_calibration(false);
    std::optional<StoredPartnerRecord> rec;
    PartnerGlobalToggles toggles{};
    std::string scene;
    {
        std::lock_guard lock(mutex_);
        preview_.reset();
        pending_greeting_ = false;
        pending_greeting_elapsed_sec_ = 0.0f;
        pending_greeting_partner_id_.clear();
        pending_greeting_root_ = 0;
        clear_scene_touch_zones_locked();
        if (!store_ || !store_->is_open()) return;
        rec = store_->get(partner_id);
        toggles = store_->global_toggles();
        scene = active_scene_name_;
    }
    if (!rec) {
        stop_voice();
        return;
    }
    refresh_live_partner_visuals(*rec);
    if (toggles.spine_enabled && rec->dynamic_art.enabled && rec->dynamic_art.backend == "spine") {
        const std::string& anim = !rec->dynamic_art.anim_select.empty()
                                      ? rec->dynamic_art.anim_select
                                      : rec->dynamic_art.anim_greeting;
        play_spine_one_shot(rec->native_id, scene, anim, rec->dynamic_art.anim_idle);
    }
    (void)play_voice_group(partner_id, "select");
}

void PartnerInteractionEngine::on_scene_enter(std::string_view scene_name,
                                              uint64_t scene_root,
                                              std::string_view selected_partner_id,
                                              bool is_init) {
    if (!is_interactive_partner_scene(scene_name) || !scene_root) return;
    bool repeated = false;
    bool arm_greeting = false;
    std::optional<StoredPartnerRecord> rec;
    PartnerGlobalToggles toggles{};
    bool fire_settle = false;
    std::string settle_anim;
    std::string settle_voice;
    {
        std::lock_guard lock(mutex_);
        repeated = active_scene_root_ == scene_root;
        if (!repeated) {
            clear_scene_touch_zones_locked();
            preview_.reset();
            pending_greeting_ = false;
            pending_greeting_elapsed_sec_ = 0.0f;
            pending_greeting_partner_id_.clear();
            pending_greeting_root_ = 0;
            if (scene_name == "MainMenuScene" || is_result_scene(scene_name)) {
                suspended_scenes_.clear();
            } else if (active_scene_root_ && active_scene_name_ != scene_name) {
                suspended_scenes_.push_back({active_scene_name_, active_scene_root_, scene_visual_});
            }
            scene_visual_ = {};
            active_scene_name_ = std::string(scene_name);
            active_scene_root_ = scene_root;
            if (drag_active_) bind_drag_locked();
        }
        active_raw_scene_ = ui_tree_ && ui_tree_->raw_node_of ? ui_tree_->raw_node_of(scene_root) : nullptr;
        refresh_delay_ = 0;
        fast_guard_sec_ = 2.5f;
        if (!store_ || !store_->is_open() || selected_partner_id.empty()) {
            clear_scene_touch_zones_locked();
            return;
        }
        rec = store_->get(selected_partner_id);
        toggles = store_->global_toggles();
        if (is_result_scene(scene_name) && pending_settle_ &&
            pending_settle_partner_id_ == selected_partner_id) {
            fire_settle = true;
            settle_anim = pending_settle_anim_;
            settle_voice = pending_settle_voice_group_;
            pending_settle_ = false;
        }
        if (rec && scene_name == "MainMenuScene" && !is_init && !drag_active_ &&
            greeting_armed_root_ != scene_root) {
            greeting_armed_root_ = scene_root;
            pending_greeting_ = true;
            pending_greeting_elapsed_sec_ = 0.0f;
            pending_greeting_partner_id_ = rec->id;
            pending_greeting_root_ = scene_root;
            arm_greeting = true;
        }
    }
    if (!rec) return;

    // On repeated delivery (on_scene_enter following on_scene_init for the same root),
    // skip re-applying position/scale if we ALREADY applied the transform during init
    // on the same live sprite handle, so native MoveBy slide-in animations are never
    // snapped or visually applied twice.
    bool need_visual_apply = !repeated;
    if (repeated) {
        std::lock_guard lock(mutex_);
        const auto prev_main = scene_visual_.main_sp_h;
        const auto prev_bg = scene_visual_.bg_char_h;
        resolve_scene_visual_targets_locked(true);
        if ((scene_visual_.has_main_base && (!scene_visual_.main_tf_applied || scene_visual_.main_sp_h != prev_main)) ||
            (scene_visual_.has_bg_base && (!scene_visual_.bg_tf_applied || scene_visual_.bg_char_h != prev_bg))) {
            need_visual_apply = true;
        }
    }
    if (need_visual_apply) {
        refresh_live_partner_visuals(*rec, /*reload_textures=*/false);
    }
    // Both init and enter can be delivered for the same scene, in either order.
    if ((repeated && !fire_settle) || arm_greeting) return;

    if (fire_settle) {
        if (toggles.spine_enabled && rec->dynamic_art.enabled && rec->dynamic_art.backend == "spine") {
            play_spine_one_shot(rec->native_id, scene_name, settle_anim, rec->dynamic_art.anim_idle);
        }
        (void)play_voice_group(rec->id, settle_voice);
    } else if (scene_name == "PartnerSelectDialog" || scene_name == "PartnerSelectExpandedViewLayer") {
        if (toggles.spine_enabled && rec->dynamic_art.enabled && rec->dynamic_art.backend == "spine") {
            const std::string& anim = !rec->dynamic_art.anim_select.empty()
                                          ? rec->dynamic_art.anim_select
                                          : rec->dynamic_art.anim_greeting;
            play_spine_one_shot(rec->native_id, scene_name, anim, rec->dynamic_art.anim_idle);
        }
    }
}

void PartnerInteractionEngine::on_scene_exit(std::string_view scene_name, uint64_t scene_root) {
    std::optional<StoredPartnerRecord> resume;
    std::optional<int32_t> restore;
    {
        std::lock_guard lock(mutex_);
        const auto matches = [&](uint64_t root, std::string_view name) {
            return scene_root ? scene_root == root : scene_name == name;
        };
        std::erase_if(suspended_scenes_, [&](const auto& sc) { return matches(sc.root, sc.name); });
        if (!matches(active_scene_root_, active_scene_name_)) return;
        clear_scene_touch_zones_locked();
        if (pending_greeting_root_ == active_scene_root_ || scene_name == "MainMenuScene") {
            pending_greeting_ = false;
            pending_greeting_elapsed_sec_ = 0.0f;
            pending_greeting_partner_id_.clear();
            pending_greeting_root_ = 0;
        }
        if (greeting_armed_root_ == active_scene_root_) {
            greeting_armed_root_ = 0;
        }
        active_scene_name_.clear();
        active_scene_root_ = 0;
        active_raw_scene_ = nullptr;
        scene_visual_ = {};
        // The calibration WebView can outlive a scene. Drop the old listener
        // but keep the working transform until the user commits or cancels.
        if (drag_active_) bind_drag_locked();
        preview_.reset();
    }
    stop_voice();
    {
        std::lock_guard lock(mutex_);
        while (ui_tree_ && !suspended_scenes_.empty()) {
            auto sc = std::move(suspended_scenes_.back());
            suspended_scenes_.pop_back();
            if (!ui_tree_->is_handle_valid(sc.root)) continue;
            active_scene_name_ = std::move(sc.name);
            active_scene_root_ = sc.root;
            active_raw_scene_ = ui_tree_->raw_node_of(sc.root);
            scene_visual_ = sc.visual;
            refresh_delay_ = 0;
            if (store_) resume = store_->get(store_->selected_partner_id());
            if (!resume && scene_visual_.native_id >= kPartnerNativeIdMin) restore = restored_official_id_;
            break;
        }
    }
    if (resume) refresh_live_partner_visuals(*resume, /*reload_textures=*/false);
    else if (restore) restore_live_partner_visuals(*restore);
}

void PartnerInteractionEngine::on_settle(std::string_view partner_id,
                                         bool cleared,
                                         bool track_lost,
                                         bool full_recall,
                                         bool pure_memory) {
    if (partner_id.empty()) return;
    std::optional<StoredPartnerRecord> rec;
    PartnerGlobalToggles toggles{};
    bool already_in_result = false;
    std::string scene;
    {
        std::lock_guard lock(mutex_);
        if (!store_ || !store_->is_open()) return;
        rec = store_->get(partner_id);
        toggles = store_->global_toggles();
        if (!rec) return;
        const bool is_clear = cleared && !track_lost;
        const std::string anim = is_clear ? rec->dynamic_art.anim_result_clear : rec->dynamic_art.anim_result_fail;
        const std::string vgroup = pure_memory ? "result_pm"
                                               : (full_recall ? "result_fr"
                                                              : (is_clear ? "result_clear" : "result_fail"));
        if (is_result_scene(active_scene_name_)) {
            already_in_result = true;
            scene = active_scene_name_;
            pending_settle_ = false;
        } else {
            pending_settle_ = true;
            pending_settle_partner_id_ = rec->id;
            pending_settle_anim_ = anim;
            pending_settle_voice_group_ = vgroup;
        }
    }
    if (already_in_result && rec) {
        const bool is_clear = cleared && !track_lost;
        const std::string anim = is_clear ? rec->dynamic_art.anim_result_clear : rec->dynamic_art.anim_result_fail;
        const std::string vgroup = pure_memory ? "result_pm"
                                               : (full_recall ? "result_fr"
                                                              : (is_clear ? "result_clear" : "result_fail"));
        if (toggles.spine_enabled && rec->dynamic_art.enabled && rec->dynamic_art.backend == "spine") {
            play_spine_one_shot(rec->native_id, scene, anim, rec->dynamic_art.anim_idle);
        }
        (void)play_voice_group(rec->id, vgroup);
    }
}

void PartnerInteractionEngine::reset_song_select_dedup() {
    std::lock_guard lock(mutex_);
    last_song_select_id_.clear();
}

bool PartnerInteractionEngine::on_song_selected(std::string_view partner_id,
                                                std::string_view song_id,
                                                bool programmatic) {
    if (programmatic || song_id.empty()) return false;
    std::string pid;
    {
        std::lock_guard lock(mutex_);
        if (!store_ || !store_->is_open()) return false;
        if (last_song_select_id_ == song_id) return false;
        last_song_select_id_ = std::string(song_id);

        const auto toggles = store_->global_toggles();
        if (!toggles.voice_enabled) return false;

        pid = partner_id.empty() ? store_->selected_partner_id() : std::string(partner_id);
        if (pid.empty()) return false;
        const auto rec = store_->get(pid);
        if (!rec || !rec->dynamic_art.voice_enabled) return false;

        const float chance = std::clamp(rec->dynamic_art.song_select_voice_chance, 0.0f, 1.0f);
        if (chance <= 0.0f) return false;

        const auto* pool = find_voice_pool(*rec, "song_select");
        if (!pool || pool->empty()) return false;

        const auto now = std::chrono::steady_clock::now();
        const uint32_t cd_ms = rec->dynamic_art.song_select_voice_cooldown_ms;
        if (cd_ms > 0 && has_last_song_select_voice_) {
            const auto elapsed_ms =
                std::chrono::duration_cast<std::chrono::milliseconds>(now - last_song_select_voice_at_).count();
            if (elapsed_ms < static_cast<int64_t>(cd_ms)) {
                return false;
            }
        }

        if (chance < 1.0f) {
            static thread_local std::mt19937 rng{std::random_device{}()};
            std::uniform_real_distribution<float> dist(0.0f, 1.0f);
            if (dist(rng) >= chance) {
                return false;
            }
        }
        last_song_select_voice_at_ = now;
        has_last_song_select_voice_ = true;
    }
    return play_voice_group(pid, "song_select");
}

bool PartnerInteractionEngine::on_gameplay_start(std::string_view partner_id) {
    std::string pid;
    {
        std::lock_guard lock(mutex_);
        if (game_start_voice_fired_) return false;
        if (!store_ || !store_->is_open()) return false;
        const auto toggles = store_->global_toggles();
        if (!toggles.voice_enabled) return false;

        pid = partner_id.empty() ? store_->selected_partner_id() : std::string(partner_id);
        if (pid.empty()) return false;
        const auto rec = store_->get(pid);
        if (!rec || !rec->dynamic_art.voice_enabled || !rec->dynamic_art.game_start_voice_enabled) {
            return false;
        }
        const auto* pool = find_voice_pool(*rec, "game_start");
        if (!pool || pool->empty()) return false;
        game_start_voice_fired_ = true;
    }
    return play_voice_group(pid, "game_start");
}

void PartnerInteractionEngine::on_gameplay_exit() {
    std::lock_guard lock(mutex_);
    game_start_voice_fired_ = false;
}

bool PartnerInteractionEngine::trigger_interaction(std::string_view partner_id,
                                                   std::string_view zone_id,
                                                   std::string_view scene_name) {
    std::optional<StoredPartnerRecord> rec;
    PartnerGlobalToggles toggles{};
    std::string eff_scene;
    std::string motion;
    std::string voice_group;
    std::string eff_zone_id = zone_id.empty() ? "body" : std::string(zone_id);
    InteractCallback cb;

    {
        std::lock_guard lock(mutex_);
        if (!store_ || !store_->is_open()) return false;
        toggles = store_->global_toggles();
        if (!toggles.interaction_enabled) return false;
        std::string pid(partner_id);
        if (pid.empty()) pid = store_->selected_partner_id();
        if (pid.empty()) return false;
        rec = store_->get(pid);
        if (!rec || !rec->dynamic_art.touch_enabled) return false;

        uint32_t cooldown_ms = rec->dynamic_art.cooldown_ms;
        for (const auto& hz : rec->dynamic_art.hit_zones) {
            if (hz.id == eff_zone_id) {
                motion = hz.motion;
                voice_group = hz.voice_group;
                cooldown_ms = hz.cooldown_ms;
                break;
            }
        }
        if (motion.empty()) {
            if (!rec->dynamic_art.anim_tap.empty()) {
                motion = rec->dynamic_art.anim_tap[0];
            } else {
                motion = rec->dynamic_art.anim_greeting;
            }
        }
        if (voice_group.empty()) voice_group = "tap";

        const auto now = std::chrono::steady_clock::now();
        const std::string cd_key = rec->id + ":" + eff_zone_id;
        if (cooldown_ms > 0) {
            if (auto it = zone_last_trigger_.find(cd_key); it != zone_last_trigger_.end()) {
                const auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(now - it->second).count();
                if (elapsed_ms < static_cast<int64_t>(cooldown_ms)) {
                    return false;
                }
            }
        }
        zone_last_trigger_[cd_key] = now;
        eff_scene = !scene_name.empty() ? std::string(scene_name) : active_scene_name_;
        cb = on_interact_;
    }

    if (toggles.spine_enabled && rec->dynamic_art.enabled && rec->dynamic_art.backend == "spine") {
        play_spine_one_shot(rec->native_id, eff_scene, motion, rec->dynamic_art.anim_idle);
    }
    (void)play_voice_group(rec->id, voice_group);

    if (cb) {
        cb(rec->id, eff_zone_id, eff_scene);
    }
    return true;
}

bool PartnerInteractionEngine::play_voice_group(std::string_view partner_id,
                                                std::string_view voice_group) {
    if (voice_group.empty()) return false;
    std::string chosen_host_path;
    std::string prev_voice_path;
    const ArkRuntimeServicesAPI* svcs = nullptr;
    {
        std::lock_guard lock(mutex_);
        if (!store_ || !store_->is_open()) return false;
        const auto toggles = store_->global_toggles();
        if (!toggles.voice_enabled) return false;

        std::string pid(partner_id);
        if (pid.empty()) pid = store_->selected_partner_id();
        if (pid.empty()) return false;
        const auto rec = store_->get(pid);
        if (!rec || !rec->dynamic_art.voice_enabled) return false;

        const auto* pool = find_voice_pool(*rec, voice_group);
        if (!pool || pool->empty()) return false;

        const std::string pool_key = rec->id + ":" + std::string(voice_group);
        size_t idx = 0;
        if (pool->size() == 1) {
            idx = 0;
        } else {
            static thread_local std::mt19937 rng{std::random_device{}()};
            std::uniform_int_distribution<size_t> dist(0, pool->size() - 1);
            idx = dist(rng);
            if (auto lit = last_voice_index_.find(pool_key); lit != last_voice_index_.end() && idx == lit->second) {
                idx = (idx + 1) % pool->size();
            }
        }
        last_voice_index_[pool_key] = idx;

        const auto resolved = store_->resolve_asset_path(*rec, (*pool)[idx]);
        if (resolved.empty()) return false;
        chosen_host_path = resolved.string();
        prev_voice_path = active_voice_path_;
        active_voice_path_ = chosen_host_path;
        svcs = services_;
    }

    // Exclusive voice slot: stop & unload previous clip before playing the new clip.
    if (svcs && !prev_voice_path.empty()) {
        if (svcs->audio_stop_sfx_file) (void)svcs->audio_stop_sfx_file(prev_voice_path.c_str());
        if (ARK_API_HAS_FIELD(svcs, ArkRuntimeServicesAPI, audio_unload_sfx_file) && svcs->audio_unload_sfx_file &&
            prev_voice_path != chosen_host_path) {
            (void)svcs->audio_unload_sfx_file(prev_voice_path.c_str());
        }
    }
    if (svcs && svcs->audio_play_sfx_file) {
        return svcs->audio_play_sfx_file(chosen_host_path.c_str(), false, 1.0f);
    }
    return true;
}

void PartnerInteractionEngine::stop_voice() {
    std::string prev;
    const ArkRuntimeServicesAPI* svcs = nullptr;
    {
        std::lock_guard lock(mutex_);
        prev.swap(active_voice_path_);
        svcs = services_;
    }
    if (svcs && !prev.empty()) {
        if (svcs->audio_stop_sfx_file) (void)svcs->audio_stop_sfx_file(prev.c_str());
        if (ARK_API_HAS_FIELD(svcs, ArkRuntimeServicesAPI, audio_unload_sfx_file) && svcs->audio_unload_sfx_file) {
            (void)svcs->audio_unload_sfx_file(prev.c_str());
        }
    }
}

bool PartnerInteractionEngine::on_drag_rect_cb(int32_t phase, float x, float y, float dx, float dy, void* ud) {
    auto* self = static_cast<PartnerInteractionEngine*>(ud);
    if (!self || !self->is_drag_calibrating()) return false;
    self->on_drag_event(phase, x, y, dx, dy);
    return true;
}

void PartnerInteractionEngine::on_drag_event(int32_t phase, float, float, float dx, float dy) {
    // phase: 0 = begin, 1 = move, 2 = end, 3 = cancel
    if (phase != 1) return;
    if (!std::isfinite(dx) || !std::isfinite(dy)) return;
    int32_t nid = -1;
    std::string scene;
    PartnerTransform working{};
    {
        std::lock_guard lock(mutex_);
        if (!drag_active_ || !store_ || drag_partner_id_ != store_->selected_partner_id()) return;
        drag_working_tf_.offset_x += dx;
        drag_working_tf_.offset_y += dy;
        working = drag_working_tf_;
        preview_ = working;
        scene = !active_scene_name_.empty() ? active_scene_name_ : drag_scene_key_;
        if (auto rec = store_->get(drag_partner_id_)) nid = rec->native_id;
    }
    if (nid >= kPartnerNativeIdMin) {
        apply_transform_to_live_node(nid, scene, working);
    }
}

bool PartnerInteractionEngine::begin_drag_calibration(std::string_view partner_id,
                                                      std::string_view scene_key) {
    if (partner_id.empty()) return false;
    (void)end_drag_calibration(false);

    std::lock_guard lock(mutex_);
    if (!store_ || !store_->is_open()) return false;
    const auto rec = store_->get(partner_id);
    if (!rec) return false;

    drag_active_ = true;
    drag_partner_id_ = rec->id;
    drag_scene_key_ = normalize_scene_key(scene_key.empty() ? active_scene_name_ : scene_key);
    drag_working_tf_ = store_->get_transform(rec->id, drag_scene_key_);
    pending_greeting_ = false;
    pending_greeting_elapsed_sec_ = 0.0f;
    pending_greeting_partner_id_.clear();
    pending_greeting_root_ = 0;
    clear_scene_touch_zones_locked();
    resolve_scene_visual_targets_locked(true);
    bind_drag_locked();
    return true;
}

void PartnerInteractionEngine::bind_drag_locked() {
    if (drag_rect_id_ && ui_tree_ && ui_tree_->unregister_drag_rect) {
        (void)ui_tree_->unregister_drag_rect(drag_rect_id_);
    }
    drag_rect_id_ = 0;
    const auto target = touch_anchor_locked();
    if (!target || !active_raw_scene_ || !drag_active_ ||
        !store_ || drag_partner_id_ != store_->selected_partner_id() ||
        (drag_scene_key_ != "default" && drag_scene_key_ != normalize_scene_key(active_scene_name_)) ||
        !ARK_API_HAS_FIELD(ui_tree_, ArkUiTreeAPI, register_drag_rect) || !ui_tree_->register_drag_rect) return;
    drag_rect_id_ = ui_tree_->register_drag_rect(
        "ark.partners", active_raw_scene_, target, nullptr, false,
        &PartnerInteractionEngine::on_drag_rect_cb, this);
}

bool PartnerInteractionEngine::preview_transform(std::string_view partner_id,
                                                 std::string_view scene_key,
                                                 const PartnerTransform& tf) {
    int32_t nid = -1;
    std::string scene;
    PartnerTransform live = tf;
    {
        std::lock_guard lock(mutex_);
        if (!store_ || !store_->is_open()) return false;
        const auto rec = store_->get(partner_id);
        if (!rec) return false;
        const auto key = normalize_scene_key(scene_key.empty() ? active_scene_name_ : scene_key);
        const bool calibrating = drag_active_ && drag_partner_id_ == rec->id;
        if (calibrating) {
            drag_working_tf_ = tf;
            if (key != drag_scene_key_) {
                drag_scene_key_ = key;
                bind_drag_locked();
            }
        }
        if (!active_scene_root_ || store_->selected_partner_id() != rec->id) return true;
        scene = active_scene_name_;
        nid = rec->native_id;
        const auto current = normalize_scene_key(scene);
        if (key == current || (key == "default" && (calibrating || !rec->transforms.contains(current)))) {
            preview_ = tf;
        } else {
            // Editing the result preview should not move the main menu portrait.
            preview_.reset();
            live = store_->get_transform(partner_id, scene);
        }
    }
    if (nid >= kPartnerNativeIdMin) apply_transform_to_live_node(nid, scene, live);
    return true;
}

void PartnerInteractionEngine::clear_preview() {
    std::lock_guard lock(mutex_);
    preview_.reset();
}

bool PartnerInteractionEngine::end_drag_calibration(bool commit) {
    std::optional<StoredPartnerRecord> rec;
    bool saved = true;
    {
        std::lock_guard lock(mutex_);
        if (!drag_active_) return false;
        if (commit) {
            saved = store_ && store_->set_transform(drag_partner_id_, drag_scene_key_, drag_working_tf_);
            // When the user calibrates the global "default" transform from MainMenu, propagate
            // it to any existing per-scene overrides so no stale scene entry ever shadows it.
            if (saved && drag_scene_key_ == "default") {
                if (auto cur_rec = store_->get(drag_partner_id_)) {
                    for (const auto& [sk, _] : cur_rec->transforms) {
                        if (sk != "default") {
                            saved = store_->set_transform(drag_partner_id_, sk, drag_working_tf_) && saved;
                        }
                    }
                }
            }
        }
        drag_active_ = false;
        drag_partner_id_.clear();
        drag_scene_key_.clear();
        preview_.reset();
        if (drag_rect_id_ && ui_tree_ && ui_tree_->unregister_drag_rect) {
            (void)ui_tree_->unregister_drag_rect(drag_rect_id_);
        }
        drag_rect_id_ = 0;
        if (active_scene_root_ && store_) rec = store_->get(store_->selected_partner_id());
    }
    if (rec) refresh_live_partner_visuals(*rec, /*reload_textures=*/false);
    return saved;
}

bool PartnerInteractionEngine::is_drag_calibrating() const noexcept {
    std::lock_guard lock(mutex_);
    return drag_active_;
}

std::string PartnerInteractionEngine::active_voice_path() const {
    std::lock_guard lock(mutex_);
    return active_voice_path_;
}

size_t PartnerInteractionEngine::registered_hit_zone_count() const noexcept {
    std::lock_guard lock(mutex_);
    return touch_button_ids_.size();
}

} // namespace ark_partners_ext
