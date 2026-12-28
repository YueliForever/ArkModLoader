#pragma once

#include <algorithm>
#include <cmath>
#include <memory>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "ui_service/cocos_bridge.hpp"

namespace ark::tests {

struct MockNode {
    std::string tag;
    std::string text;
    ark::runtime::Vec2f pos{0.0f, 0.0f};
    float pos_z = 0.0f;
    ark::runtime::Vec2f scale{1.0f, 1.0f};
    float scale_z = 1.0f;
    ark::runtime::Vec2f anchor{0.5f, 0.5f};
    ark::runtime::Vec2f size{100.0f, 100.0f};
    float rotation = 0.0f;
    ArkVec3 rot_3d{0.0f, 0.0f, 0.0f};
    bool visible = true;
    bool ignore_anchor = false;
    bool cascade_opacity = false;
    bool cascade_color = false;
    uint8_t opacity = 255;
    ark::runtime::Color3u8 color{255, 255, 255};
    uint16_t camera_mask = 1;
    int z_order = 0;
    float global_z = 0.0f;
    uint32_t blend_src = 0x0302u;
    uint32_t blend_dst = 0x0303u;
    bool flip_x = false;
    bool flip_y = false;
    std::array<float, 4> texture_rect{0.0f, 0.0f, 0.0f, 0.0f};
    bool clipping_inverted = false;
    float clipping_alpha_threshold = 1.0f;
    int retained_refs = 0;
    bool detached = false;
    uint64_t native_click_cb_id = 0;
    void (*native_click_dispatch)(uint64_t) = nullptr;
    std::function<void()> vanilla_click;
    MockNode* parent = nullptr;
    std::vector<MockNode*> children;
    std::unordered_map<std::string, MockNode*> named_children;
    std::unordered_map<std::string, float> shader_floats;
    std::vector<ark::runtime::DrawVertex> draw_verts;
    std::array<float, 16> draw_world{};
    std::string texture;
    std::optional<ark::runtime::SpriteAtlasFrame> atlas_frame;
    // Trailing zeroed padding so NativeView reads (e.g. GameBackgroundView::hp_bar at 0x2c8)
    // against synthetic MockNode fixtures stay strictly in-bounds under AddressSanitizer.
    std::array<uint8_t, 0x400> native_layout_pad{};
};

class MockNodeOps final : public ark::runtime::INodeOps {
public:
    std::vector<std::unique_ptr<MockNode>> owned_nodes;
    std::unordered_set<void*> known_nodes;
    std::unordered_map<void*, void*> parent_map;
    std::unordered_map<void*, std::vector<void*>> children_map;
    ark::runtime::Vec2f visible_size{1280.0f, 720.0f};
    int detach_calls = 0;
    std::vector<int> played_sfx_ids;
    std::vector<std::string> preloaded_plists;
    std::unordered_map<void*, void*> dialog_v2_content_map;
    bool draw_node_supported = true;
    bool simulate_native_cocos_ops = false;
    std::function<bool(void*)> button_release_dispatcher;
    std::function<void(MockNode*, std::string_view)> on_set_sprite_texture;

    bool supports_draw_node() const noexcept override { return draw_node_supported; }
    bool is_native_cocos_node_ops() const noexcept override { return simulate_native_cocos_ops; }

    bool preload_sprite_frames(std::string_view plist_path) override {
        if (plist_path.empty()) return false;
        preloaded_plists.emplace_back(plist_path);
        return true;
    }

    bool apply_sprite_atlas_frame(void* sprite, const ark::runtime::SpriteAtlasFrame& frame) override {
        if (!sprite || !known_nodes.count(sprite)) return false;
        auto* n = static_cast<MockNode*>(sprite);
        n->atlas_frame = frame;
        n->size = {frame.w, frame.h};
        return true;
    }

    MockNode* alloc_node(std::string tag) {
        auto n = std::make_unique<MockNode>();
        n->tag = std::move(tag);
        MockNode* ptr = n.get();
        known_nodes.insert(ptr);
        owned_nodes.push_back(std::move(n));
        return ptr;
    }

    void register_external_node(MockNode* n) {
        if (n) known_nodes.insert(n);
    }

    bool set_sprite_texture(void* sprite, std::string_view tex) override {
        if (auto* n = as_mock(sprite)) {
            n->texture = std::string(tex);
            if (on_set_sprite_texture) on_set_sprite_texture(n, tex);
            return true;
        }
        return false;
    }

    MockNode* as_mock(void* ptr) const {
        return (ptr && known_nodes.count(ptr)) ? static_cast<MockNode*>(ptr) : nullptr;
    }

    void* create_visual(void* source) override {
        if (!source) return alloc_node("canvas");
        const auto* src = as_mock(source);
        if (!src) return nullptr;
        auto* copy = alloc_node(src->tag);
        copy->texture = src->texture;
        copy->texture_rect = src->texture_rect;
        copy->atlas_frame = src->atlas_frame;
        copy->pos = src->pos;
        copy->pos_z = src->pos_z;
        copy->scale = src->scale;
        copy->scale_z = src->scale_z;
        copy->rotation = src->rotation;
        copy->rot_3d = src->rot_3d;
        copy->anchor = src->anchor;
        copy->size = src->size;
        copy->color = src->color;
        copy->opacity = src->opacity;
        copy->visible = src->visible;
        copy->cascade_color = src->cascade_color;
        copy->cascade_opacity = src->cascade_opacity;
        copy->blend_src = src->blend_src;
        copy->blend_dst = src->blend_dst;
        copy->global_z = src->global_z;
        copy->camera_mask = src->camera_mask;
        return copy;
    }

    void* create_sprite(std::string_view tex) override {
        MockNode* n = alloc_node("sprite:" + std::string(tex));
        n->texture = std::string(tex);
        if (tex.find("dialogbase.png") != std::string_view::npos) {
            n->size = {801.0f, 691.0f};
        } else if (tex.find("dialogtop.png") != std::string_view::npos) {
            n->size = {801.0f, 159.0f};
        } else if (tex.find("mod_row_card.png") != std::string_view::npos) {
            n->size = {1488.0f, 144.0f};
        } else if (tex.find("mod_status_gem.png") != std::string_view::npos) {
            n->size = {16.0f, 92.0f};
        } else if (tex.find("btn_locked.png") != std::string_view::npos) {
            n->size = {284.0f, 76.0f};
        } else if (tex.find("btn_primary") != std::string_view::npos ||
                   tex.find("btn_secondary") != std::string_view::npos ||
                   tex.find("btn_danger") != std::string_view::npos) {
            n->size = {224.0f, 76.0f};
        } else if (tex.find("footer_primary") != std::string_view::npos ||
                   tex.find("footer_secondary") != std::string_view::npos) {
            n->size = {432.0f, 92.0f};
        } else if (tex.find("button_single") != std::string_view::npos) {
            n->size = {788.0f, 58.0f};
        } else if (tex.find("button_secondary_pressed") != std::string_view::npos) {
            n->size = {1176.0f, 88.0f};
        } else if (tex.find("button_secondary") != std::string_view::npos) {
            n->size = {784.0f, 58.0f};
        } else if (tex.find("button_dual") != std::string_view::npos) {
            n->size = {395.0f, 58.0f};
        } else if (tex.find("mod_manager_button") != std::string_view::npos ||
                   tex.find("themes-btn") != std::string_view::npos) {
            n->size = {122.67f, 90.0f};
        } else if (tex.find("white.png") != std::string_view::npos) {
            n->size = {2.0f, 2.0f};
        }
        return n;
    }
    void* load_csb(std::string_view csb) override {
        MockNode* root = alloc_node("csb:" + std::string(csb));
        root->ignore_anchor = true;
        if (csb == "layouts/dialog/Dialog.csb") {
            MockNode* base = alloc_node("base");
            base->size = {801.0f, 691.0f};
            add_child(root, base, 0);
            root->named_children["base"] = base;
            MockNode* title = alloc_node("title");
            add_child(root, title, 1);
            root->named_children["title"] = title;
        }
        return root;
    }
    void* create_label(std::string_view text) override {
        MockNode* n = alloc_node("label");
        n->text = std::string(text);
        return n;
    }
    bool set_text(void* n, std::string_view text) override {
        auto* m = as_mock(n);
        if (!m) return false;
        m->text = std::string(text);
        return true;
    }
    std::optional<std::string> get_text(void* n) override {
        const auto* node = as_mock(n);
        return node ? std::optional{node->text} : std::nullopt;
    }
    void* create_ui_button(std::string_view normal_tex, std::string_view /*pressed_tex*/) override {
        MockNode* n = alloc_node("uibtn:" + std::string(normal_tex));
        if (normal_tex.find("mod_manager_button") != std::string_view::npos ||
            normal_tex.find("themes-btn") != std::string_view::npos) {
            n->size = {122.67f, 90.0f};
        }
        return n;
    }
    bool set_ui_button_click_callback(void* btn, uint64_t cb_id, void (*dispatch_fn)(uint64_t)) override {
        auto* m = as_mock(btn);
        if (!m) return false;
        m->native_click_cb_id = cb_id;
        m->native_click_dispatch = dispatch_fn;
        return true;
    }
    void simulate_native_click(MockNode* btn) {
        if (!btn) return;
        if (button_release_dispatcher && button_release_dispatcher(btn)) {
            return;
        }
        if (btn->vanilla_click) {
            btn->vanilla_click();
            return;
        }
        if (btn->native_click_dispatch && btn->native_click_cb_id != 0) {
            btn->native_click_dispatch(btn->native_click_cb_id);
        }
    }
    void* get_child_by_name(void* parent, std::string_view name) override {
        auto* p = as_mock(parent);
        if (!p) return nullptr;
        auto it = p->named_children.find(std::string(name));
        return it == p->named_children.end() ? nullptr : it->second;
    }
    void* get_parent(void* node) override {
        auto it = parent_map.find(node);
        return it == parent_map.end() ? nullptr : it->second;
    }
    std::vector<void*> get_children(void* parent) override {
        auto it = children_map.find(parent);
        return it == children_map.end() ? std::vector<void*>{} : it->second;
    }
    void* get_dialog_v2_content_node(void* dialog_root) override {
        auto it = dialog_v2_content_map.find(dialog_root);
        return it == dialog_v2_content_map.end() ? nullptr : it->second;
    }
    std::string get_name(void* node) override {
        auto* m = as_mock(node);
        return m ? m->tag : std::string{};
    }
    ark::runtime::Vec2f get_visible_size() override { return visible_size; }
    bool play_sfx(int sfx_id) override { played_sfx_ids.push_back(sfx_id); return true; }
    void add_child(void* parent, void* child, int z) override {
        if (!child) return;
        parent_map[child] = parent;
        if (parent) children_map[parent].push_back(child);
        if (auto* c = as_mock(child)) {
            c->parent = as_mock(parent);
            c->z_order = z;
            if (auto* p = as_mock(parent)) p->children.push_back(c);
        }
    }
    void remove_from_parent(void* node) override {
        if (!node) return;
        if (auto pit = parent_map.find(node); pit != parent_map.end()) {
            void* p = pit->second;
            if (auto cit = children_map.find(p); cit != children_map.end()) {
                auto& vec = cit->second;
                vec.erase(std::remove(vec.begin(), vec.end(), node), vec.end());
            }
            parent_map.erase(pit);
        }
        if (auto* n = as_mock(node)) {
            if (n->parent) {
                auto& ch = n->parent->children;
                ch.erase(std::remove(ch.begin(), ch.end(), n), ch.end());
            }
            n->detached = true;
            n->parent = nullptr;
        }
        ++detach_calls;
    }
    void set_position(void* n, float x, float y) override { if (auto* m = as_mock(n)) m->pos = {x, y}; }
    ark::runtime::Vec2f get_position(void* n) override { auto* m = as_mock(n); return m ? m->pos : ark::runtime::Vec2f{}; }
    void set_scale(void* n, float sx, float sy) override { if (auto* m = as_mock(n)) m->scale = {sx, sy}; }
    ark::runtime::Vec2f get_scale(void* n) override { auto* m = as_mock(n); return m ? m->scale : ark::runtime::Vec2f{1.0f, 1.0f}; }
    void set_rotation(void* n, float deg) override { if (auto* m = as_mock(n)) { m->rotation = deg; m->rot_3d.z = deg; } }
    bool set_transform_3d(void* n, ArkNodeTransform3D kind, const ArkVec3& v) override {
        auto* m = as_mock(n);
        if (!m) return false;
        if (kind == ARK_NODE_POSITION_3D) {
            m->pos = {v.x, v.y};
            m->pos_z = v.z;
            return true;
        }
        if (kind == ARK_NODE_ROTATION_3D) {
            m->rot_3d = v;
            m->rotation = v.z;
            return true;
        }
        if (kind == ARK_NODE_SCALE_3D) {
            m->scale = {v.x, v.y};
            m->scale_z = v.z;
            return true;
        }
        return false;
    }
    void set_anchor(void* n, float ax, float ay) override { if (auto* m = as_mock(n)) m->anchor = {ax, ay}; }
    ark::runtime::Vec2f get_anchor(void* n) override { auto* m = as_mock(n); return m ? m->anchor : ark::runtime::Vec2f{0.5f, 0.5f}; }
    bool is_ignore_anchor_point(void* n) override { auto* m = as_mock(n); return m ? m->ignore_anchor : true; }
    bool retain_ref(void* n) override {
        auto* node = as_mock(n);
        if (!node) return false;
        ++node->retained_refs;
        return true;
    }
    void release_ref(void* n) override {
        auto* node = as_mock(n);
        if (node && node->retained_refs > 0) --node->retained_refs;
    }
    void set_content_size(void* n, float w, float h) override { if (auto* m = as_mock(n)) m->size = {w, h}; }
    ark::runtime::Vec2f get_content_size(void* n) override { auto* m = as_mock(n); return m ? m->size : ark::runtime::Vec2f{}; }
    void set_visible(void* n, bool v) override { if (auto* m = as_mock(n)) m->visible = v; }
    bool is_visible(void* n) override { auto* m = as_mock(n); return m ? m->visible : true; }
    float get_rotation(void* n) override { auto* m = as_mock(n); return m ? m->rotation : 0; }
    void set_opacity(void* n, uint8_t o) override { if (auto* m = as_mock(n)) m->opacity = o; }
    uint8_t get_opacity(void* n) override { auto* m = as_mock(n); return m ? m->opacity : 255u; }
    void set_cascade_opacity(void* n, bool en) override { if (auto* m = as_mock(n)) m->cascade_opacity = en; }
    bool is_cascade_opacity(void* n) override { auto* m = as_mock(n); return m ? m->cascade_opacity : false; }
    void set_cascade_color(void* n, bool en) override { if (auto* m = as_mock(n)) m->cascade_color = en; }
    bool is_cascade_color(void* n) override { auto* m = as_mock(n); return m ? m->cascade_color : false; }
    void set_color(void* n, ark::runtime::Color3u8 c) override { if (auto* m = as_mock(n)) m->color = c; }
    ark::runtime::Color3u8 get_color(void* n) override {
        auto* m = as_mock(n);
        return m ? m->color : ark::runtime::Color3u8{255u, 255u, 255u};
    }
    void set_local_z_order(void* n, int z) override { if (auto* m = as_mock(n)) m->z_order = z; }
    int get_local_z_order(void* n) override { auto* m = as_mock(n); return m ? m->z_order : 0; }
    void set_global_z_order(void* n, float z) override { if (auto* m = as_mock(n)) m->global_z = z; }
    float get_global_z_order(void* n) override { auto* m = as_mock(n); return m ? m->global_z : 0.0f; }
    bool set_sprite_blend_func(void* n, uint32_t src, uint32_t dst) override {
        auto* m = as_mock(n);
        if (!m) return false;
        m->blend_src = src;
        m->blend_dst = dst;
        return true;
    }
    std::optional<std::array<uint32_t, 2>> get_sprite_blend_func(void* n) override {
        auto* m = as_mock(n);
        return m ? std::optional<std::array<uint32_t, 2>>{{m->blend_src, m->blend_dst}} : std::nullopt;
    }
    bool set_sprite_flipped(void* n, bool fx, bool fy) override {
        auto* m = as_mock(n);
        if (!m) return false;
        m->flip_x = fx;
        m->flip_y = fy;
        return true;
    }
    bool set_sprite_texture_rect(void* n, float x, float y, float w, float h) override {
        auto* m = as_mock(n);
        if (!m) return false;
        m->texture_rect = {x, y, w, h};
        m->size = {w, h};
        return true;
    }
    bool set_clipping_params(void* n, bool inv, float thr) override {
        auto* m = as_mock(n);
        if (!m) return false;
        m->clipping_inverted = inv;
        m->clipping_alpha_threshold = thr;
        return true;
    }
    void* create_native_label(std::string_view text, std::string_view font_name, float /*font_size*/) override {
        MockNode* n = alloc_node("native_label:" + std::string(font_name));
        n->text = std::string(text);
        return n;
    }
    bool set_camera_mask(void* n, uint16_t mask, bool apply_children) override {
        auto* m = as_mock(n);
        if (!m) return false;
        m->camera_mask = mask;
        if (apply_children) {
            for (MockNode* child : m->children) {
                set_camera_mask(child, mask, true);
            }
        }
        return true;
    }
    uint16_t get_camera_mask(void* n) override {
        auto* m = as_mock(n);
        return m ? m->camera_mask : 0;
    }
    bool set_shader_float(void* n, std::string_view u, float v) override {
        auto* m = as_mock(n);
        if (!m) return false;
        m->shader_floats[std::string(u)] = v;
        return true;
    }
    void* create_draw_node(int /*default_line_width*/ = 2) override {
        return alloc_node("drawnode");
    }
    bool draw_node_append_triangles(void* dn, const ark::runtime::DrawVertex* verts, size_t count) override {
        auto* m = as_mock(dn);
        if (!m || !verts || count == 0) return false;
        m->draw_verts.insert(m->draw_verts.end(), verts, verts + count);
        return true;
    }
    bool draw_node_replace_triangles(void* dn, std::span<const ark::runtime::DrawVertex> verts) override {
        auto* m = as_mock(dn);
        if (!m) return false;
        m->draw_verts.assign(verts.begin(), verts.end());
        return true;
    }
    bool place_draw_node_in_world(void* dn, void*, void* camera, const std::array<float, 16>& world) override {
        auto* m = as_mock(dn);
        if (!m || !camera) return false;
        m->draw_world = world;
        return true;
    }
    bool draw_node_clear(void* dn) override {
        auto* m = as_mock(dn);
        if (!m) return false;
        m->draw_verts.clear();
        return true;
    }
    size_t draw_node_vertex_count(void* dn) const override {
        auto* m = as_mock(dn);
        return m ? m->draw_verts.size() : 0;
    }
};

} // namespace ark::tests
