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
        cbs_.emplace(id, core::owned_callback(std::move(cb)));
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


} // namespace

CocosBridge::CocosBridge(std::unique_ptr<INodeOps> ops, core::ILogger* logger)
    : ops_(std::move(ops)), logger_(logger) {}

CocosBridge::~CocosBridge() {
    for (auto& slot : slots_) {
        if (slot.alive) {
            release_slot_budgets_locked(slot);
            if (slot.native_click_id != 0) {
                NativeClickRegistry::instance().remove(slot.native_click_id);
                slot.native_click_id = 0;
            }
            if (slot.retained && ops_) ops_->release_ref(slot.native_ptr);
        }
    }
    while (!tracked_textures_.empty()) {
        erase_tracked_texture_locked(tracked_textures_.begin());
    }
}

void CocosBridge::release_slot_budgets_locked(Slot& s) noexcept {
    if (s.budget_node_reserved) {
        if (s.owner) {
            if (auto* ledger = s.owner->budget_if_allocated()) {
                ledger->release(core::BudgetBucket::UiNodes, 1);
            }
        } else if (!s.owner_mod_id.empty()) {
            if (auto it = standalone_mod_node_counts_.find(s.owner_mod_id);
                it != standalone_mod_node_counts_.end()) {
                if (it->second > 1) --it->second;
                else standalone_mod_node_counts_.erase(it);
            }
        }
        s.budget_node_reserved = false;
    }
    if (s.budget_overlay_reserved) {
        if (s.owner) {
            if (auto* ledger = s.owner->budget_if_allocated()) {
                ledger->release(core::BudgetBucket::UiOverlays, 1);
            }
        }
        s.budget_overlay_reserved = false;
    }
}

ArkNodeHandle CocosBridge::alloc_handle_locked(void* native_ptr,
                                               void* owner_scene,
                                               bool owned_by_mod,
                                               std::string_view mod_id,
                                               ArkNodeHandle parent_handle,
                                               bool persistent) {
    if (!native_ptr) return kInvalidNodeHandle;
    // A replacement bridge starts with an empty slot array. Do not revive
    // old SDK handles merely because that array starts at index zero again.
    static std::atomic<uint64_t> next_generation{1};
    const auto generation = next_generation.fetch_add(1, std::memory_order_relaxed);
    if (generation > UINT32_MAX) return kInvalidNodeHandle;
    const auto& caller = core::current_owner();
    if (owned_by_mod && caller && !caller->active()) return kInvalidNodeHandle;
    if (owned_by_mod && parent_handle && !resolve_slot_locked(parent_handle)) return kInvalidNodeHandle;
    bool budget_node_reserved = false;
    if (owned_by_mod) {
        if (caller) {
            if (caller->budget().try_reserve(core::BudgetBucket::UiNodes, 1) != core::BudgetRejectCode::Ok) {
                return kInvalidNodeHandle;
            }
            budget_node_reserved = true;
        } else if (!mod_id.empty()) {
            const size_t cap = (mod_id == "ark.mod_manager")
                                   ? kDefaultStandaloneManagerUiNodeCap
                                   : kDefaultStandalonePerModUiNodeCap;
            auto& count = standalone_mod_node_counts_[std::string(mod_id)];
            if (count >= cap) {
                return kInvalidNodeHandle;
            }
            ++count;
            budget_node_reserved = true;
        }
    }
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
            slots_[i].generation = static_cast<uint32_t>(generation);
            slots_[i].alive = true;
            slots_[i].owned_by_mod = owned_by_mod;
            slots_[i].layout_anchor = false;
            slots_[i].retained = retained;
            slots_[i].persistent = persistent;
            slots_[i].native_ptr = native_ptr;
            slots_[i].owner_scene = owner_scene;
            slots_[i].parent_handle = parent_handle;
            slots_[i].owner = owned_by_mod ? caller : nullptr;
            slots_[i].owner_mod_id = std::string(mod_id);
            slots_[i].click_owner_mod_id.clear();
            slots_[i].texture_key.clear();
            slots_[i].native_click_id = 0;
            slots_[i].is_draw_node = false;
            slots_[i].budget_node_reserved = budget_node_reserved;
            slots_[i].budget_overlay_reserved = false;
            if (on_node_wrapped_) on_node_wrapped_(native_ptr);
            return make_handle(slots_[i].generation, i);
        }
    }
    Slot s;
    s.generation = static_cast<uint32_t>(generation);
    s.alive = true;
    s.owned_by_mod = owned_by_mod;
    s.retained = retained;
    s.persistent = persistent;
    s.native_ptr = native_ptr;
    s.owner_scene = owner_scene;
    s.parent_handle = parent_handle;
    s.owner = owned_by_mod ? caller : nullptr;
    s.owner_mod_id = std::string(mod_id);
    s.native_click_id = 0;
    s.is_draw_node = false;
    s.budget_node_reserved = budget_node_reserved;
    s.budget_overlay_reserved = false;
    const uint32_t idx = static_cast<uint32_t>(slots_.size());
    slots_.push_back(std::move(s));
    if (on_node_wrapped_) on_node_wrapped_(native_ptr);
    return make_handle(static_cast<uint32_t>(generation), idx);
}

CocosBridge::Slot* CocosBridge::resolve_slot_locked(ArkNodeHandle h) {
    if (h == kInvalidNodeHandle) return nullptr;
    const uint32_t raw_idx = static_cast<uint32_t>(h & 0xFFFFFFFFull);
    if (raw_idx == 0) return nullptr;
    const uint32_t idx = raw_idx - 1u;
    if (idx >= slots_.size()) return nullptr;
    Slot& s = slots_[idx];
    if (!s.alive || s.generation != handle_gen(h) || !s.native_ptr) return nullptr;
    if (!can_use_slot(s)) return nullptr;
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
    if (!can_use_slot(s)) return nullptr;
    return &s;
}

bool CocosBridge::can_use_slot(const Slot& slot) {
    const auto& caller = core::current_owner();
    if (!caller) return true;
    if (!caller->active()) return false;
    if (!slot.owned_by_mod || slot.layout_anchor || slot.owner == caller) return true;
    return slot.owner && slot.owner->active() && slot.owner == core::native_resource_owner(slot.owner_mod_id);
}

bool CocosBridge::publish_layout_anchor(ArkNodeHandle h) {
    if (core::current_owner()) return false;
    std::lock_guard lock(mutex_);
    auto* slot = resolve_slot_locked(h);
    if (!slot || slot->owner || !slot->owned_by_mod) return false;
    slot->layout_anchor = true;
    return true;
}

ArkNodeHandle CocosBridge::registered_scene_root(void* scene) const {
    if (!scene) return kInvalidNodeHandle;
    std::lock_guard lock(mutex_);
    for (uint32_t i = 0; i < slots_.size(); ++i) {
        const auto& slot = slots_[i];
        if (slot.alive && slot.native_ptr == scene && slot.owner_scene == scene && !slot.owned_by_mod)
            return make_handle(slot.generation, i);
    }
    return kInvalidNodeHandle;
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
        if (s.alive && s.native_ptr == native_ptr && (s.owned_by_mod || s.owner_scene == owner_scene)) {
            if (!can_use_slot(s)) return kInvalidNodeHandle;
            return make_handle(s.generation, i);
        }
    }
    return alloc_handle_locked(native_ptr, owner_scene, false, "");
}

ArkNodeHandle CocosBridge::wrap_mod_node(std::string_view mod_id,
                                         void* native_ptr,
                                         void* owner_scene,
                                         ArkNodeHandle parent_handle) {
    if (!track_nodes(mod_id)) return kInvalidNodeHandle;
    if (!native_ptr) return kInvalidNodeHandle;
    ArkNodeHandle h = kInvalidNodeHandle;
    {
        std::lock_guard lock(mutex_);
        for (uint32_t i = 0; i < slots_.size(); ++i) {
            const auto& slot = slots_[i];
            if (!slot.alive || slot.native_ptr != native_ptr) continue;
            if (!slot.owned_by_mod || !core::same_owner(slot.owner) || slot.owner_mod_id != mod_id) {
                return kInvalidNodeHandle;
            }
            return make_handle(slot.generation, i);
        }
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
    if (!track_nodes(mod_id)) return false;
    if (!ops_ || !on_click) return false;
    void* raw = nullptr;
    uint64_t prev_cb_id = 0;
    {
        std::lock_guard lock(mutex_);
        auto* s = resolve_slot_locked(widget_handle);
        if (!s) return false;
        raw = s->native_ptr;
        if (s->native_click_id && s->click_owner && !core::same_owner(s->click_owner)) return false;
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
        s->click_owner = core::current_owner();
        s->click_owner_mod_id = std::string(mod_id);
    } else {
        NativeClickRegistry::instance().remove(cb_id);
        return false;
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
        if (existing.alive && existing.native_ptr == child && (existing.owned_by_mod || existing.owner_scene == scene_ptr)) {
            if (!can_use_slot(existing)) return kInvalidNodeHandle;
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

ArkNodeHandle CocosBridge::create_visual_tree(std::string_view mod_id,
                                               ArkNodeHandle parent,
                                               ArkNodeHandle source) {
    if (!ops_ || !track_nodes(mod_id)) return kInvalidNodeHandle;
    void* parent_ptr = nullptr;
    void* scene_ptr = nullptr;
    void* source_ptr = nullptr;
    {
        std::lock_guard lock(mutex_);
        const auto* dest = resolve_slot_locked(parent);
        if (!dest) return kInvalidNodeHandle;
        parent_ptr = dest->native_ptr;
        scene_ptr = dest->owner_scene;
        if (source != kInvalidNodeHandle) {
            const auto* src = resolve_slot_locked(source);
            if (!src || src->owner_scene != scene_ptr || !src->native_ptr) return kInvalidNodeHandle;
            source_ptr = src->native_ptr;
        }
    }

    // Copy only visuals, never gameplay state or listeners. Build off-tree so that any
    // unsupported child aborts atomically and Cocos autorelease cleans up the draft.
    void* root = ops_->create_visual(source_ptr);
    if (!root) return kInvalidNodeHandle;
    if (source_ptr) {
        std::vector<std::pair<void*, void*>> pending{{source_ptr, root}};
        std::unordered_set<void*> visited{source_ptr};
        for (size_t i = 0; i < pending.size(); ++i) {
            const auto [src, dst] = pending[i];
            for (void* child : ops_->get_children(src)) {
                if (!child || pending.size() >= 4096 || !visited.insert(child).second) return kInvalidNodeHandle;
                void* copy = ops_->create_visual(child);
                if (!copy) return kInvalidNodeHandle;
                ops_->add_child(dst, copy, ops_->get_local_z_order(child));
                if (ops_->get_parent(copy) != dst) return kInvalidNodeHandle;
                pending.emplace_back(child, copy);
            }
        }
    } else {
        ops_->set_cascade_color(root, true);
        ops_->set_cascade_opacity(root, true);
    }
    ops_->add_child(parent_ptr, root, source_ptr ? ops_->get_local_z_order(source_ptr) : 0);
    if (ops_->get_parent(root) != parent_ptr) return kInvalidNodeHandle;
    if (!source_ptr) {
        const uint16_t pmask = ops_->get_camera_mask(parent_ptr);
        if (pmask != 0 && pmask != 1) {
            ops_->set_camera_mask(root, pmask, true);
        }
    }
    const auto h = wrap_mod_node(mod_id, root, scene_ptr, parent);
    if (h == kInvalidNodeHandle) ops_->remove_from_parent(root);
    return h;
}

ArkNodeHandle CocosBridge::create_sprite(std::string_view mod_id,
                                         ArkNodeHandle parent,
                                         std::string_view texture_path,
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
    if (!sp) {
        if (logger_) {
            logger_->log(ARK_LOG_WARN, "CocosBridge",
                         "create_sprite failed: native Sprite::create returned null for '" +
                             std::string(texture_path) + "' (mod=" + std::string(mod_id) + ")");
        }
        return kInvalidNodeHandle;
    }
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
    bool texture_rejected = false;
    std::function<bool()> purge_cb;
    {
        std::lock_guard lock(mutex_);
        h = alloc_handle_locked(sp, scene_ptr, true, mod_id, parent);
        if (auto* s = resolve_slot_locked(h); s && !tracked_path.empty()) {
            s->texture_key = acquire_texture_ref_locked(mod_id, tracked_path, est_bytes, is_atlas_tex,
                                                        /*add_ref=*/true, need_purge, &texture_rejected);
        }
        if (need_purge) purge_cb = texture_purge_cb_;
    }
    if (texture_rejected && h != kInvalidNodeHandle) {
        if (logger_) {
            logger_->log(ARK_LOG_WARN, "CocosBridge",
                         "create_sprite rejected by texture budget (" + std::to_string(est_bytes) +
                             " B) for '" + tracked_path + "' (mod=" + std::string(mod_id) + ")");
        }
        (void)retire_node_tree(h, /*detach_native=*/true);
        if (need_purge && purge_cb) (void)purge_cb();
        return kInvalidNodeHandle;
    }
    if (!h) {
        ops_->remove_from_parent(sp);
        return kInvalidNodeHandle;
    }
    if (need_purge && purge_cb) (void)purge_cb();
    notify_children_changed(parent);
    return h;
}


ArkNodeHandle CocosBridge::create_native_button(std::string_view mod_id,
                                                ArkNodeHandle parent,
                                                std::string_view normal_tex,
                                                std::string_view pressed_tex,
                                                int z_order,
                                                std::function<void()> on_click) {
    return create_button_impl(mod_id, parent, normal_tex, pressed_tex, z_order, std::move(on_click), false);
}

ArkNodeHandle CocosBridge::create_button_impl(std::string_view mod_id, ArkNodeHandle parent,
                                             std::string_view normal_tex, std::string_view pressed_tex,
                                             int z_order, std::function<void()> on_click, bool silent) {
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

    void* btn = ops_->create_ui_button(normal_tex, pressed_tex);
    if (!btn) return kInvalidNodeHandle;

    uint64_t cb_id = 0;
    if (on_click) {
        cb_id = NativeClickRegistry::instance().add([this, btn, parent, scene_ptr, silent, cb = std::move(on_click)]() {
            if (native_input_gate_ && !native_input_gate_(scene_ptr)) return;
            if (!ops_->is_visible(btn) || ops_->get_parent(btn) != raw_node_of(parent)) return;
            if (!is_visible_in_hierarchy(parent)) return;
            if (silent && !ops_->is_touch_target_enabled(raw_node_of(parent))) return;
            if (!silent) play_ui_sfx(bindings::AudioConstants::kDefaultClickSfxId);
            cb();
        });
        if (!ops_->set_ui_button_click_callback(btn, cb_id, &NativeClickRegistry::dispatch)) {
            NativeClickRegistry::instance().remove(cb_id);
            return kInvalidNodeHandle;
        }
    }

    if (silent) {
        ops_->set_cascade_opacity(btn, true);
        ops_->set_opacity(btn, 0);
        ops_->set_visible(btn, false);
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
    if (!h) {
        if (cb_id) NativeClickRegistry::instance().remove(cb_id);
        ops_->remove_from_parent(btn);
        return kInvalidNodeHandle;
    }
    notify_children_changed(parent);
    return h;
}

ArkNodeHandle CocosBridge::create_touch_region(std::string_view mod_id, ArkNodeHandle anchor,
                                             NodeBounds rect, std::function<void()> on_click) {
    if (!on_click || !std::isfinite(rect.cx) || !std::isfinite(rect.cy) ||
        !std::isfinite(rect.width) || !std::isfinite(rect.height) ||
        rect.width <= 0 || rect.height <= 0) return kInvalidNodeHandle;
    // A child of the actual target inherits every ancestor transform, its
    // clipping chain and its position in Cocos' scene-graph event order.
    // Leave the original widget's listeners intact for native passthrough.
    const auto node = create_button_impl(mod_id, anchor, "img/white.png", "img/white.png",
                                         1, std::move(on_click), true);
    if (!node) return kInvalidNodeHandle;
    const auto tex = get_content_size(node);
    if (!tex || !(tex->x > 0 && tex->y > 0)) {
        remove_node(node);
        return kInvalidNodeHandle;
    }
    set_anchor(node, 0.5f, 0.5f);
    if (track_touch_target_) track_touch_target_(raw_node_of(anchor));
    TouchRegion region{anchor, rect, {-1, -1}, *tex};
    if (!update_touch_region(node, region)) {
        remove_node(node);
        return kInvalidNodeHandle;
    }
    touch_regions_.emplace(node, region);
    return node;
}

bool CocosBridge::update_touch_region(ArkNodeHandle node, TouchRegion& region) {
    void* child = raw_node_of(node);
    void* parent = raw_node_of(region.anchor);
    if (!child || !parent || ops_->get_parent(child) != parent) return false;
    const auto size = ops_->get_content_size(parent);
    const bool enabled = size.x > 0 && size.y > 0 && std::isfinite(size.x) && std::isfinite(size.y) &&
                         ops_->is_touch_target_enabled(parent);
    if (enabled && (size.x != region.previous_size.x || size.y != region.previous_size.y)) {
        const auto& r = region.rect;
        ops_->set_position(child, size.x * r.cx, size.y * r.cy);
        ops_->set_scale(child, size.x * r.width / region.texture_size.x,
                                size.y * r.height / region.texture_size.y);
        region.previous_size = size;
    }
    if (ops_->is_visible(child) != enabled) ops_->set_visible(child, enabled);
    return true;
}

void CocosBridge::refresh_touch_regions() {
    // Called on the same GL thread as registration. Position/rotation/zoom
    // require no writes. Only a change in local content size needs a refit.
    std::vector<ArkNodeHandle> detached;
    std::erase_if(touch_regions_, [&](auto& entry) {
        if (update_touch_region(entry.first, entry.second)) return false;
        if (is_valid(entry.first)) detached.push_back(entry.first);
        return true;
    });
    // An owned button is retained even if the game detaches its parent.
    // Retire its handle and callback so clients can bind a replacement.
    for (auto node : detached) remove_node(node);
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

bool CocosBridge::retire_node_tree(ArkNodeHandle h, bool detach_native, bool children_only) {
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

        if (children_only) {
            dead_handles.erase(h);
            dead_ptrs.erase(ptr);
        }
        // A borrowed ancestor cannot authorize destruction of another instance's subtree.
        if ((detach_native || children_only) && core::current_owner()) {
            for (auto handle : dead_handles) {
                const auto* slot = resolve_slot_locked(handle);
                if (!slot || slot->layout_anchor) return false;
            }
        }

        // Atomically invalidate the selected subtree before touching Cocos memory.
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
                release_slot_budgets_locked(s);
                s.alive = false;
                s.persistent = false;
                s.native_ptr = nullptr;
                s.owner_scene = nullptr;
                s.parent_handle = kInvalidNodeHandle;
                s.owner.reset();
                s.owner_mod_id.clear();
                s.click_owner.reset();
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

bool CocosBridge::invalidate_children_of(ArkNodeHandle parent) {
    return retire_node_tree(parent, false, true);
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
    ArkNodeHandle root_destroyed = 0;
    NodeInvalidatedCallback root_callback;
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
            if (slot.owner_scene == raw_node) { root_destroyed = handle; root_callback = on_root_destroyed_; }
            if (slot.native_click_id) click_ids.push_back(slot.native_click_id);
            bars_.erase(handle);
            sliders_.erase(handle);
            std::erase_if(persistent_overlays_, [handle](const auto& entry) { return entry.handle == handle; });
            if (!slot.texture_key.empty()) release_texture_ref_locked(slot.texture_key);
            release_slot_budgets_locked(slot);
            const auto next_generation = slot.generation + 1;
            slot = {};
            slot.generation = next_generation;
        }
    }
    for (const auto id : click_ids) NativeClickRegistry::instance().remove(id);
    if (root_destroyed) {
        cleanup_scene(raw_node, false);
        if (root_callback) root_callback(root_destroyed, raw_node);
    }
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

void CocosBridge::set_root_destroyed_callback(NodeInvalidatedCallback cb) {
    std::lock_guard lock(mutex_);
    on_root_destroyed_ = std::move(cb);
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
                release_slot_budgets_locked(s);
                s.alive = false;
                s.persistent = false;
                s.native_ptr = nullptr;
                s.owner_scene = nullptr;
                s.parent_handle = kInvalidNodeHandle;
                s.owner.reset();
                s.owner_mod_id.clear();
                s.click_owner.reset();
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
            if (s.alive && s.owned_by_mod && s.owner_mod_id == mod_id && s.owner == core::current_owner()) {
                dead_handles.insert(make_handle(s.generation, i));
                if (s.native_ptr) seed_ptrs.push_back(s.native_ptr);
            } else if (s.alive && s.native_click_id != 0 &&
                       ((s.click_owner_mod_id == mod_id && s.click_owner == core::current_owner()) || (!s.owned_by_mod && s.owner_mod_id == mod_id && s.owner == core::current_owner()))) {
                borrowed_click_ids.push_back(s.native_click_id);
                s.native_click_id = 0;
                s.click_owner.reset();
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
                release_slot_budgets_locked(s);
                s.alive = false;
                s.persistent = false;
                s.native_ptr = nullptr;
                s.owner_scene = nullptr;
                s.parent_handle = kInvalidNodeHandle;
                s.owner.reset();
                s.owner_mod_id.clear();
                s.click_owner.reset();
                s.click_owner_mod_id.clear();
                s.is_draw_node = false;
                ++s.generation;
                ++removed;
            }
        }
        persistent_overlays_.erase(
            std::remove_if(persistent_overlays_.begin(), persistent_overlays_.end(),
                           [&](const PersistentOverlayEntry& e) {
                               return (e.mod_id == mod_id && e.owner == core::current_owner()) || dead_handles.count(e.handle) > 0;
                           }),
            persistent_overlays_.end());
        // Reclaim all unreferenced textures belonging to the unloaded mod.
        for (auto it = tracked_textures_.begin(); it != tracked_textures_.end();) {
            if (it->second.mod_id == mod_id && it->second.owner == core::current_owner() && it->second.active_refs == 0) {
                auto victim = it++;
                erase_tracked_texture_locked(victim);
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

} // namespace ark::runtime
