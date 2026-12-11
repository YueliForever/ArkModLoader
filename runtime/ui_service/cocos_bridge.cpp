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

namespace {
class NativeClickRegistry {
public:
    static NativeClickRegistry& instance() {
        static NativeClickRegistry reg;
        return reg;
    }

    uint64_t add(std::function<void()> cb) {
        std::lock_guard lock(mu_);
        const uint64_t id = next_id_++;
        cbs_.emplace(id, std::move(cb));
        return id;
    }

    void remove(uint64_t id) {
        if (id == 0) return;
        std::lock_guard lock(mu_);
        cbs_.erase(id);
    }

    static void dispatch(uint64_t id) {
        std::function<void()> fn;
        {
            auto& reg = instance();
            std::lock_guard lock(reg.mu_);
            auto it = reg.cbs_.find(id);
            if (it == reg.cbs_.end()) return;
            fn = it->second;
        }
        if (fn) fn();
    }

private:
    std::mutex mu_;
    uint64_t next_id_ = 1;
    std::unordered_map<uint64_t, std::function<void()>> cbs_;
};

constexpr ArkNodeHandle make_handle(uint32_t gen, uint32_t idx) noexcept {
    return (static_cast<uint64_t>(gen) << 32) | static_cast<uint64_t>(idx + 1u);
}

constexpr uint32_t handle_gen(ArkNodeHandle h) noexcept {
    return static_cast<uint32_t>(h >> 32);
}

void*& current_init_scene_slot() noexcept {
    static thread_local void* scene = nullptr;
    return scene;
}

} // namespace

CocosBridge::CocosBridge(std::unique_ptr<INodeOps> ops, core::ILogger* logger)
    : ops_(std::move(ops)), logger_(logger) {}

CocosBridge::~CocosBridge() {
    for (auto& slot : slots_) {
        if (slot.alive) {
            if (slot.native_click_id != 0) {
                NativeClickRegistry::instance().remove(slot.native_click_id);
                slot.native_click_id = 0;
            }
            if (slot.retained && ops_) ops_->release_ref(slot.native_ptr);
        }
    }
}

ArkNodeHandle CocosBridge::alloc_handle_locked(void* native_ptr,
                                               void* owner_scene,
                                               bool owned_by_mod,
                                               std::string_view mod_id,
                                               ArkNodeHandle parent_handle,
                                               bool persistent) {
    if (!native_ptr) return kInvalidNodeHandle;
    if (!persistent && parent_handle != kInvalidNodeHandle) {
        if (const auto* ps = resolve_slot_locked(parent_handle); ps && ps->persistent) {
            persistent = true;
        }
    }
    if (persistent) {
        owner_scene = nullptr;
    }
    // The stock parent may remove a Mod node before its scene exit or Mod teardown.
    const bool retained = owned_by_mod && ops_ && ops_->retain_ref(native_ptr);
    for (uint32_t i = 0; i < slots_.size(); ++i) {
        if (!slots_[i].alive) {
            slots_[i].alive = true;
            slots_[i].owned_by_mod = owned_by_mod;
            slots_[i].retained = retained;
            slots_[i].persistent = persistent;
            slots_[i].native_ptr = native_ptr;
            slots_[i].owner_scene = owner_scene;
            slots_[i].parent_handle = parent_handle;
            slots_[i].owner_mod_id = std::string(mod_id);
            slots_[i].click_owner_mod_id.clear();
            slots_[i].texture_key.clear();
            slots_[i].native_click_id = 0;
            slots_[i].is_draw_node = false;
            if (on_node_wrapped_) on_node_wrapped_(native_ptr);
            return make_handle(slots_[i].generation, i);
        }
    }
    Slot s;
    s.generation = 1;
    s.alive = true;
    s.owned_by_mod = owned_by_mod;
    s.retained = retained;
    s.persistent = persistent;
    s.native_ptr = native_ptr;
    s.owner_scene = owner_scene;
    s.parent_handle = parent_handle;
    s.owner_mod_id = std::string(mod_id);
    s.native_click_id = 0;
    s.is_draw_node = false;
    const uint32_t idx = static_cast<uint32_t>(slots_.size());
    slots_.push_back(std::move(s));
    if (on_node_wrapped_) on_node_wrapped_(native_ptr);
    return make_handle(1, idx);
}

CocosBridge::Slot* CocosBridge::resolve_slot_locked(ArkNodeHandle h) {
    if (h == kInvalidNodeHandle) return nullptr;
    const uint32_t raw_idx = static_cast<uint32_t>(h & 0xFFFFFFFFull);
    if (raw_idx == 0) return nullptr;
    const uint32_t idx = raw_idx - 1u;
    if (idx >= slots_.size()) return nullptr;
    Slot& s = slots_[idx];
    if (!s.alive || s.generation != handle_gen(h) || !s.native_ptr) return nullptr;
    return &s;
}

const CocosBridge::Slot* CocosBridge::resolve_slot_locked(ArkNodeHandle h) const {
    if (h == kInvalidNodeHandle) return nullptr;
    const uint32_t raw_idx = static_cast<uint32_t>(h & 0xFFFFFFFFull);
    if (raw_idx == 0) return nullptr;
    const uint32_t idx = raw_idx - 1u;
    if (idx >= slots_.size()) return nullptr;
    const Slot& s = slots_[idx];
    if (!s.alive || s.generation != handle_gen(h) || !s.native_ptr) return nullptr;
    return &s;
}

ArkNodeHandle CocosBridge::register_scene_root(void* scene_ptr, std::string_view /*scene_name*/) {
    std::lock_guard lock(mutex_);
    return alloc_handle_locked(scene_ptr, scene_ptr, false, "");
}

ArkNodeHandle CocosBridge::wrap_borrowed_node(void* native_ptr, void* owner_scene) {
    if (!native_ptr || !owner_scene) return kInvalidNodeHandle;
    std::lock_guard lock(mutex_);
    for (uint32_t i = 0; i < slots_.size(); ++i) {
        const auto& s = slots_[i];
        if (s.alive && s.native_ptr == native_ptr && s.owner_scene == owner_scene) {
            return make_handle(s.generation, i);
        }
    }
    return alloc_handle_locked(native_ptr, owner_scene, false, "");
}

ArkNodeHandle CocosBridge::wrap_mod_node(std::string_view mod_id,
                                         void* native_ptr,
                                         void* owner_scene,
                                         ArkNodeHandle parent_handle) {
    if (!native_ptr) return kInvalidNodeHandle;
    ArkNodeHandle h = kInvalidNodeHandle;
    {
        std::lock_guard lock(mutex_);
        bool parent_persistent = false;
        if (parent_handle != kInvalidNodeHandle) {
            if (const auto* ps = resolve_slot_locked(parent_handle); ps && ps->persistent) {
                parent_persistent = true;
            }
        }
        if (!owner_scene && !parent_persistent) return kInvalidNodeHandle;
        h = alloc_handle_locked(native_ptr, owner_scene, true, mod_id, parent_handle, parent_persistent);
    }
    if (parent_handle != kInvalidNodeHandle) {
        notify_children_changed(parent_handle);
    }
    return h;
}

bool CocosBridge::attach_widget_click(std::string_view mod_id,
                                      ArkNodeHandle widget_handle,
                                      std::function<void()> on_click) {
    if (!ops_ || !on_click) return false;
    void* raw = nullptr;
    uint64_t prev_cb_id = 0;
    {
        std::lock_guard lock(mutex_);
        auto* s = resolve_slot_locked(widget_handle);
        if (!s) return false;
        raw = s->native_ptr;
        prev_cb_id = s->native_click_id;
    }
    const uint64_t cb_id = NativeClickRegistry::instance().add(std::move(on_click));
    if (!ops_->set_ui_button_click_callback(raw, cb_id, &NativeClickRegistry::dispatch)) {
        NativeClickRegistry::instance().remove(cb_id);
        return false;
    }
    if (prev_cb_id != 0) {
        NativeClickRegistry::instance().remove(prev_cb_id);
    }
    std::lock_guard lock(mutex_);
    if (auto* s = resolve_slot_locked(widget_handle)) {
        s->native_click_id = cb_id;
        s->click_owner_mod_id = std::string(mod_id);
    }
    return true;
}

ArkNodeHandle CocosBridge::find_child(ArkNodeHandle parent, std::string_view name) {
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

    void* child = ops_->get_child_by_name(parent_ptr, name);
    if (!child) return kInvalidNodeHandle;

    std::lock_guard lock(mutex_);
    for (uint32_t i = 0; i < slots_.size(); ++i) {
        const auto& existing = slots_[i];
        if (existing.alive && existing.native_ptr == child && existing.owner_scene == scene_ptr) {
            return make_handle(existing.generation, i);
        }
    }
    return alloc_handle_locked(child, scene_ptr, false, "", parent);
}

std::vector<ArkNodeHandle> CocosBridge::get_children(ArkNodeHandle parent) {
    std::vector<ArkNodeHandle> out;
    if (!ops_) return out;
    void* parent_ptr = nullptr;
    void* scene_ptr = nullptr;
    {
        std::lock_guard lock(mutex_);
        auto* s = resolve_slot_locked(parent);
        if (!s) return out;
        parent_ptr = s->native_ptr;
        scene_ptr = s->owner_scene;
    }
    auto children = ops_->get_children(parent_ptr);
    out.reserve(children.size());
    for (void* c : children) {
        if (c) out.push_back(wrap_borrowed_node(c, scene_ptr));
    }
    return out;
}

ArkNodeHandle CocosBridge::create_sprite(std::string_view mod_id,
                                         ArkNodeHandle parent,
                                         std::string_view texture_path,
                                         int z_order) {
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

    void* sp = nullptr;
    std::string tracked_path(texture_path);
    uint64_t est_bytes = 0;
    bool is_atlas_tex = false;
    if (const auto atlas_frame = find_sprite_frame(texture_path, mod_id)) {
        sp = ops_->create_sprite(atlas_frame->virtual_texture);
        if (sp) {
            (void)ops_->apply_sprite_atlas_frame(sp, *atlas_frame);
            tracked_path = atlas_frame->virtual_texture;
            est_bytes = estimate_texture_bytes(atlas_frame->atlas_width, atlas_frame->atlas_height, tracked_path);
            is_atlas_tex = true;
        }
    }
    if (!sp) {
        sp = ops_->create_sprite(texture_path);
    }
    if (!sp) return kInvalidNodeHandle;
    if (!is_atlas_tex) {
        const Vec2f sz = ops_->get_content_size(sp);
        est_bytes = estimate_texture_bytes(sz.x, sz.y, tracked_path);
    }
    ops_->add_child(parent_ptr, sp, z_order);
    const uint16_t pmask = ops_->get_camera_mask(parent_ptr);
    if (pmask != 0 && pmask != 1) {
        ops_->set_camera_mask(sp, pmask, true);
    }

    ArkNodeHandle h = kInvalidNodeHandle;
    bool need_purge = false;
    std::function<bool()> purge_cb;
    {
        std::lock_guard lock(mutex_);
        h = alloc_handle_locked(sp, scene_ptr, true, mod_id, parent);
        if (auto* s = resolve_slot_locked(h); s && !tracked_path.empty()) {
            s->texture_key = acquire_texture_ref_locked(mod_id, tracked_path, est_bytes, is_atlas_tex,
                                                        /*add_ref=*/true, need_purge);
        }
        if (need_purge) purge_cb = texture_purge_cb_;
    }
    if (need_purge && purge_cb) (void)purge_cb();
    notify_children_changed(parent);
    return h;
}

size_t CocosBridge::register_mod_spritesheets(std::string_view mod_id, std::string_view asset_root) {
    if (mod_id.empty()) return 0;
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
        std::erase_if(sprite_frames_, [&](const auto& entry) { return entry.second.mod_id == mod_id; });
        for (auto it = tracked_textures_.begin(); it != tracked_textures_.end();) {
            if (it->second.mod_id == mod_id && it->second.is_atlas) {
                if (it->second.active_refs == 0) {
                    it = tracked_textures_.erase(it);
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

ArkNodeHandle CocosBridge::create_native_button(std::string_view mod_id,
                                                ArkNodeHandle parent,
                                                std::string_view normal_tex,
                                                std::string_view pressed_tex,
                                                int z_order,
                                                std::function<void()> on_click) {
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

    void* btn = ops_->create_ui_button(normal_tex, pressed_tex);
    if (!btn) return kInvalidNodeHandle;

    uint64_t cb_id = 0;
    if (on_click) {
        cb_id = NativeClickRegistry::instance().add([this, cb = std::move(on_click)]() {
            play_ui_sfx(bindings::AudioConstants::kDefaultClickSfxId);
            cb();
        });
        if (!ops_->set_ui_button_click_callback(btn, cb_id, &NativeClickRegistry::dispatch)) {
            NativeClickRegistry::instance().remove(cb_id);
            cb_id = 0;
        }
    }

    ops_->add_child(parent_ptr, btn, z_order);

    ArkNodeHandle h = kInvalidNodeHandle;
    {
        std::lock_guard lock(mutex_);
        h = alloc_handle_locked(btn, scene_ptr, true, mod_id, parent);
        if (auto* s = resolve_slot_locked(h)) {
            s->native_click_id = cb_id;
        }
    }
    notify_children_changed(parent);
    return h;
}

ArkNodeHandle CocosBridge::load_csb(std::string_view mod_id,
                                    ArkNodeHandle parent,
                                    std::string_view csb_path,
                                    int z_order) {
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
    notify_children_changed(parent);
    return h;
}

ArkNodeHandle CocosBridge::create_custom_bar(std::string_view mod_id,
                                             ArkNodeHandle parent,
                                             std::string_view bg_texture,
                                             std::string_view fill_texture,
                                             float width,
                                             float height,
                                             bool horizontal,
                                             int z_order) {
    ArkNodeHandle root = create_sprite(mod_id, parent, bg_texture, z_order);
    if (root == kInvalidNodeHandle) return kInvalidNodeHandle;
    set_content_size(root, width, height);

    ArkNodeHandle fill = create_sprite(mod_id, root, fill_texture, 1);
    if (fill == kInvalidNodeHandle) {
        remove_node(root);
        return kInvalidNodeHandle;
    }
    set_content_size(fill, width, height);
    if (horizontal) {
        set_anchor(fill, 0.0f, 0.5f);
        set_position(fill, 0.0f, height * 0.5f);
    } else {
        set_anchor(fill, 0.5f, 0.0f);
        set_position(fill, width * 0.5f, 0.0f);
    }

    {
        std::lock_guard lock(mutex_);
        bars_.insert_or_assign(root, CustomBarInfo{root, fill, 1.0f, 1.0f, horizontal, 1.0f});
    }
    set_bar_progress(root, 0.0f);
    return root;
}

bool CocosBridge::set_bar_progress(ArkNodeHandle bar_root, float progress_0_to_1) {
    const float clamped = std::clamp(progress_0_to_1, 0.0f, 1.0f);
    ArkNodeHandle fill = kInvalidNodeHandle;
    bool horiz = true;
    float bx = 1.0f, by = 1.0f;
    {
        std::lock_guard lock(mutex_);
        if (!resolve_slot_locked(bar_root)) return false;
        auto it = bars_.find(bar_root);
        if (it == bars_.end()) return false;
        it->second.progress = clamped;
        fill = it->second.fill;
        horiz = it->second.horizontal;
        bx = it->second.base_fill_scale_x;
        by = it->second.base_fill_scale_y;
    }
    return set_scale(fill, horiz ? bx * clamped : bx, horiz ? by : by * clamped);
}

std::optional<float> CocosBridge::get_bar_progress(ArkNodeHandle bar_root) const {
    std::lock_guard lock(mutex_);
    if (!resolve_slot_locked(bar_root)) return std::nullopt;
    auto it = bars_.find(bar_root);
    if (it == bars_.end()) return std::nullopt;
    return it->second.progress;
}

bool CocosBridge::is_valid(ArkNodeHandle h) const {
    std::lock_guard lock(mutex_);
    return resolve_slot_locked(h) != nullptr;
}

bool CocosBridge::remove_node(ArkNodeHandle h) {
    return retire_node_tree(h, true);
}

bool CocosBridge::invalidate_node_tree(ArkNodeHandle h) {
    return retire_node_tree(h, false);
}

bool CocosBridge::retire_node_tree(ArkNodeHandle h, bool detach_native) {
    if (!ops_) return false;
    void* ptr = nullptr;
    ArkNodeHandle former_parent = kInvalidNodeHandle;
    {
        std::lock_guard lock(mutex_);
        auto* s = resolve_slot_locked(h);
        if (!s) return false;
        ptr = s->native_ptr;
        former_parent = s->parent_handle;
    }

    // Collect EVERY native descendant BEFORE Cocos removeFromParent() releases the subtree!
    std::unordered_set<void*> dead_ptrs;
    std::vector<void*> bfs;
    if (ptr) {
        dead_ptrs.insert(ptr);
        bfs.push_back(ptr);
    }
    for (size_t q = 0; q < bfs.size() && dead_ptrs.size() < 4096; ++q) {
        auto children = ops_->get_children(bfs[q]);
        for (void* c : children) {
            if (c && dead_ptrs.insert(c).second) {
                bfs.push_back(c);
            }
        }
    }

    std::vector<uint64_t> click_ids;
    std::vector<void*> to_release;
    std::vector<std::pair<ArkNodeHandle, void*>> invalidated_pairs;
    NodeInvalidatedCallback inv_cb;
    {
        std::lock_guard lock(mutex_);
        inv_cb = on_node_invalidated_;
        // Transitive closure of managed child handles via parent_handle (even if mock get_children is empty)
        std::unordered_set<ArkNodeHandle> dead_handles;
        dead_handles.insert(h);
        bool expanded = true;
        while (expanded) {
            expanded = false;
            for (uint32_t i = 0; i < slots_.size(); ++i) {
                const Slot& s = slots_[i];
                if (!s.alive) continue;
                const ArkNodeHandle sh = make_handle(s.generation, i);
                if (dead_handles.count(sh) > 0) continue;
                if (dead_handles.count(s.parent_handle) > 0 ||
                    (s.native_ptr && dead_ptrs.count(s.native_ptr) > 0)) {
                    dead_handles.insert(sh);
                    if (s.native_ptr) dead_ptrs.insert(s.native_ptr);
                    expanded = true;
                }
            }
        }

        // Atomically invalidate `h` AND every descendant slot before touching Cocos memory
        for (uint32_t i = 0; i < slots_.size(); ++i) {
            Slot& s = slots_[i];
            if (!s.alive) continue;
            const ArkNodeHandle sh = make_handle(s.generation, i);
            if (dead_handles.count(sh) > 0 || (s.native_ptr && dead_ptrs.count(s.native_ptr) > 0)) {
                bars_.erase(sh);
                sliders_.erase(sh);
                persistent_overlays_.erase(
                    std::remove_if(persistent_overlays_.begin(), persistent_overlays_.end(),
                                   [sh](const PersistentOverlayEntry& e) { return e.handle == sh; }),
                    persistent_overlays_.end());
                if (s.native_click_id != 0) {
                    click_ids.push_back(s.native_click_id);
                    s.native_click_id = 0;
                }
                if (s.retained) to_release.push_back(s.native_ptr);
                if (!s.texture_key.empty()) {
                    release_texture_ref_locked(s.texture_key);
                    s.texture_key.clear();
                }
                invalidated_pairs.emplace_back(sh, s.native_ptr);
                s.alive = false;
                s.persistent = false;
                s.native_ptr = nullptr;
                s.owner_scene = nullptr;
                s.parent_handle = kInvalidNodeHandle;
                s.owner_mod_id.clear();
                s.click_owner_mod_id.clear();
                s.is_draw_node = false;
                ++s.generation;
            }
        }
    }

    for (uint64_t cid : click_ids) {
        NativeClickRegistry::instance().remove(cid);
    }
    if (ptr && detach_native) {
        ops_->remove_from_parent(ptr);
    }
    for (void* retained : to_release) ops_->release_ref(retained);
    if (inv_cb) {
        for (const auto& [dead_h, dead_raw] : invalidated_pairs) {
            inv_cb(dead_h, dead_raw);
        }
    }
    if (detach_native && former_parent != kInvalidNodeHandle) {
        notify_children_changed(former_parent);
    }
    return true;
}

void CocosBridge::invalidate_children_of(ArkNodeHandle parent) {
    if (!ops_) return;
    void* parent_ptr = nullptr;
    {
        std::lock_guard lock(mutex_);
        auto* s = resolve_slot_locked(parent);
        if (!s) return;
        parent_ptr = s->native_ptr;
    }
    if (!parent_ptr) return;
    std::vector<ArkNodeHandle> child_handles;
    const auto raw_children = ops_->get_children(parent_ptr);
    std::unordered_set<void*> raw_set(raw_children.begin(), raw_children.end());
    {
        std::lock_guard lock(mutex_);
        for (uint32_t i = 0; i < slots_.size(); ++i) {
            const Slot& s = slots_[i];
            if (!s.alive) continue;
            if (s.parent_handle == parent || (s.native_ptr && raw_set.count(s.native_ptr) > 0)) {
                child_handles.push_back(make_handle(s.generation, i));
            }
        }
    }
    for (ArkNodeHandle ch : child_handles) {
        (void)retire_node_tree(ch, false);
    }
}

void CocosBridge::invalidate_raw_node(void* raw_node) {
    if (!raw_node) return;
    std::vector<ArkNodeHandle> matches;
    {
        std::lock_guard lock(mutex_);
        for (uint32_t i = 0; i < slots_.size(); ++i) {
            const Slot& s = slots_[i];
            if (s.alive && s.native_ptr == raw_node) {
                matches.push_back(make_handle(s.generation, i));
            }
        }
    }
    for (ArkNodeHandle h : matches) {
        (void)retire_node_tree(h, false);
    }
}

void CocosBridge::on_native_node_destroyed(void* raw_node) {
    std::vector<ArkNodeHandle> handles;
    std::vector<uint64_t> click_ids;
    NodeInvalidatedCallback callback;
    {
        std::lock_guard lock(mutex_);
        callback = on_node_invalidated_;
        for (uint32_t i = 0; i < slots_.size(); ++i) {
            auto& slot = slots_[i];
            if (!slot.alive || slot.native_ptr != raw_node) continue;
            const auto handle = make_handle(slot.generation, i);
            handles.push_back(handle);
            if (slot.native_click_id) click_ids.push_back(slot.native_click_id);
            bars_.erase(handle);
            sliders_.erase(handle);
            std::erase_if(persistent_overlays_, [handle](const auto& entry) { return entry.handle == handle; });
            const auto next_generation = slot.generation + 1;
            slot = {};
            slot.generation = next_generation;
        }
    }
    for (const auto id : click_ids) NativeClickRegistry::instance().remove(id);
    if (callback) {
        for (auto handle : handles) callback(handle, raw_node);
    }
}

bool CocosBridge::update_parent_handle(ArkNodeHandle node, ArkNodeHandle new_parent) {
    ArkNodeHandle old_parent = kInvalidNodeHandle;
    {
        std::lock_guard lock(mutex_);
        auto* n = resolve_slot_locked(node);
        auto* p = resolve_slot_locked(new_parent);
        if (!n || !p) return false;
        old_parent = n->parent_handle;
        n->parent_handle = new_parent;
        if (p->owner_scene) n->owner_scene = p->owner_scene;
    }
    if (old_parent != kInvalidNodeHandle && old_parent != new_parent) {
        notify_children_changed(old_parent);
    }
    notify_children_changed(new_parent);
    return true;
}

void CocosBridge::set_children_changed_callback(ChildrenChangedCallback cb) {
    std::lock_guard lock(mutex_);
    on_children_changed_ = std::move(cb);
}

std::vector<void*> CocosBridge::live_nodes() const {
    std::lock_guard lock(mutex_);
    std::vector<void*> result;
    for (const auto& slot : slots_) {
        if (slot.alive && slot.native_ptr) result.push_back(slot.native_ptr);
    }
    return result;
}

void CocosBridge::set_node_wrapped_callback(std::function<void(void*)> cb) {
    std::lock_guard lock(mutex_);
    on_node_wrapped_ = std::move(cb);
}

void CocosBridge::set_node_invalidated_callback(NodeInvalidatedCallback cb) {
    std::lock_guard lock(mutex_);
    on_node_invalidated_ = std::move(cb);
}

void CocosBridge::notify_children_changed(ArkNodeHandle parent) {
    if (parent == kInvalidNodeHandle) return;
    ChildrenChangedCallback cb;
    {
        std::lock_guard lock(mutex_);
        cb = on_children_changed_;
    }
    if (cb) cb(parent);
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
    return slot && slot->owned_by_mod && !mod_id.empty() && slot->owner_mod_id == mod_id;
}

size_t CocosBridge::cleanup_scene(void* scene_ptr, bool detach_from_parent) {
    if (!scene_ptr) return 0;
    std::vector<void*> to_detach;
    std::vector<void*> to_release;
    std::vector<uint64_t> click_ids;
    std::vector<std::pair<ArkNodeHandle, void*>> invalidated;
    NodeInvalidatedCallback inv_cb;
    bool released_any_tex = false;
    std::function<bool()> purge_cb;

    {
        std::lock_guard lock(mutex_);
        inv_cb = on_node_invalidated_;
        if (active_scene_ptr_ == scene_ptr) {
            active_scene_ptr_ = nullptr;
            active_scene_root_ = kInvalidNodeHandle;
        }
        for (auto& ov : persistent_overlays_) {
            if (ov.attached_scene == scene_ptr) {
                if (const auto* ps = resolve_slot_locked(ov.handle); ps && ps->native_ptr && detach_from_parent) {
                    to_detach.push_back(ps->native_ptr);
                }
                ov.attached_scene = nullptr;
            }
        }
        std::unordered_set<ArkNodeHandle> mod_handles;
        for (uint32_t i = 0; i < slots_.size(); ++i) {
            const Slot& s = slots_[i];
            if (s.alive && !s.persistent && s.owner_scene == scene_ptr && s.owned_by_mod) {
                mod_handles.insert(make_handle(s.generation, i));
            }
        }
        // Only detach top-level Mod nodes whose managed parent is NOT also being detached
        for (size_t i = slots_.size(); i > 0; --i) {
            Slot& s = slots_[i - 1];
            if (s.alive && !s.persistent && s.owner_scene == scene_ptr) {
                const ArkNodeHandle h = make_handle(s.generation, static_cast<uint32_t>(i - 1));
                bars_.erase(h);
                sliders_.erase(h);
                if (s.native_click_id != 0) {
                    click_ids.push_back(s.native_click_id);
                    s.native_click_id = 0;
                }
                if (detach_from_parent && s.owned_by_mod && s.native_ptr &&
                    mod_handles.count(s.parent_handle) == 0) {
                    to_detach.push_back(s.native_ptr);
                }
                if (s.retained) to_release.push_back(s.native_ptr);
                if (!s.texture_key.empty()) {
                    release_texture_ref_locked(s.texture_key);
                    s.texture_key.clear();
                    released_any_tex = true;
                }
                invalidated.emplace_back(h, s.native_ptr);
                s.alive = false;
                s.persistent = false;
                s.native_ptr = nullptr;
                s.owner_scene = nullptr;
                s.parent_handle = kInvalidNodeHandle;
                s.owner_mod_id.clear();
                s.click_owner_mod_id.clear();
                s.is_draw_node = false;
                ++s.generation;
            }
        }
        if (released_any_tex) {
            (void)reclaim_unused_textures_locked(/*include_atlases=*/true);
            ++texture_gc_runs_;
            purge_cb = texture_purge_cb_;
        }
    }

    for (uint64_t cid : click_ids) {
        NativeClickRegistry::instance().remove(cid);
    }

    if (inv_cb) {
        for (const auto& [handle, raw] : invalidated) inv_cb(handle, raw);
    }
    if (detach_from_parent && ops_) {
        for (void* ptr : to_detach) {
            ops_->remove_from_parent(ptr);
        }
    }
    for (void* retained : to_release) ops_->release_ref(retained);
    if (released_any_tex && purge_cb) (void)purge_cb();
    if (logger_ && !invalidated.empty()) {
        logger_->log(ARK_LOG_DEBUG, "CocosBridge",
                     "Scene cleanup detached " + std::to_string(to_detach.size()) +
                         " mod node(s), invalidated " + std::to_string(invalidated.size()) + " handle(s)");
    }
    return invalidated.size();
}

ArkNodeHandle CocosBridge::create_label(std::string_view mod_id,
                                        ArkNodeHandle parent,
                                        std::string_view text,
                                        float font_scale,
                                        int z_order) {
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
    std::function<bool()> purge_cb;
    {
        std::lock_guard lock(mutex_);
        if (auto* s = resolve_slot_locked(h)) {
            if (!s->texture_key.empty()) {
                release_texture_ref_locked(s->texture_key);
                s->texture_key.clear();
            }
            s->texture_key = acquire_texture_ref_locked(owner_mod_id, tracked_path, est_bytes, is_atlas_tex,
                                                        /*add_ref=*/true, need_purge);
        }
        if (need_purge) purge_cb = texture_purge_cb_;
    }
    if (need_purge && purge_cb) (void)purge_cb();
    return true;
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

Vec2f CocosBridge::get_visible_size() const {
    return ops_ ? ops_->get_visible_size() : Vec2f{1280.0f, 720.0f};
}

Vec2f CocosBridge::get_win_size() const {
    return ops_ ? ops_->get_win_size() : Vec2f{1280.0f, 720.0f};
}

VisibleRect CocosBridge::get_visible_rect() const {
    return ops_ ? ops_->get_visible_rect() : VisibleRect{0.0f, 0.0f, 1280.0f, 720.0f};
}

bool CocosBridge::play_ui_sfx(int sfx_id) const {
    return ops_ && ops_->play_sfx(sfx_id);
}

std::optional<NodeBounds> CocosBridge::get_design_bounds(ArkNodeHandle h) const {
    if (!ops_) return std::nullopt;
    void* target = nullptr;
    {
        std::lock_guard lock(mutex_);
        const auto* s = resolve_slot_locked(h);
        if (!s) return std::nullopt;
        target = s->native_ptr;
    }
    if (!target) return std::nullopt;

    // Collect ancestor chain [root .. target] (max depth 32 to prevent cycles)
    std::vector<void*> chain;
    chain.reserve(16);
    void* cur = target;
    for (int i = 0; i < 32 && cur; ++i) {
        chain.push_back(cur);
        cur = ops_->get_parent(cur);
    }
    std::reverse(chain.begin(), chain.end());

    // Forward-propagate Cocos2d-x parent origin & accumulated scale
    float parent_origin_x = 0.0f;
    float parent_origin_y = 0.0f;
    float accum_sx = 1.0f;
    float accum_sy = 1.0f;

    NodeBounds result{};
    for (void* node : chain) {
        const Vec2f pos = ops_->get_position(node);
        const Vec2f anc = ops_->is_ignore_anchor_point(node) ? Vec2f{0.0f, 0.0f} : ops_->get_anchor(node);
        const Vec2f sz  = ops_->get_content_size(node);
        const Vec2f sc  = ops_->get_scale(node);

        const float world_pos_x = parent_origin_x + pos.x * accum_sx;
        const float world_pos_y = parent_origin_y + pos.y * accum_sy;
        const float node_sx = accum_sx * sc.x;
        const float node_sy = accum_sy * sc.y;
        const float world_w = sz.x * std::fabs(node_sx);
        const float world_h = sz.y * std::fabs(node_sy);

        // Local origin (0,0) of `node` in world space is bottom-left corner of its content box
        parent_origin_x = world_pos_x - anc.x * sz.x * node_sx;
        parent_origin_y = world_pos_y - anc.y * sz.y * node_sy;
        accum_sx = node_sx;
        accum_sy = node_sy;

        result.cx = parent_origin_x + 0.5f * sz.x * node_sx;
        result.cy = parent_origin_y + 0.5f * sz.y * node_sy;
        result.width = world_w;
        result.height = world_h;
    }
    return result;
}

bool CocosBridge::size_sprite(ArkNodeHandle h, float target_w, float target_h) {
    auto sz = get_content_size(h);
    if (!sz) return false;
    const float sx = (sz->x > 0.5f) ? (target_w / sz->x) : 1.0f;
    const float sy = (sz->y > 0.5f) ? (target_h / sz->y) : 1.0f;
    return set_scale(h, sx, sy);
}

size_t CocosBridge::remove_nodes_for_mod(std::string_view mod_id) {
    if (mod_id.empty()) return 0;
    unregister_mod_spritesheets(mod_id);
    std::vector<void*> seed_ptrs;
    std::unordered_set<ArkNodeHandle> dead_handles;
    std::vector<uint64_t> borrowed_click_ids;
    {
        std::lock_guard lock(mutex_);
        for (uint32_t i = 0; i < slots_.size(); ++i) {
            Slot& s = slots_[i];
            if (s.alive && s.owned_by_mod && s.owner_mod_id == mod_id) {
                dead_handles.insert(make_handle(s.generation, i));
                if (s.native_ptr) seed_ptrs.push_back(s.native_ptr);
            } else if (s.alive && s.native_click_id != 0 &&
                       (s.click_owner_mod_id == mod_id || (!s.owned_by_mod && s.owner_mod_id == mod_id))) {
                borrowed_click_ids.push_back(s.native_click_id);
                s.native_click_id = 0;
                s.click_owner_mod_id.clear();
                if (!s.owned_by_mod) s.owner_mod_id.clear();
            }
        }
    }
    for (uint64_t cid : borrowed_click_ids) {
        NativeClickRegistry::instance().remove(cid);
    }

    std::unordered_set<void*> dead_ptrs(seed_ptrs.begin(), seed_ptrs.end());
    if (ops_) {
        std::vector<void*> bfs = seed_ptrs;
        for (size_t q = 0; q < bfs.size() && dead_ptrs.size() < 4096; ++q) {
            auto children = ops_->get_children(bfs[q]);
            for (void* c : children) {
                if (c && dead_ptrs.insert(c).second) {
                    bfs.push_back(c);
                }
            }
        }
    }

    std::vector<void*> to_detach;
    std::vector<void*> to_release;
    std::vector<uint64_t> click_ids;
    std::vector<std::pair<ArkNodeHandle, void*>> invalidated_pairs;
    std::unordered_set<ArkNodeHandle> affected_parents;
    NodeInvalidatedCallback inv_cb;
    size_t removed = 0;
    bool released_any_tex = false;
    std::function<bool()> purge_cb;

    {
        std::lock_guard lock(mutex_);
        inv_cb = on_node_invalidated_;
        bool expanded = true;
        while (expanded) {
            expanded = false;
            for (uint32_t i = 0; i < slots_.size(); ++i) {
                const Slot& s = slots_[i];
                if (!s.alive) continue;
                const ArkNodeHandle sh = make_handle(s.generation, i);
                if (dead_handles.count(sh) > 0) continue;
                if (dead_handles.count(s.parent_handle) > 0 ||
                    (s.native_ptr && dead_ptrs.count(s.native_ptr) > 0)) {
                    dead_handles.insert(sh);
                    if (s.native_ptr) dead_ptrs.insert(s.native_ptr);
                    expanded = true;
                }
            }
        }

        for (size_t i = slots_.size(); i > 0; --i) {
            Slot& s = slots_[i - 1];
            if (!s.alive) continue;
            const ArkNodeHandle h = make_handle(s.generation, static_cast<uint32_t>(i - 1));
            if (dead_handles.count(h) > 0 || (s.native_ptr && dead_ptrs.count(s.native_ptr) > 0)) {
                bars_.erase(h);
                sliders_.erase(h);
                if (s.native_click_id != 0) {
                    click_ids.push_back(s.native_click_id);
                    s.native_click_id = 0;
                }
                if (s.owned_by_mod && s.native_ptr && dead_handles.count(s.parent_handle) == 0) {
                    to_detach.push_back(s.native_ptr);
                    if (s.parent_handle != kInvalidNodeHandle) {
                        affected_parents.insert(s.parent_handle);
                    }
                }
                if (s.retained) to_release.push_back(s.native_ptr);
                if (!s.texture_key.empty()) {
                    release_texture_ref_locked(s.texture_key);
                    s.texture_key.clear();
                    released_any_tex = true;
                }
                invalidated_pairs.emplace_back(h, s.native_ptr);
                s.alive = false;
                s.persistent = false;
                s.native_ptr = nullptr;
                s.owner_scene = nullptr;
                s.parent_handle = kInvalidNodeHandle;
                s.owner_mod_id.clear();
                s.click_owner_mod_id.clear();
                s.is_draw_node = false;
                ++s.generation;
                ++removed;
            }
        }
        persistent_overlays_.erase(
            std::remove_if(persistent_overlays_.begin(), persistent_overlays_.end(),
                           [&](const PersistentOverlayEntry& e) {
                               return e.mod_id == mod_id || dead_handles.count(e.handle) > 0;
                           }),
            persistent_overlays_.end());
        // Reclaim all unreferenced textures belonging to the unloaded mod.
        for (auto it = tracked_textures_.begin(); it != tracked_textures_.end();) {
            if (it->second.mod_id == mod_id && it->second.active_refs == 0) {
                it = tracked_textures_.erase(it);
                ++texture_evictions_;
                released_any_tex = true;
            } else {
                ++it;
            }
        }
        if (released_any_tex) {
            ++texture_gc_runs_;
            purge_cb = texture_purge_cb_;
        }
    }

    for (uint64_t cid : click_ids) {
        NativeClickRegistry::instance().remove(cid);
    }

    if (ops_) {
        for (void* ptr : to_detach) {
            ops_->remove_from_parent(ptr);
        }
    }
    for (void* retained : to_release) ops_->release_ref(retained);
    if (released_any_tex && purge_cb) (void)purge_cb();
    if (inv_cb) {
        for (const auto& [dead_h, dead_raw] : invalidated_pairs) {
            inv_cb(dead_h, dead_raw);
        }
    }
    for (ArkNodeHandle ph : affected_parents) {
        notify_children_changed(ph);
    }
    return removed;
}

size_t CocosBridge::live_handle_count() const {
    std::lock_guard lock(mutex_);
    size_t count = 0;
    for (const auto& s : slots_) {
        if (s.alive) ++count;
    }
    return count;
}

namespace {

inline DrawVertex make_draw_vert(float x, float y, Color4u8 c) noexcept {
    // u=0, v=0 yields 100% solid interior coverage under Cocos2d-x PositionColorLengthTexture shader
    return DrawVertex{x, y, c.r, c.g, c.b, c.a, 0.0f, 0.0f};
}

inline void append_quad(std::vector<DrawVertex>& out,
                        Vec2f a,
                        Vec2f b,
                        Vec2f c,
                        Vec2f d,
                        Color4u8 col) {
    out.push_back(make_draw_vert(a.x, a.y, col));
    out.push_back(make_draw_vert(b.x, b.y, col));
    out.push_back(make_draw_vert(c.x, c.y, col));
    out.push_back(make_draw_vert(a.x, a.y, col));
    out.push_back(make_draw_vert(c.x, c.y, col));
    out.push_back(make_draw_vert(d.x, d.y, col));
}

inline void append_segment_quad(std::vector<DrawVertex>& out,
                                float x1,
                                float y1,
                                float x2,
                                float y2,
                                float thickness,
                                Color4u8 col) {
    const float dx = x2 - x1;
    const float dy = y2 - y1;
    const float len = std::sqrt(dx * dx + dy * dy);
    if (len < 1e-4f) return;
    const float half = std::max(0.5f, thickness) * 0.5f;
    const float nx = (-dy / len) * half;
    const float ny = (dx / len) * half;
    append_quad(out,
                {x1 + nx, y1 + ny},
                {x2 + nx, y2 + ny},
                {x2 - nx, y2 - ny},
                {x1 - nx, y1 - ny},
                col);
}

} // namespace

bool CocosBridge::supports_draw_node() const noexcept {
    return ops_ && ops_->supports_draw_node();
}

ArkNodeHandle CocosBridge::create_draw_node(std::string_view mod_id,
                                            ArkNodeHandle parent,
                                            int z_order) {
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

    void* dn = ops_->create_draw_node(2);
    if (!dn) return kInvalidNodeHandle;
    ops_->add_child(parent_ptr, dn, z_order);
    const uint16_t pmask = ops_->get_camera_mask(parent_ptr);
    if (pmask != 0 && pmask != 1) {
        ops_->set_camera_mask(dn, pmask, true);
    }

    std::lock_guard lock(mutex_);
    const ArkNodeHandle h = alloc_handle_locked(dn, scene_ptr, true, mod_id, parent);
    if (auto* s = resolve_slot_locked(h)) {
        s->is_draw_node = true;
    }
    return h;
}

bool CocosBridge::draw_clear(ArkNodeHandle draw_node) {
    if (!ops_) return false;
    void* ptr = nullptr;
    {
        std::lock_guard lock(mutex_);
        auto* s = resolve_slot_locked(draw_node);
        if (!s || !s->is_draw_node) return false;
        ptr = s->native_ptr;
    }
    return ops_->draw_node_clear(ptr);
}

bool CocosBridge::draw_replace_triangles(ArkNodeHandle draw_node, std::span<const DrawVertex> vertices) {
    if (!ops_) return false;
    void* ptr = nullptr;
    {
        std::lock_guard lock(mutex_);
        const auto* slot = resolve_slot_locked(draw_node);
        if (!slot || !slot->is_draw_node) return false;
        ptr = slot->native_ptr;
    }
    return ops_->draw_node_replace_triangles(ptr, vertices);
}

bool CocosBridge::place_draw_node_in_world(ArkNodeHandle draw_node, void* camera,
                                           const std::array<float, 16>& world) {
    if (!ops_) return false;
    void* node_ptr = nullptr;
    void* parent_ptr = nullptr;
    {
        std::lock_guard lock(mutex_);
        const auto* node = resolve_slot_locked(draw_node);
        if (!node || !node->is_draw_node) return false;
        const auto* parent = resolve_slot_locked(node->parent_handle);
        if (!parent) return false;
        node_ptr = node->native_ptr;
        parent_ptr = parent->native_ptr;
    }
    return ops_->place_draw_node_in_world(node_ptr, parent_ptr, camera, world);
}

bool CocosBridge::draw_solid_rect(ArkNodeHandle draw_node,
                                  float x,
                                  float y,
                                  float w,
                                  float h,
                                  Color4u8 color) {
    if (!ops_ || w <= 0.0f || h <= 0.0f) return false;
    void* ptr = nullptr;
    {
        std::lock_guard lock(mutex_);
        auto* s = resolve_slot_locked(draw_node);
        if (!s || !s->is_draw_node) return false;
        ptr = s->native_ptr;
    }
    std::vector<DrawVertex> verts;
    verts.reserve(6);
    append_quad(verts, {x, y}, {x + w, y}, {x + w, y + h}, {x, y + h}, color);
    return ops_->draw_node_append_triangles(ptr, verts.data(), verts.size());
}

bool CocosBridge::draw_rect(ArkNodeHandle draw_node,
                            float x,
                            float y,
                            float w,
                            float h,
                            float thickness,
                            Color4u8 color) {
    if (!ops_ || w <= 0.0f || h <= 0.0f) return false;
    void* ptr = nullptr;
    {
        std::lock_guard lock(mutex_);
        auto* s = resolve_slot_locked(draw_node);
        if (!s || !s->is_draw_node) return false;
        ptr = s->native_ptr;
    }
    const float t = std::max(0.5f, thickness);
    std::vector<DrawVertex> verts;
    verts.reserve(24);
    // Bottom, top, left, right border quads
    append_quad(verts, {x, y}, {x + w, y}, {x + w, y + t}, {x, y + t}, color);
    append_quad(verts, {x, y + h - t}, {x + w, y + h - t}, {x + w, y + h}, {x, y + h}, color);
    append_quad(verts, {x, y + t}, {x + t, y + t}, {x + t, y + h - t}, {x, y + h - t}, color);
    append_quad(verts, {x + w - t, y + t}, {x + w, y + t}, {x + w, y + h - t}, {x + w - t, y + h - t}, color);
    return ops_->draw_node_append_triangles(ptr, verts.data(), verts.size());
}

bool CocosBridge::draw_line(ArkNodeHandle draw_node,
                            float x1,
                            float y1,
                            float x2,
                            float y2,
                            float thickness,
                            Color4u8 color) {
    if (!ops_) return false;
    void* ptr = nullptr;
    {
        std::lock_guard lock(mutex_);
        auto* s = resolve_slot_locked(draw_node);
        if (!s || !s->is_draw_node) return false;
        ptr = s->native_ptr;
    }
    std::vector<DrawVertex> verts;
    verts.reserve(6);
    append_segment_quad(verts, x1, y1, x2, y2, thickness, color);
    if (verts.empty()) return false;
    return ops_->draw_node_append_triangles(ptr, verts.data(), verts.size());
}

bool CocosBridge::draw_solid_circle(ArkNodeHandle draw_node,
                                    float cx,
                                    float cy,
                                    float radius,
                                    Color4u8 color,
                                    int segments) {
    if (!ops_ || radius <= 0.0f) return false;
    void* ptr = nullptr;
    {
        std::lock_guard lock(mutex_);
        auto* s = resolve_slot_locked(draw_node);
        if (!s || !s->is_draw_node) return false;
        ptr = s->native_ptr;
    }
    const int segs = std::clamp(segments, 6, 128);
    constexpr float kTwoPi = 6.28318530717958647692f;
    std::vector<DrawVertex> verts;
    verts.reserve(static_cast<size_t>(segs) * 3);
    const DrawVertex center = make_draw_vert(cx, cy, color);
    for (int i = 0; i < segs; ++i) {
        const float a0 = (kTwoPi * static_cast<float>(i)) / static_cast<float>(segs);
        const float a1 = (kTwoPi * static_cast<float>(i + 1)) / static_cast<float>(segs);
        verts.push_back(center);
        verts.push_back(make_draw_vert(cx + std::cos(a0) * radius, cy + std::sin(a0) * radius, color));
        verts.push_back(make_draw_vert(cx + std::cos(a1) * radius, cy + std::sin(a1) * radius, color));
    }
    return ops_->draw_node_append_triangles(ptr, verts.data(), verts.size());
}

bool CocosBridge::draw_solid_poly(ArkNodeHandle draw_node,
                                  const std::vector<Vec2f>& points,
                                  Color4u8 color) {
    if (!ops_ || points.size() < 3) return false;
    void* ptr = nullptr;
    {
        std::lock_guard lock(mutex_);
        auto* s = resolve_slot_locked(draw_node);
        if (!s || !s->is_draw_node) return false;
        ptr = s->native_ptr;
    }
    std::vector<DrawVertex> verts;
    verts.reserve((points.size() - 2) * 3);
    const DrawVertex v0 = make_draw_vert(points[0].x, points[0].y, color);
    for (size_t i = 1; i + 1 < points.size(); ++i) {
        verts.push_back(v0);
        verts.push_back(make_draw_vert(points[i].x, points[i].y, color));
        verts.push_back(make_draw_vert(points[i + 1].x, points[i + 1].y, color));
    }
    return ops_->draw_node_append_triangles(ptr, verts.data(), verts.size());
}

bool CocosBridge::draw_poly_outline(ArkNodeHandle draw_node,
                                    const std::vector<Vec2f>& points,
                                    float thickness,
                                    Color4u8 color,
                                    bool closed) {
    if (!ops_ || points.size() < 2) return false;
    void* ptr = nullptr;
    {
        std::lock_guard lock(mutex_);
        auto* s = resolve_slot_locked(draw_node);
        if (!s || !s->is_draw_node) return false;
        ptr = s->native_ptr;
    }
    const size_t edge_count = closed ? points.size() : (points.size() - 1);
    std::vector<DrawVertex> verts;
    verts.reserve(edge_count * 6);
    for (size_t i = 0; i < edge_count; ++i) {
        const Vec2f& p0 = points[i];
        const Vec2f& p1 = points[(i + 1) % points.size()];
        append_segment_quad(verts, p0.x, p0.y, p1.x, p1.y, thickness, color);
    }
    if (verts.empty()) return false;
    return ops_->draw_node_append_triangles(ptr, verts.data(), verts.size());
}

size_t CocosBridge::draw_vertex_count(ArkNodeHandle draw_node) const {
    if (!ops_) return 0;
    void* ptr = nullptr;
    {
        std::lock_guard lock(mutex_);
        const auto* s = resolve_slot_locked(draw_node);
        if (!s || !s->is_draw_node) return 0;
        ptr = s->native_ptr;
    }
    return ops_->draw_node_vertex_count(ptr);
}

bool CocosBridge::overlay_matches_scene(const PersistentOverlayEntry& entry,
                                        std::string_view scene_name) noexcept {
    if (entry.all_scenes) return true;
    if (scene_name.empty()) return false;
    for (const auto& f : entry.scene_filters) {
        if (f == "*" || f == scene_name) return true;
    }
    return false;
}

ArkNodeHandle CocosBridge::create_persistent_overlay(std::string_view mod_id,
                                                     std::string_view overlay_id,
                                                     int z_order,
                                                     bool all_scenes,
                                                     std::vector<std::string> scene_filters,
                                                     bool visible) {
    if (!ops_ || mod_id.empty() || overlay_id.empty()) return kInvalidNodeHandle;

    void* existing_ptr = nullptr;
    ArkNodeHandle existing_handle = kInvalidNodeHandle;
    bool existing_visible = visible;
    bool existing_attached = false;
    {
        std::lock_guard lock(mutex_);
        for (auto& ov : persistent_overlays_) {
            if (ov.mod_id == mod_id && ov.overlay_id == overlay_id) {
                if (auto* s = resolve_slot_locked(ov.handle)) {
                    ov.z_order = z_order;
                    ov.all_scenes = all_scenes;
                    ov.scene_filters = std::move(scene_filters);
                    ov.user_visible = visible;
                    existing_ptr = s->native_ptr;
                    existing_handle = ov.handle;
                    existing_attached = (ov.attached_scene != nullptr);
                    existing_visible = ov.user_visible && overlay_matches_scene(ov, active_scene_name_);
                }
                break;
            }
        }
    }
    if (existing_handle != kInvalidNodeHandle && existing_ptr) {
        ops_->set_local_z_order(existing_ptr, z_order);
        if (existing_attached) ops_->set_visible(existing_ptr, existing_visible);
        return existing_handle;
    }

    bool is_draw = true;
    void* raw = ops_->create_draw_node(2);
    if (!raw) {
        is_draw = false;
        raw = ops_->create_sprite("");
    }
    if (!raw) return kInvalidNodeHandle;

    ArkNodeHandle handle = kInvalidNodeHandle;
    void* attach_scene = nullptr;
    bool initial_visible = visible;
    {
        std::lock_guard lock(mutex_);
        handle = alloc_handle_locked(raw, nullptr, true, mod_id, kInvalidNodeHandle, /*persistent=*/true);
        if (auto* s = resolve_slot_locked(handle)) {
            s->is_draw_node = is_draw;
        }
        PersistentOverlayEntry entry;
        entry.mod_id = std::string(mod_id);
        entry.overlay_id = std::string(overlay_id);
        entry.handle = handle;
        entry.z_order = z_order;
        entry.all_scenes = all_scenes;
        entry.scene_filters = std::move(scene_filters);
        entry.user_visible = visible;
        if (active_scene_ptr_) {
            entry.attached_scene = active_scene_ptr_;
            attach_scene = active_scene_ptr_;
            initial_visible = entry.user_visible && overlay_matches_scene(entry, active_scene_name_);
        }
        persistent_overlays_.push_back(std::move(entry));
    }
    if (attach_scene) {
        ops_->add_child(attach_scene, raw, z_order);
        ops_->set_visible(raw, initial_visible);
    } else {
        ops_->set_visible(raw, visible);
    }
    return handle;
}

bool CocosBridge::set_persistent_overlay_scenes(std::string_view mod_id,
                                                std::string_view overlay_id,
                                                bool all_scenes,
                                                std::vector<std::string> scene_filters) {
    if (mod_id.empty() || overlay_id.empty()) return false;
    void* raw = nullptr;
    bool visible = false;
    bool attached = false;
    {
        std::lock_guard lock(mutex_);
        for (auto& ov : persistent_overlays_) {
            if (ov.mod_id == mod_id && ov.overlay_id == overlay_id) {
                auto* s = resolve_slot_locked(ov.handle);
                if (!s) return false;
                ov.all_scenes = all_scenes;
                ov.scene_filters = std::move(scene_filters);
                raw = s->native_ptr;
                attached = (ov.attached_scene != nullptr);
                visible = ov.user_visible && overlay_matches_scene(ov, active_scene_name_);
                break;
            }
        }
    }
    if (!raw) return false;
    if (attached && ops_) ops_->set_visible(raw, visible);
    return true;
}

bool CocosBridge::destroy_persistent_overlay(std::string_view mod_id, std::string_view overlay_id) {
    if (mod_id.empty() || overlay_id.empty()) return false;
    ArkNodeHandle target = kInvalidNodeHandle;
    {
        std::lock_guard lock(mutex_);
        for (const auto& ov : persistent_overlays_) {
            if (ov.mod_id == mod_id && ov.overlay_id == overlay_id) {
                target = ov.handle;
                break;
            }
        }
    }
    if (target == kInvalidNodeHandle) return false;
    return remove_node(target);
}

bool CocosBridge::is_persistent_node(ArkNodeHandle h) const {
    std::lock_guard lock(mutex_);
    const auto* s = resolve_slot_locked(h);
    return s && s->persistent;
}

ArkNodeHandle CocosBridge::active_scene_root_handle() const {
    std::lock_guard lock(mutex_);
    return resolve_slot_locked(active_scene_root_) ? active_scene_root_ : kInvalidNodeHandle;
}

void CocosBridge::on_scene_will_exit(void* scene_ptr) {
    if (!scene_ptr) return;
    std::vector<void*> to_detach;
    {
        std::lock_guard lock(mutex_);
        if (active_scene_ptr_ == scene_ptr) {
            active_scene_ptr_ = nullptr;
            active_scene_root_ = kInvalidNodeHandle;
        }
        for (auto& ov : persistent_overlays_) {
            if (ov.attached_scene == scene_ptr) {
                if (const auto* s = resolve_slot_locked(ov.handle); s && s->native_ptr) {
                    to_detach.push_back(s->native_ptr);
                }
                ov.attached_scene = nullptr;
            }
        }
    }
    if (ops_) {
        for (void* raw : to_detach) {
            ops_->remove_from_parent(raw);
        }
    }
}

void CocosBridge::on_scene_entered(void* scene_ptr, ArkNodeHandle root_handle, std::string_view scene_name) {
    if (!scene_ptr) return;
    struct AttachOp {
        void* raw = nullptr;
        bool detach_first = false;
        int z_order = 9000;
        bool visible = true;
    };
    std::vector<AttachOp> ops_to_run;
    {
        std::lock_guard lock(mutex_);
        active_scene_ptr_ = scene_ptr;
        active_scene_root_ = root_handle;
        active_scene_name_ = std::string(scene_name);
        for (auto& ov : persistent_overlays_) {
            const auto* s = resolve_slot_locked(ov.handle);
            if (!s || !s->native_ptr) continue;
            if (ov.attached_scene == scene_ptr) {
                ops_to_run.push_back({s->native_ptr, false, ov.z_order,
                                      ov.user_visible && overlay_matches_scene(ov, active_scene_name_)});
                continue;
            }
            const bool detach_first = (ov.attached_scene != nullptr);
            ov.attached_scene = scene_ptr;
            ops_to_run.push_back({s->native_ptr, detach_first, ov.z_order,
                                  ov.user_visible && overlay_matches_scene(ov, active_scene_name_)});
        }
    }
    if (ops_) {
        for (const auto& op : ops_to_run) {
            if (op.detach_first) ops_->remove_from_parent(op.raw);
            if (ops_->get_parent(op.raw) != scene_ptr) {
                ops_->add_child(scene_ptr, op.raw, op.z_order);
            }
            ops_->set_visible(op.raw, op.visible);
        }
    }
}

float CocosBridge::clamp_and_snap_slider(const SliderSpec& spec, float value) noexcept {
    const float lo = std::min(spec.min_value, spec.max_value);
    const float hi = std::max(spec.min_value, spec.max_value);
    if (!std::isfinite(value)) value = lo;
    float clamped = std::clamp(value, lo, hi);
    if (std::isfinite(spec.step) && spec.step > 1e-6f && hi > lo) {
        const float steps = std::round((clamped - lo) / spec.step);
        clamped = std::clamp(lo + steps * spec.step, lo, hi);
    }
    return clamped;
}

bool CocosBridge::redraw_slider(ArkNodeHandle slider, const SliderInfo& info) {
    if (!draw_clear(slider)) return false;
    const float w = std::max(16.0f, info.spec.width);
    const float h = std::max(8.0f, info.spec.height);
    const float lo = std::min(info.spec.min_value, info.spec.max_value);
    const float hi = std::max(info.spec.min_value, info.spec.max_value);
    const float t = (hi > lo) ? std::clamp((info.value - lo) / (hi - lo), 0.0f, 1.0f) : 0.0f;
    const float track_h = std::clamp(h * 0.28f, 4.0f, 12.0f);
    const float track_y = (h - track_h) * 0.5f;
    const float fill_w = std::max(0.0f, w * t);
    const float thumb_r = std::clamp(h * 0.42f, 5.0f, 16.0f);
    const float thumb_x = std::clamp(fill_w, thumb_r, std::max(thumb_r, w - thumb_r));
    (void)draw_solid_rect(slider, 0.0f, track_y, w, track_h, info.spec.track_color);
    if (fill_w > 0.5f) {
        (void)draw_solid_rect(slider, 0.0f, track_y, fill_w, track_h, info.spec.fill_color);
    }
    (void)draw_solid_circle(slider, thumb_x, h * 0.5f, thumb_r, info.spec.thumb_color, 18);
    return true;
}

ArkNodeHandle CocosBridge::create_slider(std::string_view mod_id,
                                         ArkNodeHandle parent,
                                         const SliderSpec& spec) {
    if (!std::isfinite(spec.width) || spec.width < 16.0f || !std::isfinite(spec.height) || spec.height < 8.0f) {
        return kInvalidNodeHandle;
    }
    const ArkNodeHandle h = create_draw_node(mod_id, parent, spec.z_order);
    if (h == kInvalidNodeHandle) return kInvalidNodeHandle;
    set_anchor(h, 0.5f, 0.5f);
    set_content_size(h, spec.width, spec.height);
    set_position(h, spec.x, spec.y);

    SliderInfo info;
    info.spec = spec;
    info.value = clamp_and_snap_slider(spec, spec.initial_value);
    {
        std::lock_guard lock(mutex_);
        sliders_.insert_or_assign(h, info);
    }
    (void)redraw_slider(h, info);
    return h;
}

bool CocosBridge::set_slider_value(ArkNodeHandle slider, float value) {
    SliderInfo updated{};
    {
        std::lock_guard lock(mutex_);
        if (!resolve_slot_locked(slider)) return false;
        auto it = sliders_.find(slider);
        if (it == sliders_.end()) return false;
        it->second.value = clamp_and_snap_slider(it->second.spec, value);
        updated = it->second;
    }
    return redraw_slider(slider, updated);
}

std::optional<float> CocosBridge::get_slider_value(ArkNodeHandle slider) const {
    std::lock_guard lock(mutex_);
    if (!resolve_slot_locked(slider)) return std::nullopt;
    const auto it = sliders_.find(slider);
    if (it == sliders_.end()) return std::nullopt;
    return it->second.value;
}

std::optional<float> CocosBridge::update_slider_from_design_x(ArkNodeHandle slider, float design_x) {
    if (!std::isfinite(design_x)) return std::nullopt;
    SliderInfo snap{};
    {
        std::lock_guard lock(mutex_);
        if (!resolve_slot_locked(slider)) return std::nullopt;
        const auto it = sliders_.find(slider);
        if (it == sliders_.end()) return std::nullopt;
        snap = it->second;
    }
    float left = snap.spec.x - snap.spec.width * 0.5f;
    float width = std::max(1.0f, snap.spec.width);
    if (auto b = get_design_bounds(slider); b && b->width > 1.0f) {
        left = b->cx - b->width * 0.5f;
        width = b->width;
    }
    const float t = std::clamp((design_x - left) / width, 0.0f, 1.0f);
    const float lo = std::min(snap.spec.min_value, snap.spec.max_value);
    const float hi = std::max(snap.spec.min_value, snap.spec.max_value);
    const float raw_val = lo + t * (hi - lo);
    const float new_val = clamp_and_snap_slider(snap.spec, raw_val);
    {
        std::lock_guard lock(mutex_);
        auto it = sliders_.find(slider);
        if (it == sliders_.end()) return std::nullopt;
        it->second.value = new_val;
        snap = it->second;
    }
    (void)redraw_slider(slider, snap);
    return new_val;
}

ArkNodeHandle CocosBridge::create_toast_banner(std::string_view mod_id,
                                               std::string_view message,
                                               bool bottom,
                                               ArkNodeHandle parent) {
    if (message.empty()) return kInvalidNodeHandle;
    if (parent == kInvalidNodeHandle) parent = active_scene_root_handle();
    if (parent == kInvalidNodeHandle || !is_valid(parent)) return kInvalidNodeHandle;

    const VisibleRect vr = get_visible_rect();
    const float w = std::clamp(static_cast<float>(message.size()) * 14.0f + 56.0f,
                               220.0f, std::min(760.0f, vr.width - 80.0f));
    const float h = 44.0f;
    const ArkNodeHandle root = create_draw_node(mod_id, parent, 9500);
    if (root == kInvalidNodeHandle) return kInvalidNodeHandle;
    set_anchor(root, 0.5f, 0.5f);
    set_content_size(root, w, h);
    set_position(root, vr.origin_x + vr.width * 0.5f,
                 bottom ? (vr.origin_y + 72.0f) : (vr.origin_y + vr.height - 64.0f));
    set_cascade_opacity(root, true);
    draw_solid_rect(root, 0.0f, 0.0f, w, h, Color4u8{22, 20, 36, 224});
    draw_rect(root, 0.0f, 0.0f, w, h, 1.5f, Color4u8{154, 124, 255, 220});
    if (const ArkNodeHandle lbl = create_label(mod_id, root, message, 0.72f, 1);
        lbl != kInvalidNodeHandle) {
        set_anchor(lbl, 0.5f, 0.5f);
        set_position(lbl, w * 0.5f, h * 0.5f);
        set_color(lbl, Color3u8{246, 244, 255});
    }
    return root;
}

ArkNodeHandle CocosBridge::create_labeled_button_visual(std::string_view mod_id,
                                                        ArkNodeHandle parent,
                                                        std::string_view bg_tex,
                                                        std::string_view label,
                                                        float x, float y, float w, float h, int z) {
    const ArkNodeHandle btn = create_sprite(mod_id, parent, bg_tex, z);
    if (btn == kInvalidNodeHandle) return kInvalidNodeHandle;
    set_position(btn, x, y);
    size_sprite(btn, w, h);
    if (!label.empty()) {
        const auto tex_sz = get_content_size(btn);
        const auto sc = get_scale(btn);
        const float lw = (tex_sz && tex_sz->x > 0.5f) ? tex_sz->x : w;
        const float lh = (tex_sz && tex_sz->y > 0.5f) ? tex_sz->y : h;
        const float inv_sx = (sc && std::fabs(sc->x) > 0.01f) ? (1.0f / sc->x) : 1.0f;
        const float inv_sy = (sc && std::fabs(sc->y) > 0.01f) ? (1.0f / sc->y) : 1.0f;
        if (const ArkNodeHandle txt = create_label(mod_id, btn, label, 1.0f, 1); txt != kInvalidNodeHandle) {
            set_position(txt, lw * 0.5f, lh * 0.5f);
            set_scale(txt, 0.85f * inv_sx, 0.85f * inv_sy);
        }
    }
    return btn;
}

void* CocosBridge::current_init_scene() noexcept {
    return current_init_scene_slot();
}

void CocosBridge::set_current_init_scene(void* scene) noexcept {
    current_init_scene_slot() = scene;
}

std::string CocosBridge::make_texture_key(std::string_view mod_id, std::string_view path) {
    std::string norm(path);
    std::replace(norm.begin(), norm.end(), '\\', '/');
    while (!norm.empty() && norm.front() == '/') norm.erase(norm.begin());
    std::string key;
    key.reserve(mod_id.size() + 1 + norm.size());
    key.append(mod_id);
    key.push_back('\n');
    key.append(norm);
    return key;
}

uint64_t CocosBridge::estimate_texture_bytes(float width, float height, std::string_view path) noexcept {
    if (std::isfinite(width) && std::isfinite(height) && width >= 1.0f && height >= 1.0f) {
        const uint64_t w = static_cast<uint64_t>(std::min<double>(std::ceil(static_cast<double>(width)), 8192.0));
        const uint64_t h = static_cast<uint64_t>(std::min<double>(std::ceil(static_cast<double>(height)), 8192.0));
        return std::max<uint64_t>(4096ull, w * h * 4ull);
    }
    // Lightweight PNG IHDR dimension probe when a real host file path is supplied.
    if (!path.empty()) {
        std::error_code ec;
        const std::filesystem::path p = core::path_from_utf8(path);
        if (std::filesystem::is_regular_file(p, ec)) {
            std::ifstream ifs(p, std::ios::binary);
            uint8_t hdr[24]{};
            if (ifs.read(reinterpret_cast<char*>(hdr), sizeof(hdr)) &&
                hdr[0] == 0x89 && hdr[1] == 'P' && hdr[2] == 'N' && hdr[3] == 'G' &&
                hdr[12] == 'I' && hdr[13] == 'H' && hdr[14] == 'D' && hdr[15] == 'R') {
                const uint32_t w = (uint32_t(hdr[16]) << 24) | (uint32_t(hdr[17]) << 16) |
                                   (uint32_t(hdr[18]) << 8) | uint32_t(hdr[19]);
                const uint32_t h = (uint32_t(hdr[20]) << 24) | (uint32_t(hdr[21]) << 16) |
                                   (uint32_t(hdr[22]) << 8) | uint32_t(hdr[23]);
                if (w > 0 && h > 0 && w <= 8192 && h <= 8192) {
                    return std::max<uint64_t>(4096ull, uint64_t(w) * uint64_t(h) * 4ull);
                }
            }
        }
    }
    return 64ull * 64ull * 4ull; // Safe 16 KiB RGBA8888 fallback when dimensions are unavailable
}

std::string CocosBridge::acquire_texture_ref_locked(std::string_view mod_id,
                                                    std::string_view path,
                                                    uint64_t estimated_bytes,
                                                    bool is_atlas,
                                                    bool add_ref,
                                                    bool& out_need_purge) {
    if (path.empty()) return {};
    const std::string key = make_texture_key(mod_id, path);
    auto& entry = tracked_textures_[key];
    if (entry.path.empty()) {
        entry.mod_id = std::string(mod_id);
        entry.path = std::string(path);
    }
    if (estimated_bytes > entry.estimated_bytes) {
        entry.estimated_bytes = estimated_bytes;
    }
    if (is_atlas) entry.is_atlas = true;
    if (add_ref) ++entry.active_refs;
    entry.last_use_seq = ++texture_use_seq_;
    if (enforce_texture_budget_locked() > 0) {
        out_need_purge = true;
    }
    return key;
}

void CocosBridge::release_texture_ref_locked(const std::string& texture_key) {
    if (texture_key.empty()) return;
    if (auto it = tracked_textures_.find(texture_key); it != tracked_textures_.end()) {
        if (it->second.active_refs > 0) --it->second.active_refs;
        it->second.last_use_seq = ++texture_use_seq_;
    }
}

uint32_t CocosBridge::enforce_texture_budget_locked() {
    if (texture_budget_bytes_ == 0) return 0;
    uint64_t total = 0;
    for (const auto& [_, e] : tracked_textures_) total += e.estimated_bytes;
    uint32_t evicted = 0;
    while (total > texture_budget_bytes_) {
        auto victim = tracked_textures_.end();
        for (auto it = tracked_textures_.begin(); it != tracked_textures_.end(); ++it) {
            if (it->second.active_refs != 0) continue;
            if (victim == tracked_textures_.end()) {
                victim = it;
            } else if (victim->second.is_atlas != it->second.is_atlas) {
                // Evict non-atlas textures before atlases when both are unreferenced.
                if (!it->second.is_atlas) victim = it;
            } else if (it->second.last_use_seq < victim->second.last_use_seq) {
                victim = it;
            }
        }
        if (victim == tracked_textures_.end()) break;
        total = (total > victim->second.estimated_bytes) ? (total - victim->second.estimated_bytes) : 0;
        tracked_textures_.erase(victim);
        ++texture_evictions_;
        ++evicted;
    }
    if (evicted > 0) ++texture_gc_runs_;
    return evicted;
}

uint32_t CocosBridge::reclaim_unused_textures_locked(bool include_atlases) {
    uint32_t evicted = 0;
    for (auto it = tracked_textures_.begin(); it != tracked_textures_.end();) {
        if (it->second.active_refs == 0 && (include_atlases || !it->second.is_atlas)) {
            it = tracked_textures_.erase(it);
            ++texture_evictions_;
            ++evicted;
        } else {
            ++it;
        }
    }
    return evicted;
}

TextureMemorySummary CocosBridge::get_texture_memory_stats(std::string_view mod_id) const {
    std::lock_guard lock(mutex_);
    TextureMemorySummary out{};
    out.budget_bytes = texture_budget_bytes_;
    out.evictions = texture_evictions_;
    out.gc_runs = texture_gc_runs_;
    std::unordered_map<std::string, ModTextureMemoryStats> by_mod;
    for (const auto& [_, e] : tracked_textures_) {
        if (!mod_id.empty() && e.mod_id != mod_id) continue;
        out.total_bytes += e.estimated_bytes;
        ++out.texture_count;
        if (e.is_atlas) ++out.atlas_count;
        if (e.active_refs > 0) ++out.active_ref_textures;
        auto& ms = by_mod[e.mod_id];
        if (ms.mod_id.empty()) ms.mod_id = e.mod_id;
        ms.estimated_bytes += e.estimated_bytes;
        ++ms.texture_count;
        if (e.is_atlas) ++ms.atlas_count;
        if (e.active_refs > 0) ++ms.active_ref_textures;
    }
    out.per_mod.reserve(by_mod.size());
    for (auto& [_, ms] : by_mod) out.per_mod.push_back(std::move(ms));
    std::sort(out.per_mod.begin(), out.per_mod.end(),
              [](const ModTextureMemoryStats& a, const ModTextureMemoryStats& b) {
                  if (a.estimated_bytes != b.estimated_bytes) return a.estimated_bytes > b.estimated_bytes;
                  return a.mod_id < b.mod_id;
              });
    return out;
}

bool CocosBridge::set_texture_memory_budget_bytes(uint64_t budget_bytes) {
    constexpr uint64_t kMinBudget = 256ull * 1024ull;           // 256 KiB floor
    constexpr uint64_t kMaxBudget = 1024ull * 1024ull * 1024ull; // 1 GiB ceiling
    if (budget_bytes < kMinBudget || budget_bytes > kMaxBudget) return false;
    bool need_purge = false;
    std::function<bool()> purge_cb;
    {
        std::lock_guard lock(mutex_);
        texture_budget_bytes_ = budget_bytes;
        if (enforce_texture_budget_locked() > 0) {
            need_purge = true;
            purge_cb = texture_purge_cb_;
        }
    }
    if (need_purge && purge_cb) (void)purge_cb();
    return true;
}

uint32_t CocosBridge::purge_unused_textures() {
    uint32_t evicted = 0;
    std::function<bool()> purge_cb;
    {
        std::lock_guard lock(mutex_);
        evicted = reclaim_unused_textures_locked(/*include_atlases=*/true);
        ++texture_gc_runs_;
        purge_cb = texture_purge_cb_;
    }
    if (purge_cb) (void)purge_cb();
    return evicted;
}

void CocosBridge::set_texture_purge_callback(std::function<bool()> cb) {
    std::lock_guard lock(mutex_);
    texture_purge_cb_ = std::move(cb);
}

void* ui_current_init_scene() noexcept {
    return CocosBridge::current_init_scene();
}

void ui_set_current_init_scene(void* scene) noexcept {
    CocosBridge::set_current_init_scene(scene);
}

} // namespace ark::runtime
