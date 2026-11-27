#include "ui_service/cocos_bridge.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <unordered_set>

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
                                               ArkNodeHandle parent_handle) {
    if (!native_ptr) return kInvalidNodeHandle;
    // The stock parent may remove a Mod node before its scene exit or Mod teardown.
    const bool retained = owned_by_mod && ops_ && ops_->retain_ref(native_ptr);
    for (uint32_t i = 0; i < slots_.size(); ++i) {
        if (!slots_[i].alive) {
            slots_[i].alive = true;
            slots_[i].owned_by_mod = owned_by_mod;
            slots_[i].retained = retained;
            slots_[i].native_ptr = native_ptr;
            slots_[i].owner_scene = owner_scene;
            slots_[i].parent_handle = parent_handle;
            slots_[i].owner_mod_id = std::string(mod_id);
            slots_[i].click_owner_mod_id.clear();
            slots_[i].native_click_id = 0;
            slots_[i].is_draw_node = false;
            return make_handle(slots_[i].generation, i);
        }
    }
    Slot s;
    s.generation = 1;
    s.alive = true;
    s.owned_by_mod = owned_by_mod;
    s.retained = retained;
    s.native_ptr = native_ptr;
    s.owner_scene = owner_scene;
    s.parent_handle = parent_handle;
    s.owner_mod_id = std::string(mod_id);
    s.native_click_id = 0;
    s.is_draw_node = false;
    const uint32_t idx = static_cast<uint32_t>(slots_.size());
    slots_.push_back(std::move(s));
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
    if (!native_ptr || !owner_scene) return kInvalidNodeHandle;
    std::lock_guard lock(mutex_);
    return alloc_handle_locked(native_ptr, owner_scene, true, mod_id, parent_handle);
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

    void* sp = ops_->create_sprite(texture_path);
    if (!sp) return kInvalidNodeHandle;
    ops_->add_child(parent_ptr, sp, z_order);

    std::lock_guard lock(mutex_);
    return alloc_handle_locked(sp, scene_ptr, true, mod_id, parent);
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

    std::lock_guard lock(mutex_);
    const ArkNodeHandle h = alloc_handle_locked(btn, scene_ptr, true, mod_id, parent);
    if (auto* s = resolve_slot_locked(h)) {
        s->native_click_id = cb_id;
    }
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

    std::lock_guard lock(mutex_);
    return alloc_handle_locked(root, scene_ptr, true, mod_id, parent);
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
    {
        std::lock_guard lock(mutex_);
        auto* s = resolve_slot_locked(h);
        if (!s) return false;
        ptr = s->native_ptr;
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
    {
        std::lock_guard lock(mutex_);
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
                if (s.native_click_id != 0) {
                    click_ids.push_back(s.native_click_id);
                    s.native_click_id = 0;
                }
                if (s.retained) to_release.push_back(s.native_ptr);
                s.alive = false;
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

bool CocosBridge::update_parent_handle(ArkNodeHandle node, ArkNodeHandle new_parent) {
    std::lock_guard lock(mutex_);
    auto* n = resolve_slot_locked(node);
    auto* p = resolve_slot_locked(new_parent);
    if (!n || !p) return false;
    n->parent_handle = new_parent;
    if (p->owner_scene) n->owner_scene = p->owner_scene;
    return true;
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
    {
        std::lock_guard lock(mutex_);
        auto* s = resolve_slot_locked(h);
        if (!s) return false;
        ptr = s->native_ptr;
    }
    ops_->set_visible(ptr, visible);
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

size_t CocosBridge::cleanup_scene(void* scene_ptr, bool detach_from_parent) {
    if (!scene_ptr) return 0;
    std::vector<void*> to_detach;
    std::vector<void*> to_release;
    std::vector<uint64_t> click_ids;
    size_t invalidated = 0;

    {
        std::lock_guard lock(mutex_);
        std::unordered_set<ArkNodeHandle> mod_handles;
        for (uint32_t i = 0; i < slots_.size(); ++i) {
            const Slot& s = slots_[i];
            if (s.alive && s.owner_scene == scene_ptr && s.owned_by_mod) {
                mod_handles.insert(make_handle(s.generation, i));
            }
        }
        // Only detach top-level Mod nodes whose managed parent is NOT also being detached
        for (size_t i = slots_.size(); i > 0; --i) {
            Slot& s = slots_[i - 1];
            if (s.alive && s.owner_scene == scene_ptr) {
                const ArkNodeHandle h = make_handle(s.generation, static_cast<uint32_t>(i - 1));
                bars_.erase(h);
                if (s.native_click_id != 0) {
                    click_ids.push_back(s.native_click_id);
                    s.native_click_id = 0;
                }
                if (detach_from_parent && s.owned_by_mod && s.native_ptr &&
                    mod_handles.count(s.parent_handle) == 0) {
                    to_detach.push_back(s.native_ptr);
                }
                if (s.retained) to_release.push_back(s.native_ptr);
                s.alive = false;
                s.native_ptr = nullptr;
                s.owner_scene = nullptr;
                s.parent_handle = kInvalidNodeHandle;
                s.owner_mod_id.clear();
                s.click_owner_mod_id.clear();
                s.is_draw_node = false;
                ++s.generation;
                ++invalidated;
            }
        }
    }

    for (uint64_t cid : click_ids) {
        NativeClickRegistry::instance().remove(cid);
    }

    if (detach_from_parent && ops_) {
        for (void* ptr : to_detach) {
            ops_->remove_from_parent(ptr);
        }
    }
    for (void* retained : to_release) ops_->release_ref(retained);
    if (logger_ && invalidated > 0) {
        logger_->log(ARK_LOG_DEBUG, "CocosBridge",
                     "Scene cleanup detached " + std::to_string(to_detach.size()) +
                         " mod node(s), invalidated " + std::to_string(invalidated) + " handle(s)");
    }
    return invalidated;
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
    ops_->release_ref(lbl);
    if (font_scale > 0.01f && font_scale != 1.0f) {
        ops_->set_scale(lbl, font_scale, font_scale);
    }

    std::lock_guard lock(mutex_);
    return alloc_handle_locked(lbl, scene_ptr, true, mod_id, parent);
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
    {
        std::lock_guard lock(mutex_);
        auto* s = resolve_slot_locked(h);
        if (!s) return false;
        ptr = s->native_ptr;
    }
    return ops_->set_sprite_texture(ptr, texture_path);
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
            uintptr_t vt = 0;
            std::memcpy(&vt, ch, sizeof(vt));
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
    size_t removed = 0;

    {
        std::lock_guard lock(mutex_);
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
                if (s.native_click_id != 0) {
                    click_ids.push_back(s.native_click_id);
                    s.native_click_id = 0;
                }
                if (s.owned_by_mod && s.native_ptr && dead_handles.count(s.parent_handle) == 0) {
                    to_detach.push_back(s.native_ptr);
                }
                if (s.retained) to_release.push_back(s.native_ptr);
                s.alive = false;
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

void* CocosBridge::current_init_scene() noexcept {
    return current_init_scene_slot();
}

void CocosBridge::set_current_init_scene(void* scene) noexcept {
    current_init_scene_slot() = scene;
}

void* ui_current_init_scene() noexcept {
    return CocosBridge::current_init_scene();
}

void ui_set_current_init_scene(void* scene) noexcept {
    CocosBridge::set_current_init_scene(scene);
}

} // namespace ark::runtime
