#include "ui_service/cocos_bridge.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <unordered_set>

#include "ark/core/fs_utf8.hpp"
#include "ark/core/json.hpp"
#include "ark/core/shadow_vtable_manager.hpp"
#include "cocos312/game_string.hpp"
#include "game/views.hpp"

namespace ark::runtime {

size_t CocosBridge::register_mod_spritesheets(std::string_view mod_id, std::string_view asset_root) {
    if (mod_id.empty()) return 0;
    if (!track_nodes(mod_id)) return 0;
    unregister_mod_spritesheets(mod_id);
    if (asset_root.empty()) return 0;

    namespace fs = std::filesystem;
    std::error_code ec;
    fs::path index_path = core::path_from_utf8(asset_root) / core::path_from_utf8(mod_id) / "atlases" / "spritesheets.json";
    if (!fs::is_regular_file(index_path, ec)) {
        ec.clear();
        index_path = core::path_from_utf8(asset_root) / "atlases" / "spritesheets.json";
        if (!fs::is_regular_file(index_path, ec)) return 0;
    }
    const auto fsize = fs::file_size(index_path, ec);
    if (ec || fsize == 0 || fsize > 4u * 1024u * 1024u) return 0;

    std::ifstream ifs(index_path, std::ios::binary);
    if (!ifs.is_open()) return 0;
    std::string raw(static_cast<size_t>(fsize), '\0');
    ifs.read(raw.data(), static_cast<std::streamsize>(raw.size()));
    if (!ifs && !ifs.eof()) return 0;

    std::string parse_err;
    const auto parsed = core::json::parse(raw, &parse_err);
    if (!parsed || !parsed->is_obj()) {
        if (logger_) {
            logger_->log(ARK_LOG_WARN, "CocosBridge",
                         "Ignoring malformed spritesheets.json for '" + std::string(mod_id) + "': " + parse_err);
        }
        return 0;
    }
    const auto* atlases = parsed->find("atlases");
    if (!atlases || !atlases->is_arr()) return 0;

    auto read_str = [](const core::json::JsonVal& obj, const char* key) -> std::string {
        const auto* v = obj.find(key);
        return (v && v->is_str()) ? v->as_str() : std::string{};
    };
    auto read_num = [](const core::json::JsonVal& val) -> float {
        if (val.is_int()) return static_cast<float>(val.as_int());
        if (val.is_num()) return static_cast<float>(val.as_num());
        return 0.0f;
    };

    const std::string required_prefix = std::string(mod_id) + "/";
    std::vector<SpriteAtlasFrame> loaded_frames;
    std::vector<std::string> plists_to_preload;
    std::unordered_set<std::string> seen_plists;

    for (const auto& atlas : *atlases->as_arr()) {
        if (!atlas.is_obj()) continue;
        std::string vplist = read_str(atlas, "virtual_plist");
        if (vplist.empty()) vplist = read_str(atlas, "plist");
        std::string vtex = read_str(atlas, "virtual_texture");
        if (vtex.empty()) vtex = read_str(atlas, "texture");
        if (vtex.empty()) continue;

        const auto* aw_v = atlas.find("width");
        const auto* ah_v = atlas.find("height");
        const float aw = aw_v ? read_num(*aw_v) : 0.0f;
        const float ah = ah_v ? read_num(*ah_v) : 0.0f;
        if (aw <= 0.0f || ah <= 0.0f) continue;

        const auto* frames = atlas.find("frames");
        if (!frames || !frames->is_obj()) continue;

        if (!vplist.empty() && seen_plists.insert(vplist).second) {
            plists_to_preload.push_back(vplist);
        }
        for (const auto& [raw_name, fmeta] : *frames->as_obj()) {
            if (raw_name.empty() || !fmeta.is_obj()) continue;
            const auto* rect = fmeta.find("frame");
            if (!rect || !rect->is_arr() || rect->as_arr()->size() < 4) continue;
            const auto& rv = *rect->as_arr();
            const float fx = read_num(rv[0]);
            const float fy = read_num(rv[1]);
            const float fw = read_num(rv[2]);
            const float fh = read_num(rv[3]);
            if (fw <= 0.0f || fh <= 0.0f || fx < 0.0f || fy < 0.0f ||
                fx + fw > aw + 0.5f || fy + fh > ah + 0.5f) {
                continue;
            }
            float sw = fw;
            float sh = fh;
            if (const auto* ssz = fmeta.find("source_size"); ssz && ssz->is_arr() && ssz->as_arr()->size() >= 2) {
                const float parsed_sw = read_num((*ssz->as_arr())[0]);
                const float parsed_sh = read_num((*ssz->as_arr())[1]);
                if (parsed_sw > 0.0f && parsed_sh > 0.0f) {
                    sw = parsed_sw;
                    sh = parsed_sh;
                }
            }
            std::string canonical_name = raw_name;
            std::replace(canonical_name.begin(), canonical_name.end(), '\\', '/');
            while (!canonical_name.empty() && canonical_name.front() == '/') canonical_name.erase(canonical_name.begin());
            if (!canonical_name.starts_with(required_prefix)) {
                canonical_name = required_prefix + canonical_name;
            }
            loaded_frames.push_back(SpriteAtlasFrame{
                std::string(mod_id),
                std::move(canonical_name),
                vplist,
                vtex,
                aw,
                ah,
                fx,
                fy,
                fw,
                fh,
                sw,
                sh,
            });
        }
    }

    bool need_purge = false;
    std::function<bool()> purge_cb;
    {
        std::lock_guard lock(mutex_);
        if (loaded_frames.empty() || (core::current_owner() && !core::current_owner()->active()) ||
            !atlas_owners_.try_emplace(std::string(mod_id), core::current_owner()).second) return 0;
        std::unordered_set<std::string> registered_atlas_tex;
        for (auto& frame : loaded_frames) {
            if (!frame.virtual_texture.empty() && registered_atlas_tex.insert(frame.virtual_texture).second) {
                const uint64_t bytes = estimate_texture_bytes(frame.atlas_width, frame.atlas_height, frame.virtual_texture);
                (void)acquire_texture_ref_locked(mod_id, frame.virtual_texture, bytes,
                                                 /*is_atlas=*/true, /*add_ref=*/false, need_purge);
            }
            std::string key = frame.frame_name;
            sprite_frames_.insert_or_assign(std::move(key), std::move(frame));
        }
        if (need_purge) purge_cb = texture_purge_cb_;
    }
    if (need_purge && purge_cb) (void)purge_cb();
    if (ops_) {
        for (const auto& plist : plists_to_preload) {
            (void)ops_->preload_sprite_frames(plist);
        }
    }
    if (logger_ && !loaded_frames.empty()) {
        logger_->log(ARK_LOG_INFO, "CocosBridge",
                     "Pre-registered " + std::to_string(loaded_frames.size()) + " sprite frame(s) across " +
                         std::to_string(plists_to_preload.size()) + " atlas(es) for '" + std::string(mod_id) + "'");
    }
    return loaded_frames.size();
}

void CocosBridge::unregister_mod_spritesheets(std::string_view mod_id) {
    if (mod_id.empty()) return;
    bool freed_any = false;
    std::function<bool()> purge_cb;
    {
        std::lock_guard lock(mutex_);
        auto it_owner = atlas_owners_.find(std::string(mod_id));
        if (it_owner == atlas_owners_.end() || it_owner->second != core::current_owner()) return;
        atlas_owners_.erase(it_owner);
        std::erase_if(sprite_frames_, [&](const auto& entry) { return entry.second.mod_id == mod_id; });
        for (auto it = tracked_textures_.begin(); it != tracked_textures_.end();) {
            if (it->second.mod_id == mod_id && it->second.owner == core::current_owner() && it->second.is_atlas) {
                if (it->second.active_refs == 0) {
                    auto victim = it++;
                    erase_tracked_texture_locked(victim);
                    ++texture_evictions_;
                    freed_any = true;
                    continue;
                }
                it->second.is_atlas = false;
            }
            ++it;
        }
        if (freed_any) {
            ++texture_gc_runs_;
            purge_cb = texture_purge_cb_;
        }
    }
    if (freed_any && purge_cb) (void)purge_cb();
}

std::optional<SpriteAtlasFrame> CocosBridge::find_sprite_frame(
    std::string_view frame_name, std::string_view mod_id) const {
    if (frame_name.empty()) return std::nullopt;
    std::string norm(frame_name);
    std::replace(norm.begin(), norm.end(), '\\', '/');
    while (!norm.empty() && norm.front() == '/') norm.erase(norm.begin());
    if (norm.empty()) return std::nullopt;

    std::lock_guard lock(mutex_);
    if (const auto it = sprite_frames_.find(norm); it != sprite_frames_.end()) {
        return it->second;
    }
    if (!mod_id.empty()) {
        const std::string prefix = std::string(mod_id) + "/";
        if (!norm.starts_with(prefix)) {
            if (const auto it = sprite_frames_.find(prefix + norm); it != sprite_frames_.end()) {
                return it->second;
            }
            if (norm.starts_with("assets/")) {
                const std::string stripped = norm.substr(7);
                if (const auto it = sprite_frames_.find(prefix + stripped); it != sprite_frames_.end()) {
                    return it->second;
                }
            }
        }
    }
    return std::nullopt;
}


ArkNodeHandle CocosBridge::load_csb(std::string_view mod_id,
                                    ArkNodeHandle parent,
                                    std::string_view csb_path,
                                    int z_order) {
    if (!track_nodes(mod_id)) return kInvalidNodeHandle;
    if (!ops_) return kInvalidNodeHandle;
    void* parent_ptr = nullptr;
    void* scene_ptr = nullptr;
    {
        std::lock_guard lock(mutex_);
        auto* s = resolve_slot_locked(parent);
        if (!s) return kInvalidNodeHandle;
        parent_ptr = s->native_ptr;
        scene_ptr = s->owner_scene;
    }

    void* root = ops_->load_csb(csb_path);
    if (!root) return kInvalidNodeHandle;
    ops_->add_child(parent_ptr, root, z_order);

    ArkNodeHandle h = kInvalidNodeHandle;
    {
        std::lock_guard lock(mutex_);
        h = alloc_handle_locked(root, scene_ptr, true, mod_id, parent);
    }
    if (!h) {
        ops_->remove_from_parent(root);
        return kInvalidNodeHandle;
    }
    notify_children_changed(parent);
    return h;
}


std::string CocosBridge::get_node_name(ArkNodeHandle h) const {
    if (!ops_) return {};
    void* ptr = raw_node_of(h);
    return ptr ? ops_->get_name(ptr) : std::string{};
}

std::string CocosBridge::active_scene_name() const {
    std::lock_guard lock(mutex_);
    return active_scene_name_;
}

bool CocosBridge::set_position(ArkNodeHandle h, float x, float y) {
    if (!ops_) return false;
    void* ptr = nullptr;
    {
        std::lock_guard lock(mutex_);
        auto* s = resolve_slot_locked(h);
        if (!s) return false;
        ptr = s->native_ptr;
    }
    ops_->set_position(ptr, x, y);
    return true;
}

std::optional<Vec2f> CocosBridge::get_position(ArkNodeHandle h) const {
    if (!ops_) return std::nullopt;
    void* ptr = nullptr;
    {
        std::lock_guard lock(mutex_);
        auto* s = resolve_slot_locked(h);
        if (!s) return std::nullopt;
        ptr = s->native_ptr;
    }
    return ops_->get_position(ptr);
}

bool CocosBridge::set_scale(ArkNodeHandle h, float sx, float sy) {
    if (!ops_) return false;
    void* ptr = nullptr;
    {
        std::lock_guard lock(mutex_);
        auto* s = resolve_slot_locked(h);
        if (!s) return false;
        ptr = s->native_ptr;
    }
    ops_->set_scale(ptr, sx, sy);
    return true;
}

std::optional<Vec2f> CocosBridge::get_scale(ArkNodeHandle h) const {
    if (!ops_) return std::nullopt;
    void* ptr = nullptr;
    {
        std::lock_guard lock(mutex_);
        auto* s = resolve_slot_locked(h);
        if (!s) return std::nullopt;
        ptr = s->native_ptr;
    }
    return ops_->get_scale(ptr);
}

bool CocosBridge::set_rotation(ArkNodeHandle h, float degrees) {
    if (!ops_) return false;
    void* ptr = nullptr;
    {
        std::lock_guard lock(mutex_);
        auto* s = resolve_slot_locked(h);
        if (!s) return false;
        ptr = s->native_ptr;
    }
    ops_->set_rotation(ptr, degrees);
    return true;
}

bool CocosBridge::set_transform_3d(ArkNodeHandle h, ArkNodeTransform3D transform, const ArkVec3& value) {
    if (!ops_ || !std::isfinite(value.x) || !std::isfinite(value.y) || !std::isfinite(value.z)) return false;
    void* ptr = nullptr;
    {
        std::lock_guard lock(mutex_);
        const auto* slot = resolve_slot_locked(h);
        if (!slot) return false;
        ptr = slot->native_ptr;
    }
    return ops_->set_transform_3d(ptr, transform, value);
}

bool CocosBridge::set_anchor(ArkNodeHandle h, float ax, float ay) {
    if (!ops_) return false;
    void* ptr = nullptr;
    {
        std::lock_guard lock(mutex_);
        auto* s = resolve_slot_locked(h);
        if (!s) return false;
        ptr = s->native_ptr;
    }
    ops_->set_anchor(ptr, ax, ay);
    return true;
}

bool CocosBridge::set_content_size(ArkNodeHandle h, float w, float h_size) {
    if (!ops_) return false;
    void* ptr = nullptr;
    {
        std::lock_guard lock(mutex_);
        auto* s = resolve_slot_locked(h);
        if (!s) return false;
        ptr = s->native_ptr;
    }
    ops_->set_content_size(ptr, w, h_size);
    return true;
}

bool CocosBridge::set_visible(ArkNodeHandle h, bool visible) {
    if (!ops_) return false;
    void* ptr = nullptr;
    bool effective_visible = visible;
    {
        std::lock_guard lock(mutex_);
        auto* s = resolve_slot_locked(h);
        if (!s) return false;
        ptr = s->native_ptr;
        for (auto& ov : persistent_overlays_) {
            if (ov.handle == h) {
                ov.user_visible = visible;
                if (ov.attached_scene != nullptr) {
                    effective_visible = ov.user_visible && overlay_matches_scene(ov, active_scene_name_);
                }
                break;
            }
        }
    }
    ops_->set_visible(ptr, effective_visible);
    return true;
}

std::optional<bool> CocosBridge::is_visible(ArkNodeHandle h) const {
    if (!ops_) return std::nullopt;
    void* ptr = nullptr;
    {
        std::lock_guard lock(mutex_);
        auto* s = resolve_slot_locked(h);
        if (!s) return std::nullopt;
        ptr = s->native_ptr;
    }
    return ops_->is_visible(ptr);
}

bool CocosBridge::is_visible_in_hierarchy(ArkNodeHandle h) const {
    if (!ops_) return false;
    void* cur = nullptr;
    {
        std::lock_guard lock(mutex_);
        const auto* s = resolve_slot_locked(h);
        if (!s) return false;
        cur = s->native_ptr;
    }
    for (int depth = 0; depth < 32 && cur; ++depth) {
        if (!ops_->is_visible(cur)) return false;
        cur = ops_->get_parent(cur);
    }
    return true;
}

bool CocosBridge::set_opacity(ArkNodeHandle h, uint8_t opacity) {
    if (!ops_) return false;
    void* ptr = nullptr;
    {
        std::lock_guard lock(mutex_);
        auto* s = resolve_slot_locked(h);
        if (!s) return false;
        ptr = s->native_ptr;
    }
    ops_->set_opacity(ptr, opacity);
    return true;
}

std::optional<uint8_t> CocosBridge::get_opacity(ArkNodeHandle h) const {
    if (!ops_) return std::nullopt;
    void* ptr = nullptr;
    {
        std::lock_guard lock(mutex_);
        const auto* s = resolve_slot_locked(h);
        if (!s) return std::nullopt;
        ptr = s->native_ptr;
    }
    return ops_->get_opacity(ptr);
}

std::optional<float> CocosBridge::get_rotation(ArkNodeHandle h) const {
    if (!ops_) return std::nullopt;
    void* ptr = nullptr;
    {
        std::lock_guard lock(mutex_);
        const auto* s = resolve_slot_locked(h);
        if (!s) return std::nullopt;
        ptr = s->native_ptr;
    }
    return ops_->get_rotation(ptr);
}

bool CocosBridge::set_cascade_opacity(ArkNodeHandle h, bool enabled) {
    if (!ops_) return false;
    void* ptr = nullptr;
    {
        std::lock_guard lock(mutex_);
        auto* s = resolve_slot_locked(h);
        if (!s) return false;
        ptr = s->native_ptr;
    }
    ops_->set_cascade_opacity(ptr, enabled);
    return true;
}

std::optional<bool> CocosBridge::is_cascade_opacity(ArkNodeHandle h) const {
    if (!ops_) return std::nullopt;
    void* ptr = nullptr;
    {
        std::lock_guard lock(mutex_);
        const auto* s = resolve_slot_locked(h);
        if (!s) return std::nullopt;
        ptr = s->native_ptr;
    }
    return ops_->is_cascade_opacity(ptr);
}

bool CocosBridge::set_cascade_color(ArkNodeHandle h, bool enabled) {
    if (!ops_) return false;
    void* ptr = nullptr;
    {
        std::lock_guard lock(mutex_);
        auto* s = resolve_slot_locked(h);
        if (!s) return false;
        ptr = s->native_ptr;
    }
    ops_->set_cascade_color(ptr, enabled);
    return true;
}

std::optional<bool> CocosBridge::is_cascade_color(ArkNodeHandle h) const {
    if (!ops_) return std::nullopt;
    void* ptr = nullptr;
    {
        std::lock_guard lock(mutex_);
        const auto* s = resolve_slot_locked(h);
        if (!s) return std::nullopt;
        ptr = s->native_ptr;
    }
    return ops_->is_cascade_color(ptr);
}

bool CocosBridge::set_color(ArkNodeHandle h, Color3u8 color) {
    if (!ops_) return false;
    void* ptr = nullptr;
    {
        std::lock_guard lock(mutex_);
        auto* s = resolve_slot_locked(h);
        if (!s) return false;
        ptr = s->native_ptr;
    }
    ops_->set_color(ptr, color);
    return true;
}

std::optional<Color3u8> CocosBridge::get_color(ArkNodeHandle h) const {
    if (!ops_) return std::nullopt;
    void* ptr = nullptr;
    {
        std::lock_guard lock(mutex_);
        const auto* s = resolve_slot_locked(h);
        if (!s) return std::nullopt;
        ptr = s->native_ptr;
    }
    return ops_->get_color(ptr);
}

bool CocosBridge::set_local_z_order(ArkNodeHandle h, int z_order) {
    if (!ops_) return false;
    void* ptr = nullptr;
    {
        std::lock_guard lock(mutex_);
        auto* s = resolve_slot_locked(h);
        if (!s) return false;
        ptr = s->native_ptr;
    }
    ops_->set_local_z_order(ptr, z_order);
    return true;
}

std::optional<int> CocosBridge::get_local_z_order(ArkNodeHandle h) const {
    if (!ops_) return std::nullopt;
    void* ptr = nullptr;
    {
        std::lock_guard lock(mutex_);
        const auto* s = resolve_slot_locked(h);
        if (!s) return std::nullopt;
        ptr = s->native_ptr;
    }
    return ops_->get_local_z_order(ptr);
}

bool CocosBridge::set_global_z_order(ArkNodeHandle h, float global_z) {
    if (!ops_ || !std::isfinite(global_z)) return false;
    void* ptr = nullptr;
    {
        std::lock_guard lock(mutex_);
        auto* s = resolve_slot_locked(h);
        if (!s) return false;
        ptr = s->native_ptr;
    }
    ops_->set_global_z_order(ptr, global_z);
    return true;
}

std::optional<float> CocosBridge::get_global_z_order(ArkNodeHandle h) const {
    if (!ops_) return std::nullopt;
    void* ptr = nullptr;
    {
        std::lock_guard lock(mutex_);
        const auto* s = resolve_slot_locked(h);
        if (!s) return std::nullopt;
        ptr = s->native_ptr;
    }
    return ops_->get_global_z_order(ptr);
}

bool CocosBridge::set_sprite_blend_func(ArkNodeHandle h, uint32_t src, uint32_t dst) {
    if (!ops_) return false;
    void* ptr = nullptr;
    {
        std::lock_guard lock(mutex_);
        auto* s = resolve_slot_locked(h);
        if (!s) return false;
        ptr = s->native_ptr;
    }
    return ops_->set_sprite_blend_func(ptr, src, dst);
}

std::optional<std::array<uint32_t, 2>> CocosBridge::get_sprite_blend_func(ArkNodeHandle h) const {
    if (!ops_) return std::nullopt;
    void* ptr = nullptr;
    {
        std::lock_guard lock(mutex_);
        const auto* s = resolve_slot_locked(h);
        if (!s) return std::nullopt;
        ptr = s->native_ptr;
    }
    return ops_->get_sprite_blend_func(ptr);
}

bool CocosBridge::set_sprite_flipped(ArkNodeHandle h, bool flip_x, bool flip_y) {
    if (!ops_) return false;
    void* ptr = nullptr;
    {
        std::lock_guard lock(mutex_);
        auto* s = resolve_slot_locked(h);
        if (!s) return false;
        ptr = s->native_ptr;
    }
    return ops_->set_sprite_flipped(ptr, flip_x, flip_y);
}

bool CocosBridge::set_sprite_texture_rect(ArkNodeHandle h, float x, float y, float w, float h_rect) {
    if (!ops_ || !std::isfinite(x) || !std::isfinite(y) || !std::isfinite(w) || !std::isfinite(h_rect) ||
        w < 0.0f || h_rect < 0.0f) {
        return false;
    }
    void* ptr = nullptr;
    {
        std::lock_guard lock(mutex_);
        auto* s = resolve_slot_locked(h);
        if (!s) return false;
        ptr = s->native_ptr;
    }
    return ops_->set_sprite_texture_rect(ptr, x, y, w, h_rect);
}

bool CocosBridge::set_clipping_params(ArkNodeHandle h, bool inverted, float alpha_threshold) {
    if (!ops_ || !std::isfinite(alpha_threshold)) return false;
    void* ptr = nullptr;
    {
        std::lock_guard lock(mutex_);
        auto* s = resolve_slot_locked(h);
        if (!s) return false;
        ptr = s->native_ptr;
    }
    return ops_->set_clipping_params(ptr, inverted, alpha_threshold);
}

ArkNodeHandle CocosBridge::create_native_label(std::string_view mod_id,
                                               ArkNodeHandle parent,
                                               std::string_view text,
                                               std::string_view font_name,
                                               float font_size,
                                               int z_order) {
    if (!track_nodes(mod_id)) return kInvalidNodeHandle;
    if (!ops_) return kInvalidNodeHandle;
    void* parent_ptr = nullptr;
    void* scene_ptr = nullptr;
    {
        std::lock_guard lock(mutex_);
        auto* s = resolve_slot_locked(parent);
        if (!s) return kInvalidNodeHandle;
        parent_ptr = s->native_ptr;
        scene_ptr = s->owner_scene;
    }
    void* label = ops_->create_native_label(text, font_name, font_size > 0.0f ? font_size : 24.0f);
    if (!label) return kInvalidNodeHandle;
    ops_->add_child(parent_ptr, label, z_order);
    ArkNodeHandle h = kInvalidNodeHandle;
    {
        std::lock_guard lock(mutex_);
        h = alloc_handle_locked(label, scene_ptr, true, mod_id, parent);
    }
    if (!h) {
        ops_->remove_from_parent(label);
        return kInvalidNodeHandle;
    }
    notify_children_changed(parent);
    return h;
}

bool CocosBridge::set_camera_mask(ArkNodeHandle h, uint16_t mask, bool apply_children) {
    if (!ops_ || mask == 0) return false;
    void* ptr = nullptr;
    {
        std::lock_guard lock(mutex_);
        auto* s = resolve_slot_locked(h);
        if (!s) return false;
        ptr = s->native_ptr;
    }
    return ops_->set_camera_mask(ptr, mask, apply_children);
}

std::optional<uint16_t> CocosBridge::get_camera_mask(ArkNodeHandle h) const {
    if (!ops_) return std::nullopt;
    void* ptr = nullptr;
    {
        std::lock_guard lock(mutex_);
        const auto* s = resolve_slot_locked(h);
        if (!s) return std::nullopt;
        ptr = s->native_ptr;
    }
    return ops_->get_camera_mask(ptr);
}

bool CocosBridge::set_shader_float(ArkNodeHandle h, std::string_view uniform_name, float value) {
    if (!ops_) return false;
    void* ptr = nullptr;
    {
        std::lock_guard lock(mutex_);
        auto* s = resolve_slot_locked(h);
        if (!s) return false;
        ptr = s->native_ptr;
    }
    return ops_->set_shader_float(ptr, uniform_name, value);
}

void* CocosBridge::owner_scene_of(ArkNodeHandle h) const {
    std::lock_guard lock(mutex_);
    const auto* s = resolve_slot_locked(h);
    return s ? s->owner_scene : nullptr;
}

void* CocosBridge::raw_node_of(ArkNodeHandle h) const {
    std::lock_guard lock(mutex_);
    const auto* s = resolve_slot_locked(h);
    return s ? s->native_ptr : nullptr;
}

bool CocosBridge::is_owned_by_mod(ArkNodeHandle h) const {
    std::lock_guard lock(mutex_);
    const auto* s = resolve_slot_locked(h);
    return s ? s->owned_by_mod : false;
}

bool CocosBridge::is_owned_by_mod(ArkNodeHandle h, std::string_view mod_id) const {
    std::lock_guard lock(mutex_);
    const auto* slot = resolve_slot_locked(h);
    return slot && slot->owned_by_mod && !mod_id.empty() && slot->owner_mod_id == mod_id && core::same_owner(slot->owner);
}


ArkNodeHandle CocosBridge::create_label(std::string_view mod_id,
                                        ArkNodeHandle parent,
                                        std::string_view text,
                                        float font_scale,
                                        int z_order) {
    if (!track_nodes(mod_id)) return kInvalidNodeHandle;
    if (!ops_) return kInvalidNodeHandle;
    void* parent_ptr = nullptr;
    void* scene_ptr = nullptr;
    {
        std::lock_guard lock(mutex_);
        auto* s = resolve_slot_locked(parent);
        if (!s) return kInvalidNodeHandle;
        parent_ptr = s->native_ptr;
        scene_ptr = s->owner_scene;
    }

    void* lbl = ops_->create_label(text);
    if (!lbl) return kInvalidNodeHandle;
    ops_->add_child(parent_ptr, lbl, z_order);
    const uint16_t pmask = ops_->get_camera_mask(parent_ptr);
    if (pmask != 0 && pmask != 1) {
        ops_->set_camera_mask(lbl, pmask, true);
    }
    ops_->release_ref(lbl);
    if (font_scale > 0.01f && font_scale != 1.0f) {
        ops_->set_scale(lbl, font_scale, font_scale);
    }

    ArkNodeHandle h = kInvalidNodeHandle;
    {
        std::lock_guard lock(mutex_);
        h = alloc_handle_locked(lbl, scene_ptr, true, mod_id, parent);
    }
    if (!h) {
        ops_->remove_from_parent(lbl);
        return kInvalidNodeHandle;
    }
    notify_children_changed(parent);
    return h;
}

bool CocosBridge::set_text(ArkNodeHandle h, std::string_view text) {
    if (!ops_) return false;
    void* ptr = nullptr;
    {
        std::lock_guard lock(mutex_);
        auto* s = resolve_slot_locked(h);
        if (!s) return false;
        ptr = s->native_ptr;
    }
    return ops_->set_text(ptr, text);
}

bool CocosBridge::set_font(ArkNodeHandle h, std::string_view font_path, float raster_size) {
    if (!ops_ || font_path.empty()) return false;
    void* ptr = nullptr;
    {
        std::lock_guard lock(mutex_);
        auto* s = resolve_slot_locked(h);
        if (!s) return false;
        ptr = s->native_ptr;
    }
    return ops_->set_font(ptr, font_path, raster_size);
}

std::optional<std::string> CocosBridge::get_text(ArkNodeHandle h) const {
    void* node = raw_node_of(h);
    return ops_ && node ? ops_->get_text(node) : std::nullopt;
}

bool CocosBridge::set_sprite_texture(ArkNodeHandle h, std::string_view texture_path) {
    if (!ops_ || texture_path.empty()) return false;
    void* ptr = nullptr;
    std::string owner_mod_id;
    {
        std::lock_guard lock(mutex_);
        auto* s = resolve_slot_locked(h);
        if (!s) return false;
        ptr = s->native_ptr;
        owner_mod_id = s->owner_mod_id;
    }
    std::string tracked_path(texture_path);
    uint64_t est_bytes = 0;
    bool is_atlas_tex = false;
    if (const auto atlas_frame = find_sprite_frame(texture_path, owner_mod_id)) {
        if (!ops_->set_sprite_texture(ptr, atlas_frame->virtual_texture)) return false;
        (void)ops_->apply_sprite_atlas_frame(ptr, *atlas_frame);
        tracked_path = atlas_frame->virtual_texture;
        est_bytes = estimate_texture_bytes(atlas_frame->atlas_width, atlas_frame->atlas_height, tracked_path);
        is_atlas_tex = true;
    } else {
        if (!ops_->set_sprite_texture(ptr, texture_path)) return false;
        const Vec2f sz = ops_->get_content_size(ptr);
        est_bytes = estimate_texture_bytes(sz.x, sz.y, tracked_path);
    }
    bool need_purge = false;
    bool rejected = false;
    std::function<bool()> purge_cb;
    {
        std::lock_guard lock(mutex_);
        if (auto* s = resolve_slot_locked(h)) {
            if (!s->texture_key.empty()) {
                release_texture_ref_locked(s->texture_key);
                s->texture_key.clear();
            }
            s->texture_key = acquire_texture_ref_locked(owner_mod_id, tracked_path, est_bytes, is_atlas_tex,
                                                        /*add_ref=*/true, need_purge, &rejected);
        }
        if (need_purge) purge_cb = texture_purge_cb_;
    }
    if (need_purge && purge_cb) (void)purge_cb();
    return !rejected;
}

ArkNodeHandle CocosBridge::create_dialog_panel(std::string_view mod_id,
                                               ArkNodeHandle parent,
                                               std::string_view title,
                                               int z_order) {
    ArkNodeHandle panel = load_csb(mod_id, parent, "layouts/dialog/Dialog.csb", z_order);
    if (panel == kInvalidNodeHandle) return kInvalidNodeHandle;

    // Dialog.csb is authored for a 1280x720 coordinate frame with origin (0,0).
    // Center it within the live visible viewport so non-16:9 screens (e.g. 16:10 tablets,
    // ultrawide phones) never pin the dialog backdrop to the bottom-left corner.
    const VisibleRect vr = get_visible_rect();
    const auto sz = get_content_size(panel);
    const float pw = (sz && sz->x > 1.0f) ? sz->x : 1280.0f;
    const float ph = (sz && sz->y > 1.0f) ? sz->y : 720.0f;
    const auto anc = get_anchor(panel).value_or(Vec2f{0.0f, 0.0f});
    const float target_x = vr.origin_x + (vr.width - pw) * 0.5f + anc.x * pw;
    const float target_y = vr.origin_y + (vr.height - ph) * 0.5f + anc.y * ph;
    set_position(panel, target_x, target_y);

    ArkNodeHandle title_node = find_child(panel, "title");
    if (title_node == kInvalidNodeHandle) {
        ArkNodeHandle base = find_child(panel, "base");
        if (base != kInvalidNodeHandle) {
            title_node = find_child(base, "title");
        }
    }
    if (title_node != kInvalidNodeHandle) {
        set_text(title_node, title);
    }
    // Hide unused stock buttons on the donor dialog so custom rows stay crisp & clean
    for (const char* btn : {"button1", "button2", "button3", "button4"}) {
        ArkNodeHandle bh = find_child(panel, btn);
        if (bh != kInvalidNodeHandle) set_visible(bh, false);
    }
    return panel;
}

std::optional<Vec2f> CocosBridge::get_content_size(ArkNodeHandle h) const {
    if (!ops_) return std::nullopt;
    void* ptr = nullptr;
    {
        std::lock_guard lock(mutex_);
        const auto* s = resolve_slot_locked(h);
        if (!s) return std::nullopt;
        ptr = s->native_ptr;
    }
    return ops_->get_content_size(ptr);
}

std::optional<Vec2f> CocosBridge::get_anchor(ArkNodeHandle h) const {
    if (!ops_) return std::nullopt;
    void* ptr = nullptr;
    {
        std::lock_guard lock(mutex_);
        const auto* s = resolve_slot_locked(h);
        if (!s) return std::nullopt;
        ptr = s->native_ptr;
    }
    return ops_->get_anchor(ptr);
}

ArkNodeHandle CocosBridge::find_child_recursive(ArkNodeHandle parent,
                                                std::string_view name,
                                                int max_depth) {
    if (!ops_ || name.empty() || max_depth < 0) return kInvalidNodeHandle;
    void* start_ptr = nullptr;
    void* scene_ptr = nullptr;
    {
        std::lock_guard lock(mutex_);
        const auto* s = resolve_slot_locked(parent);
        if (!s) return kInvalidNodeHandle;
        start_ptr = s->native_ptr;
        scene_ptr = s->owner_scene;
    }

    // Fast path: direct child check first
    if (void* direct = ops_->get_child_by_name(start_ptr, name)) {
        return wrap_borrowed_node(direct, scene_ptr);
    }

    // BFS across descendants with cycle guard
    std::vector<std::pair<void*, int>> queue;
    queue.emplace_back(start_ptr, 0);
    for (size_t head = 0; head < queue.size() && head < 2048; ++head) {
        auto [cur, depth] = queue[head];
        if (depth >= max_depth) continue;
        auto children = ops_->get_children(cur);
        for (void* ch : children) {
            if (!ch) continue;
            if (ops_->get_name(ch) == name) {
                return wrap_borrowed_node(ch, scene_ptr);
            }
            if (void* hit = ops_->get_child_by_name(ch, name)) {
                return wrap_borrowed_node(hit, scene_ptr);
            }
            queue.emplace_back(ch, depth + 1);
        }
    }
    return kInvalidNodeHandle;
}

ArkNodeHandle CocosBridge::find_child_by_vtable(ArkNodeHandle parent, uintptr_t vtable_vaddr, int max_depth) {
    if (!ops_ || vtable_vaddr == 0) return kInvalidNodeHandle;
    void* start_ptr = nullptr;
    void* scene_ptr = nullptr;
    {
        std::lock_guard lock(mutex_);
        const auto* s = resolve_slot_locked(parent);
        if (!s) return kInvalidNodeHandle;
        start_ptr = s->native_ptr;
        scene_ptr = s->owner_scene;
    }

    std::vector<std::pair<void*, int>> queue;
    queue.reserve(64);
    queue.emplace_back(start_ptr, 0);
    for (size_t i = 0; i < queue.size() && i < 1024; ++i) {
        auto [cur, depth] = queue[i];
        if (depth >= max_depth) continue;
        for (void* ch : ops_->get_children(cur)) {
            if (!ch) continue;
            const uintptr_t vt = reinterpret_cast<uintptr_t>(core::ShadowVTableManager::canonical_vtable(ch));
            if (vt == vtable_vaddr) {
                return wrap_borrowed_node(ch, scene_ptr);
            }
            queue.emplace_back(ch, depth + 1);
        }
    }
    return kInvalidNodeHandle;
}

ArkNodeHandle CocosBridge::get_parent(ArkNodeHandle h) {
    if (!ops_) return kInvalidNodeHandle;
    void* ptr = nullptr;
    void* scene_ptr = nullptr;
    {
        std::lock_guard lock(mutex_);
        const auto* s = resolve_slot_locked(h);
        if (!s) return kInvalidNodeHandle;
        ptr = s->native_ptr;
        scene_ptr = s->owner_scene;
    }
    void* parent_ptr = ops_->get_parent(ptr);
    if (!parent_ptr) return kInvalidNodeHandle;
    return wrap_borrowed_node(parent_ptr, scene_ptr);
}

ArkNodeHandle CocosBridge::get_main_menu_customize_button(ArkNodeHandle main_menu_root) {
    void* node_ptr = nullptr;
    void* owner_scene = nullptr;
    {
        std::lock_guard lock(mutex_);
        const auto* s = resolve_slot_locked(main_menu_root);
        if (!s) return kInvalidNodeHandle;
        node_ptr = s->native_ptr;
        owner_scene = s->owner_scene;
    }
    if (!node_ptr || !owner_scene) return kInvalidNodeHandle;
    if (ops_ && !ops_->is_main_menu_scene(node_ptr)) return kInvalidNodeHandle;
    void* btn_ptr = bindings::MainMenuSceneView(node_ptr, bindings_.get()).customize_button().raw();
    if (!btn_ptr) return kInvalidNodeHandle;
    return wrap_borrowed_node(btn_ptr, owner_scene);
}

ArkNodeHandle CocosBridge::get_dialog_v2_content_container(ArkNodeHandle dialog_root) {
    if (!ops_) return kInvalidNodeHandle;
    void* root_ptr = nullptr;
    void* scene_ptr = nullptr;
    {
        std::lock_guard lock(mutex_);
        const auto* s = resolve_slot_locked(dialog_root);
        if (!s) return kInvalidNodeHandle;
        root_ptr = s->native_ptr;
        scene_ptr = s->owner_scene;
    }
    if (!root_ptr || !scene_ptr) return kInvalidNodeHandle;
    void* container_ptr = ops_->get_dialog_v2_content_node(root_ptr);
    if (!container_ptr) return kInvalidNodeHandle;
    return wrap_borrowed_node(container_ptr, scene_ptr);
}

FrameGeometrySnapshot CocosBridge::sample_viewport_snapshot_locked(uint64_t frame_id,
                                                                   uint64_t scene_generation) const {
    FrameGeometrySnapshot snap{};
    snap.frame_id = frame_id;
    snap.scene_generation = scene_generation;
    snap.viewport_generation = viewport_generation_;
    snap.geometry_revision = geometry_revision_;

    GlViewRawMetrics raw{};
    if (test_viewport_override_.has_value()) {
        raw = *test_viewport_override_;
    } else if (ops_) {
        raw = ops_->get_glview_metrics();
    }
    populate_viewport_from_glview_metrics(raw, snap);

    std::array<float, 4> insets{0.0f, 0.0f, 0.0f, 0.0f};
    if (test_safe_area_override_.has_value()) {
        insets = *test_safe_area_override_;
    } else if (safe_area_design_provider_) {
        insets = safe_area_design_provider_(snap.visible_width, snap.visible_height);
    }
    auto clean_inset = [](float v) noexcept -> float {
        return (std::isfinite(v) && v > 0.0f) ? v : 0.0f;
    };
    snap.safe_top = clean_inset(insets[0]);
    snap.safe_bottom = clean_inset(insets[1]);
    snap.safe_left = clean_inset(insets[2]);
    snap.safe_right = clean_inset(insets[3]);
    auto to_norm = [](float px, float dim) noexcept -> float {
        if (!(dim > 1.0f) || !(px > 0.0f)) return 0.0f;
        return std::min(px / dim, 0.45f);
    };
    snap.safe_norm_top = to_norm(snap.safe_top, snap.visible_height);
    snap.safe_norm_bottom = to_norm(snap.safe_bottom, snap.visible_height);
    snap.safe_norm_left = to_norm(snap.safe_left, snap.visible_width);
    snap.safe_norm_right = to_norm(snap.safe_right, snap.visible_width);
    return snap;
}

FrameGeometrySnapshot CocosBridge::frame_geometry_snapshot() const {
    std::lock_guard lock(geom_mutex_);
    if (has_sampled_geom_ && sampled_geom_frame_ != 0) {
        return frame_geometry_;
    }
    return sample_viewport_snapshot_locked(frame_geometry_.frame_id, frame_geometry_.scene_generation);
}

bool CocosBridge::refresh_frame_geometry(uint64_t frame_id,
                                         uint64_t scene_generation,
                                         FrameGeometrySnapshot* out_changed,
                                         uint64_t* out_prev_viewport_generation) {
    SafeAreaDesignProvider safe_fn;
    std::optional<GlViewRawMetrics> vp_override;
    std::optional<std::array<float, 4>> safe_override;
    {
        std::lock_guard lock(geom_mutex_);
        safe_fn = safe_area_design_provider_;
        vp_override = test_viewport_override_;
        safe_override = test_safe_area_override_;
    }
    // Sample outside lock so any platform/ops provider never deadlocks with geom_mutex_
    FrameGeometrySnapshot next{};
    next.frame_id = frame_id;
    next.scene_generation = scene_generation;
    GlViewRawMetrics raw{};
    if (vp_override.has_value()) {
        raw = *vp_override;
    } else if (ops_) {
        raw = ops_->get_glview_metrics();
    }
    populate_viewport_from_glview_metrics(raw, next);
    std::array<float, 4> insets{0.0f, 0.0f, 0.0f, 0.0f};
    if (safe_override.has_value()) {
        insets = *safe_override;
    } else if (safe_fn) {
        insets = safe_fn(next.visible_width, next.visible_height);
    }
    auto clean_inset = [](float v) noexcept -> float {
        return (std::isfinite(v) && v > 0.0f) ? v : 0.0f;
    };
    next.safe_top = clean_inset(insets[0]);
    next.safe_bottom = clean_inset(insets[1]);
    next.safe_left = clean_inset(insets[2]);
    next.safe_right = clean_inset(insets[3]);
    auto to_norm = [](float px, float dim) noexcept -> float {
        if (!(dim > 1.0f) || !(px > 0.0f)) return 0.0f;
        return std::min(px / dim, 0.45f);
    };
    next.safe_norm_top = to_norm(next.safe_top, next.visible_height);
    next.safe_norm_bottom = to_norm(next.safe_bottom, next.visible_height);
    next.safe_norm_left = to_norm(next.safe_left, next.visible_width);
    next.safe_norm_right = to_norm(next.safe_right, next.visible_width);

    std::lock_guard lock(geom_mutex_);
    const bool vp_changed = has_sampled_geom_ && !frame_geometry_.viewport_metrics_equal(next);
    const bool scene_changed = has_sampled_geom_ && frame_geometry_.scene_generation != scene_generation;
    const uint64_t prev_vp_gen = viewport_generation_;
    if (vp_changed) {
        ++viewport_generation_;
        ++geometry_revision_;
    } else if (scene_changed || !has_sampled_geom_) {
        ++geometry_revision_;
    }
    next.viewport_generation = viewport_generation_;
    next.geometry_revision = geometry_revision_;
    frame_geometry_ = next;
    sampled_geom_frame_ = frame_id;
    has_sampled_geom_ = true;
    if (vp_changed) {
        if (out_changed) *out_changed = next;
        if (out_prev_viewport_generation) *out_prev_viewport_generation = prev_vp_gen;
    }
    return vp_changed;
}

void CocosBridge::set_safe_area_design_provider(SafeAreaDesignProvider provider) {
    std::lock_guard lock(geom_mutex_);
    safe_area_design_provider_ = std::move(provider);
}

void CocosBridge::set_viewport_metrics_for_test(std::optional<GlViewRawMetrics> metrics,
                                                std::optional<std::array<float, 4>> safe_insets_design) {
    std::lock_guard lock(geom_mutex_);
    test_viewport_override_ = metrics;
    test_safe_area_override_ = safe_insets_design;
    sampled_geom_frame_ = 0;
}

Vec2f CocosBridge::get_visible_size() const {
    {
        std::lock_guard lock(geom_mutex_);
        if (test_viewport_override_.has_value() || (has_sampled_geom_ && sampled_geom_frame_ != 0)) {
            const auto snap = (has_sampled_geom_ && sampled_geom_frame_ != 0)
                                  ? frame_geometry_
                                  : sample_viewport_snapshot_locked(frame_geometry_.frame_id,
                                                                    frame_geometry_.scene_generation);
            return Vec2f{snap.visible_width, snap.visible_height};
        }
    }
    return ops_ ? ops_->get_visible_size() : Vec2f{1280.0f, 720.0f};
}

Vec2f CocosBridge::get_win_size() const {
    {
        std::lock_guard lock(geom_mutex_);
        if (test_viewport_override_.has_value() || (has_sampled_geom_ && sampled_geom_frame_ != 0)) {
            const auto snap = (has_sampled_geom_ && sampled_geom_frame_ != 0)
                                  ? frame_geometry_
                                  : sample_viewport_snapshot_locked(frame_geometry_.frame_id,
                                                                    frame_geometry_.scene_generation);
            return Vec2f{snap.design_width, snap.design_height};
        }
    }
    return ops_ ? ops_->get_win_size() : Vec2f{1280.0f, 720.0f};
}

VisibleRect CocosBridge::get_visible_rect() const {
    {
        std::lock_guard lock(geom_mutex_);
        if (test_viewport_override_.has_value() || (has_sampled_geom_ && sampled_geom_frame_ != 0)) {
            const auto snap = (has_sampled_geom_ && sampled_geom_frame_ != 0)
                                  ? frame_geometry_
                                  : sample_viewport_snapshot_locked(frame_geometry_.frame_id,
                                                                    frame_geometry_.scene_generation);
            return VisibleRect{snap.visible_origin_x, snap.visible_origin_y, snap.visible_width, snap.visible_height};
        }
    }
    return ops_ ? ops_->get_visible_rect() : VisibleRect{0.0f, 0.0f, 1280.0f, 720.0f};
}

bool CocosBridge::play_ui_sfx(int sfx_id) const {
    return ops_ && ops_->play_sfx(sfx_id);
}

namespace {
// Project the content-box center and its two half axes through the entire
// transform chain. Keeping the axes preserves rotation, reflections and the
// shear induced by nested non-uniform scales.
struct DesignBox {
    Vec2f center, x_axis, y_axis;
};

std::optional<DesignBox> design_box(INodeOps* ops, void* node) {
    if (!ops || !node) return std::nullopt;
    const auto content = ops->get_content_size(node);
    DesignBox box{{content.x / 2, content.y / 2}, {content.x / 2, 0}, {0, content.y / 2}};
    for (int depth = 0; node; node = ops->get_parent(node)) {
        if (++depth > 64) return std::nullopt;
        const auto pos = ops->get_position(node);
        const auto scale = ops->get_scale(node);
        const auto size = ops->get_content_size(node);
        const auto anchor = ops->get_anchor(node);
        const Vec2f pivot{size.x * anchor.x, size.y * anchor.y};
        const float angle = -ops->get_rotation(node) * 0.01745329252f;
        const float c = std::cos(angle), s = std::sin(angle);
        auto transform = [&](Vec2f v) -> Vec2f {
            return {c * scale.x * v.x - s * scale.y * v.y, s * scale.x * v.x + c * scale.y * v.y};
        };
        box.center = transform({box.center.x - pivot.x, box.center.y - pivot.y});
        const bool ignore = ops->is_ignore_anchor_point(node);
        box.center.x += pos.x + (ignore ? pivot.x : 0);
        box.center.y += pos.y + (ignore ? pivot.y : 0);
        box.x_axis = transform(box.x_axis);
        box.y_axis = transform(box.y_axis);
    }
    return box;
}
} // namespace

std::optional<NodeBounds> CocosBridge::get_design_bounds(ArkNodeHandle h) const {
    const auto box = design_box(ops_.get(), raw_node_of(h));
    if (!box) return std::nullopt;
    return NodeBounds{box->center.x, box->center.y,
                      2 * (std::abs(box->x_axis.x) + std::abs(box->y_axis.x)),
                      2 * (std::abs(box->x_axis.y) + std::abs(box->y_axis.y))};
}

bool CocosBridge::contains_design_point(ArkNodeHandle h, float x, float y) const {
    const auto box = design_box(ops_.get(), raw_node_of(h));
    if (!box) return false;
    const Vec2f p{x - box->center.x, y - box->center.y};
    auto cross = [](Vec2f a, Vec2f b) { return a.x * b.y - a.y * b.x; };
    const float det = std::abs(cross(box->x_axis, box->y_axis));
    return det > 1e-6f && std::abs(cross(p, box->y_axis)) <= det &&
           std::abs(cross(box->x_axis, p)) <= det;
}

bool CocosBridge::size_sprite(ArkNodeHandle h, float target_w, float target_h) {
    auto sz = get_content_size(h);
    if (!sz) return false;
    const float sx = (sz->x > 0.5f) ? (target_w / sz->x) : 1.0f;
    const float sy = (sz->y > 0.5f) ? (target_h / sz->y) : 1.0f;
    return set_scale(h, sx, sy);
}


} // namespace ark::runtime
