/**
 * Standalone Story Extension — Native VN Assets, Graph Overlay & Progress Gates.
 *
 * Compiles strictly against `sdk/c_api/` ONLY (zero `core/`, `runtime/`, `bindings/`, or `lua.h`).
 */

#include "story_engine.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <unordered_set>

namespace ark_story_ext {
namespace {

namespace fs = std::filesystem;

constexpr std::string_view kNativeVnScriptPrefix = "app-data/story/vn/";
constexpr std::string_view kNativeVnResPrefix = "app-data/story/vn/res/";

bool fail(std::string* out_error, std::string_view msg) {
    if (out_error) *out_error = std::string(msg);
    return false;
}

bool is_safe_relative_name(std::string_view name) noexcept {
    if (name.empty() || name.size() > 160) return false;
    if (name[0] == '/' || name[0] == '\\' || name[0] == '.') return false;
    if (name.find("..") != std::string_view::npos) return false;
    for (unsigned char c : name) {
        if (c < 0x20 || c == ':' || c == '*' || c == '?' || c == '"' || c == '<' || c == '>' || c == '|') {
            return false;
        }
    }
    return true;
}

std::string normalize_slash(std::string_view sv) {
    std::string out(sv);
    for (char& c : out) {
        if (c == '\\') c = '/';
    }
    return out;
}

std::string sanitize_slug(std::string_view sv) {
    std::string out;
    out.reserve(sv.size());
    for (unsigned char c : sv) {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.') {
            out.push_back(static_cast<char>(c));
        } else {
            out.push_back('_');
        }
    }
    return out.empty() ? "item" : out;
}

std::string vfs_sub_owner(std::string_view owner_mod_id) {
    return "vn." + std::string(owner_mod_id);
}

std::string normalize_vn_script_key(std::string_view raw) {
    std::string s = normalize_slash(raw);
    while (!s.empty() && s.front() == '/') s.erase(s.begin());
    if (s.starts_with(kNativeVnScriptPrefix)) return s;
    return std::string(kNativeVnScriptPrefix) + s;
}

constexpr const char* kStoryProgressHideLockedPatchKey = "StoryProgress.hide_locked_entries";

} // namespace

void StandaloneStoryExtension::sync_progress_gates_locked() {
    const bool want = !hide_locked_requesters_.empty();
    if (!progress_gates_bound_ || want == progress_gates_patched_) return;
    if (!sdk_.bound() || !sdk_.binding()) return;

    if (want) {
        if (sdk_.binding()->apply_code_patch &&
            sdk_.binding()->apply_code_patch(sdk_.ctx(), kStoryProgressHideLockedPatchKey)) {
            progress_gates_patched_ = true;
        }
    } else {
        if (sdk_.binding()->restore_code_patch &&
            sdk_.binding()->restore_code_patch(sdk_.ctx(), kStoryProgressHideLockedPatchKey)) {
            progress_gates_patched_ = false;
        }
    }
}

bool StandaloneStoryExtension::mount_native_vn_asset(std::string_view owner_mod_id,
                                                     std::string_view asset_name,
                                                     std::string_view host_file_path,
                                                     int32_t priority,
                                                     std::string* out_error) {
    if (owner_mod_id.empty()) return fail(out_error, "owner_mod_id required");
    if (!sdk_.bound() || !sdk_.vfs() || !sdk_.vfs()->mount_file_scoped) return fail(out_error, "VirtualFileSystem not bound to StoryService");
    if (!is_safe_relative_name(asset_name)) return fail(out_error, "invalid VN asset_name");
    if (host_file_path.empty()) return fail(out_error, "host_file_path required");

    const std::string clean_name = normalize_slash(asset_name);
    const std::string vpath = std::string(kNativeVnResPrefix) + clean_name;
    const std::string sub = vfs_sub_owner(owner_mod_id);
    const std::string hpath(host_file_path);
    if (!sdk_.vfs()->mount_file_scoped(sdk_.ctx(), sub.c_str(), priority, vpath.c_str(), hpath.c_str())) {
        return fail(out_error, "VFS rejected native VN asset mount");
    }
    if (services_ && services_->vfs_purge_game_path_cache) services_->vfs_purge_game_path_cache();

    std::lock_guard lock(ext_mutex_);
    std::erase_if(mounted_assets_, [&](const MountedVnAssetInfo& a) {
        return a.owner_mod_id == owner_mod_id && a.virtual_path == vpath;
    });
    mounted_assets_.push_back({std::string(owner_mod_id), "res", clean_name, vpath, hpath, priority});
    return true;
}

bool StandaloneStoryExtension::mount_native_vn_audio(std::string_view owner_mod_id,
                                                     std::string_view audio_key,
                                                     std::string_view host_file_path,
                                                     int32_t priority,
                                                     std::string* out_error) {
    if (owner_mod_id.empty()) return fail(out_error, "owner_mod_id required");
    if (!sdk_.bound() || !sdk_.vfs() || !sdk_.vfs()->mount_file_scoped) return fail(out_error, "VirtualFileSystem not bound to StoryService");
    if (!is_safe_relative_name(audio_key)) return fail(out_error, "invalid VN audio_key");
    if (host_file_path.empty()) return fail(out_error, "host_file_path required");

    const std::string vpath = normalize_slash(audio_key);
    const std::string sub = vfs_sub_owner(owner_mod_id);
    const std::string hpath(host_file_path);
    if (!sdk_.vfs()->mount_file_scoped(sdk_.ctx(), sub.c_str(), priority, vpath.c_str(), hpath.c_str())) {
        return fail(out_error, "VFS rejected native VN audio mount");
    }
    if (services_ && services_->vfs_purge_game_path_cache) services_->vfs_purge_game_path_cache();

    std::lock_guard lock(ext_mutex_);
    std::erase_if(mounted_assets_, [&](const MountedVnAssetInfo& a) {
        return a.owner_mod_id == owner_mod_id && a.virtual_path == vpath;
    });
    mounted_assets_.push_back({std::string(owner_mod_id), "audio", vpath, vpath, hpath, priority});
    return true;
}

bool StandaloneStoryExtension::mount_native_vn_script(std::string_view owner_mod_id,
                                                      std::string_view script_name,
                                                      std::string_view host_file_path,
                                                      int32_t priority,
                                                      std::string* out_error) {
    if (owner_mod_id.empty()) return fail(out_error, "owner_mod_id required");
    if (!sdk_.bound() || !sdk_.vfs() || !sdk_.vfs()->mount_file_scoped) return fail(out_error, "VirtualFileSystem not bound to StoryService");
    if (!is_safe_relative_name(script_name)) return fail(out_error, "invalid VN script_name");
    if (host_file_path.empty()) return fail(out_error, "host_file_path required");

    const std::string clean_name = normalize_slash(script_name);
    const std::string vpath = normalize_vn_script_key(clean_name);
    const std::string sub = vfs_sub_owner(owner_mod_id);
    const std::string hpath(host_file_path);
    if (!sdk_.vfs()->mount_file_scoped(sdk_.ctx(), sub.c_str(), priority, vpath.c_str(), hpath.c_str())) {
        return fail(out_error, "VFS rejected native VN script mount");
    }
    if (services_ && services_->vfs_purge_game_path_cache) services_->vfs_purge_game_path_cache();

    std::lock_guard lock(ext_mutex_);
    std::erase_if(mounted_assets_, [&](const MountedVnAssetInfo& a) {
        return a.owner_mod_id == owner_mod_id && a.virtual_path == vpath;
    });
    mounted_assets_.push_back({std::string(owner_mod_id), "script", clean_name, vpath, hpath, priority});
    return true;
}

bool StandaloneStoryExtension::mount_native_vn_script_text(std::string_view owner_mod_id,
                                                           std::string_view script_name,
                                                           std::string_view script_text,
                                                           int32_t priority,
                                                           std::string* out_error) {
    if (owner_mod_id.empty()) return fail(out_error, "owner_mod_id required");
    if (!is_safe_relative_name(script_name)) return fail(out_error, "invalid VN script_name");
    if (script_text.empty()) return fail(out_error, "script_text must not be empty");
    if (vn_script_cache_dir_.empty()) {
        return fail(out_error, "script_cache_dir not configured for inline VN script mount");
    }

    std::error_code ec;
    const fs::path mod_dir = fs::path(vn_script_cache_dir_) / sanitize_slug(owner_mod_id);
    fs::create_directories(mod_dir, ec);
    const fs::path dst = mod_dir / (sanitize_slug(script_name) + ".vn");
    const fs::path tmp = mod_dir / (sanitize_slug(script_name) + ".vn.tmp");
    {
        std::ofstream ofs(tmp, std::ios::binary | std::ios::trunc);
        if (!ofs.is_open()) return fail(out_error, "failed to write cached VN script");
        ofs.write(script_text.data(), static_cast<std::streamsize>(script_text.size()));
        if (!ofs.good()) return fail(out_error, "failed writing cached VN script bytes");
    }
    fs::rename(tmp, dst, ec);
    if (ec) {
        fs::remove(dst, ec);
        fs::rename(tmp, dst, ec);
        if (ec) return fail(out_error, "failed finalizing cached VN script");
    }
    return mount_native_vn_script(owner_mod_id, script_name, dst.string(), priority, out_error);
}

bool StandaloneStoryExtension::register_native_vn_script_override(std::string_view owner_mod_id,
                                                                  std::string_view target_script_name,
                                                                  std::string_view replacement_vfs_path,
                                                                  std::string* out_error) {
    if (owner_mod_id.empty()) return fail(out_error, "owner_mod_id required");
    if (!is_safe_relative_name(target_script_name)) return fail(out_error, "invalid target_script_name");
    if (!is_safe_relative_name(replacement_vfs_path)) return fail(out_error, "invalid replacement_vfs_path");

    const std::string key = normalize_vn_script_key(target_script_name);
    const std::string rep = normalize_vn_script_key(replacement_vfs_path);

    std::lock_guard lock(ext_mutex_);
    auto& stack = script_overrides_[key];
    std::erase_if(stack, [&](const VnScriptOverrideEntry& e) { return e.owner_mod_id == owner_mod_id; });
    stack.push_back({std::string(owner_mod_id), rep});
    return true;
}

std::optional<std::string> StandaloneStoryExtension::resolve_native_vn_script_override(
    std::string_view raw_path) const {
    if (raw_path.empty()) return std::nullopt;
    const std::string key = normalize_vn_script_key(raw_path);
    std::lock_guard lock(ext_mutex_);
    auto it = script_overrides_.find(key);
    if (it == script_overrides_.end() || it->second.empty()) return std::nullopt;
    return it->second.back().replacement_vfs_path;
}

std::vector<MountedVnAssetInfo> StandaloneStoryExtension::list_mounted_vn_assets(
    std::string_view owner_mod_id) const {
    std::lock_guard lock(ext_mutex_);
    std::vector<MountedVnAssetInfo> out;
    for (const auto& item : mounted_assets_) {
        if (!owner_mod_id.empty() && item.owner_mod_id != owner_mod_id) continue;
        out.push_back(item);
    }
    return out;
}

// ============================================================================
// StorySceneV2 Character-Tab & Graph Overlay Injection
// ============================================================================

bool StandaloneStoryExtension::register_character_tab(StoryCharacterTabSpec spec, std::string* out_error) {
    if (spec.id.empty() || spec.owner_mod_id.empty()) {
        return fail(out_error, "character tab id and owner_mod_id required");
    }
    if (spec.id.starts_with("ark:")) {
        return fail(out_error, "character tab id cannot use reserved 'ark:' namespace");
    }
    if (spec.character_name.empty()) spec.character_name = spec.id;

    std::lock_guard lock(ext_mutex_);
    if (auto it = chara_tabs_.find(spec.id);
        it != chara_tabs_.end() && it->second.owner_mod_id != spec.owner_mod_id) {
        return fail(out_error, "character tab id already owned by another mod");
    }
    const std::string id = spec.id;
    chara_tabs_.insert_or_assign(id, std::move(spec));
    if (selected_tab_id_.empty()) selected_tab_id_ = id;
    return true;
}

std::vector<StoryCharacterTabSpec> StandaloneStoryExtension::list_character_tabs() const {
    std::lock_guard lock(ext_mutex_);
    std::vector<StoryCharacterTabSpec> out;
    out.reserve(chara_tabs_.size());
    for (const auto& [_, t] : chara_tabs_) out.push_back(t);
    std::sort(out.begin(), out.end(), [](const StoryCharacterTabSpec& a, const StoryCharacterTabSpec& b) {
        if (a.order != b.order) return a.order < b.order;
        return a.id < b.id;
    });
    return out;
}

bool StandaloneStoryExtension::select_character_tab(std::string_view tab_id) {
    std::lock_guard lock(ext_mutex_);
    if (tab_id.empty()) {
        selected_tab_id_.clear();
        return true;
    }
    if (!chara_tabs_.contains(std::string(tab_id))) return false;
    selected_tab_id_ = std::string(tab_id);
    return true;
}

std::string StandaloneStoryExtension::selected_character_tab() const {
    std::lock_guard lock(ext_mutex_);
    return selected_tab_id_;
}

bool StandaloneStoryExtension::set_entry_graph_layout(StoryGraphNodeLayout layout, std::string* out_error) {
    if (layout.entry_id.empty() || layout.owner_mod_id.empty()) {
        return fail(out_error, "entry_id and owner_mod_id required");
    }
    if (!std::isfinite(layout.x) || !std::isfinite(layout.y) ||
        layout.x < 0.0f || layout.x > 1.0f || layout.y < 0.0f || layout.y > 1.0f) {
        return fail(out_error, "graph layout x/y must be finite in [0.0, 1.0]");
    }
    if (!get_entry(layout.entry_id).has_value()) {
        return fail(out_error, "unknown custom story entry_id (official story entries are immutable)");
    }
    std::lock_guard lock(ext_mutex_);
    graph_layouts_.insert_or_assign(layout.entry_id, std::move(layout));
    return true;
}

std::optional<StoryGraphNodeLayout> StandaloneStoryExtension::get_entry_graph_layout(
    std::string_view entry_id) const {
    std::lock_guard lock(ext_mutex_);
    auto it = graph_layouts_.find(std::string(entry_id));
    if (it == graph_layouts_.end()) return std::nullopt;
    return it->second;
}

void StandaloneStoryExtension::clear_story_graph_overlay() {
    std::vector<uint64_t> nodes;
    std::vector<std::unique_ptr<ButtonAction>> actions;
    {
        std::lock_guard lock(ext_mutex_);
        nodes.swap(graph_overlay_nodes_);
        actions.swap(graph_btn_actions_);
        graph_overlay_owner_.clear();
    }
    if (ui_tree_ && ui_tree_->is_handle_valid && ui_tree_->remove_handle_node) {
        for (auto it = nodes.rbegin(); it != nodes.rend(); ++it) {
            if (*it != kInvalidNodeHandle && ui_tree_->is_handle_valid(*it)) {
                (void)ui_tree_->remove_handle_node(*it);
            }
        }
    }
}

bool StandaloneStoryExtension::graph_overlay_active() const {
    std::lock_guard lock(ext_mutex_);
    return !graph_overlay_nodes_.empty();
}

bool StandaloneStoryExtension::render_story_graph_overlay(std::string_view owner_mod_id,
                                                          std::string* out_error) {
    if (!ui_tree_ || !ui_tree_->create_draw_node || !ui_tree_->draw_solid_rect ||
        !ui_tree_->draw_rect || !ui_tree_->draw_line || !ui_tree_->create_label ||
        !ui_tree_->set_handle_position) {
        return fail(out_error, "CocosBridge not bound to StoryService");
    }
    if (owner_mod_id.empty()) return fail(out_error, "owner_mod_id required");
    const uint64_t root = browser_root_handle();
    if (!is_browser_active() || root == kInvalidNodeHandle) {
        return fail(out_error, "StorySceneV2 is not active");
    }

    clear_story_graph_overlay();

    const auto tabs = list_character_tabs();
    const std::string sel_tab = selected_character_tab();
    const auto all_entries = list_entries();

    std::vector<StoryEntrySpec> entries;
    std::optional<StoryCharacterTabSpec> active_tab;
    for (const auto& t : tabs) {
        if (t.id == sel_tab) {
            active_tab = t;
            break;
        }
    }
    if (active_tab) {
        const std::unordered_set<std::string> allowed(active_tab->entry_ids.begin(), active_tab->entry_ids.end());
        for (const auto& e : all_entries) {
            const bool by_id = !allowed.empty() && allowed.contains(e.id);
            const bool by_route = !active_tab->route_id.empty() && e.route_id == active_tab->route_id;
            if (by_id || by_route || (allowed.empty() && active_tab->route_id.empty())) {
                entries.push_back(e);
            }
        }
    } else {
        entries = all_entries;
    }

    ArkUiVisibleRect vr{0.0f, 0.0f, 1280.0f, 720.0f};
    if (ui_tree_->get_visible_rect) (void)ui_tree_->get_visible_rect(&vr);
    const float panel_w = std::min(960.0f, std::max(440.0f, vr.width - 80.0f));
    const float panel_h = std::min(540.0f, std::max(300.0f, vr.height - 96.0f));
    const float panel_x = vr.origin_x + (vr.width - panel_w) * 0.5f;
    const float panel_y = vr.origin_y + (vr.height - panel_h) * 0.5f;

    const std::string owner_str(owner_mod_id);
    // The story DSO stores the overlay actions and tears them down on browser exit.
    // Keep the initiating mod separately for the graph's content lifecycle.
    const uint64_t canvas = ui_tree_->create_draw_node(kStoryOverlayOwner, root, 860);
    if (canvas == kInvalidNodeHandle) {
        return fail(out_error, "failed to create StoryGraph overlay DrawNode");
    }

    std::vector<uint64_t> created;
    std::vector<std::unique_ptr<ButtonAction>> btn_actions;
    created.push_back(canvas);

    (void)ui_tree_->draw_solid_rect(canvas, panel_x, panel_y, panel_w, panel_h, 14, 18, 34, 224);
    (void)ui_tree_->draw_rect(canvas, panel_x, panel_y, panel_w, panel_h, 2.0f, 130, 195, 255, 200);

    const float tab_rail_w = tabs.empty() ? 0.0f : 180.0f;
    const float graph_x = panel_x + tab_rail_w + 24.0f;
    const float graph_y = panel_y + 28.0f;
    const float graph_w = panel_w - tab_rail_w - 48.0f;
    const float graph_h = panel_h - 82.0f;

    if (!tabs.empty()) {
        const float tab_h = 44.0f;
        const float tab_gap = 8.0f;
        for (size_t i = 0; i < std::min<size_t>(tabs.size(), 8); ++i) {
            const auto& tab = tabs[i];
            const float tx = panel_x + 14.0f;
            const float ty = panel_y + panel_h - 68.0f - static_cast<float>(i) * (tab_h + tab_gap);
            const bool is_sel = (tab.id == sel_tab);
            (void)ui_tree_->draw_solid_rect(canvas, tx, ty, tab_rail_w - 20.0f, tab_h,
                                            is_sel ? 44 : 24, is_sel ? 68 : 30, is_sel ? 118 : 50, is_sel ? 240 : 220);
            (void)ui_tree_->draw_rect(canvas, tx, ty, tab_rail_w - 20.0f, tab_h, is_sel ? 2.5f : 1.2f,
                                      is_sel ? 255 : 110, is_sel ? 220 : 140, is_sel ? 95 : 185, is_sel ? 255 : 190);
            const auto lbl = ui_tree_->create_label(kStoryOverlayOwner, canvas, tab.character_name.c_str(), 0.52f, 2);
            if (lbl != kInvalidNodeHandle) {
                (void)ui_tree_->set_handle_position(lbl, tx + (tab_rail_w - 20.0f) * 0.5f, ty + tab_h * 0.5f);
                created.push_back(lbl);
            }
            const auto btn = add_overlay_button(
                canvas, tx + (tab_rail_w - 20.0f) * 0.5f, ty + tab_h * 0.5f,
                tab_rail_w - 20.0f, tab_h, 4,
                [this, tid = tab.id, mod = owner_str]() {
                    if (select_character_tab(tid)) (void)render_story_graph_overlay(mod);
                },
                btn_actions);
            if (btn != kInvalidNodeHandle) created.push_back(btn);
        }
    }

    {
        std::ostringstream hdr;
        hdr << "CUSTOM STORY GRAPH";
        if (active_tab) hdr << "  -  " << active_tab->character_name;
        hdr << "  (" << entries.size() << " nodes)";
        const std::string hdr_str = hdr.str();
        const auto hlbl = ui_tree_->create_label(kStoryOverlayOwner, canvas, hdr_str.c_str(), 0.64f, 2);
        if (hlbl != kInvalidNodeHandle) {
            (void)ui_tree_->set_handle_position(hlbl, graph_x + graph_w * 0.5f, panel_y + panel_h - 28.0f);
            created.push_back(hlbl);
        }
    }

    std::unordered_map<std::string, Vec2f> node_pos;
    const size_t n = entries.size();
    for (size_t i = 0; i < n; ++i) {
        const auto& e = entries[i];
        float nx = (n <= 1) ? 0.5f : (0.12f + 0.76f * (static_cast<float>(i) / static_cast<float>(n - 1)));
        float ny = (i % 2 == 0) ? 0.62f : 0.34f;
        if (const auto layout = get_entry_graph_layout(e.id)) {
            nx = layout->x;
            ny = layout->y;
        }
        node_pos[e.id] = Vec2f{graph_x + nx * graph_w, graph_y + ny * graph_h};
    }

    for (const auto& e : entries) {
        const auto dst_it = node_pos.find(e.id);
        if (dst_it == node_pos.end()) continue;
        const bool unlocked = is_entry_unlocked(e.id);
        const bool done = is_entry_completed(e.id);
        const uint8_t er = done ? 90 : (unlocked ? 255 : 90);
        const uint8_t eg = done ? 235 : (unlocked ? 220 : 100);
        const uint8_t eb = done ? 220 : (unlocked ? 95 : 130);
        const uint8_t ea = done ? 235 : (unlocked ? 220 : 165);
        for (const auto& pre : e.prerequisites) {
            const auto src_it = node_pos.find(pre);
            if (src_it == node_pos.end()) continue;
            (void)ui_tree_->draw_line(canvas, src_it->second.x, src_it->second.y,
                                      dst_it->second.x, dst_it->second.y, 3.0f, er, eg, eb, ea);
        }
    }

    const float nw = 128.0f;
    const float nh = 54.0f;
    for (const auto& e : entries) {
        const auto pos = node_pos[e.id];
        const bool unlocked = is_entry_unlocked(e.id);
        const bool done = is_entry_completed(e.id);
        const uint8_t fr = done ? 28 : (unlocked ? 44 : 26);
        const uint8_t fg = done ? 76 : (unlocked ? 62 : 28);
        const uint8_t fb = done ? 88 : (unlocked ? 112 : 42);
        const uint8_t fa = done ? 235 : (unlocked ? 238 : 215);
        const uint8_t br = done ? 90 : (unlocked ? 255 : 100);
        const uint8_t bg = done ? 235 : (unlocked ? 220 : 110);
        const uint8_t bb = done ? 220 : (unlocked ? 95 : 140);
        const uint8_t ba = done ? 240 : (unlocked ? 255 : 180);

        (void)ui_tree_->draw_solid_rect(canvas, pos.x - nw * 0.5f, pos.y - nh * 0.5f, nw, nh, fr, fg, fb, fa);
        (void)ui_tree_->draw_rect(canvas, pos.x - nw * 0.5f, pos.y - nh * 0.5f, nw, nh,
                                  unlocked ? 2.5f : 1.5f, br, bg, bb, ba);

        std::string caption = e.title.empty() ? e.id : e.title;
        if (done) caption += " [OK]";
        else if (!unlocked) caption += " [LOCK]";
        const auto nlbl = ui_tree_->create_label(kStoryOverlayOwner, canvas, caption.c_str(), 0.46f, 2);
        if (nlbl != kInvalidNodeHandle) {
            (void)ui_tree_->set_handle_position(nlbl, pos.x, pos.y);
            created.push_back(nlbl);
        }
        if (unlocked) {
            const auto nbtn = add_overlay_button(
                canvas, pos.x, pos.y, nw, nh, 4,
                [this, eid = e.id]() {
                    std::string err;
                    if (!start_entry(eid, &err)) log(ARK_LOG_WARN, err);
                },
                btn_actions);
            if (nbtn != kInvalidNodeHandle) created.push_back(nbtn);
        }
    }

    std::lock_guard lock(ext_mutex_);
    graph_overlay_owner_ = owner_str;
    graph_overlay_nodes_ = std::move(created);
    graph_btn_actions_ = std::move(btn_actions);
    return true;
}

void StandaloneStoryExtension::cleanup_native_extensions_for_mod(std::string_view mod_id) {
    if (mod_id.empty()) return;
    bool had_vfs_mounts = false;
    bool drop_graph = false;
    {
        std::lock_guard lock(ext_mutex_);
        const auto before_assets = mounted_assets_.size();
        std::erase_if(mounted_assets_, [&](const MountedVnAssetInfo& a) { return a.owner_mod_id == mod_id; });
        had_vfs_mounts = (mounted_assets_.size() != before_assets);

        for (auto& [_, stack] : script_overrides_) {
            std::erase_if(stack, [&](const VnScriptOverrideEntry& e) { return e.owner_mod_id == mod_id; });
        }
        std::erase_if(script_overrides_, [](const auto& kv) { return kv.second.empty(); });

        for (auto it = chara_tabs_.begin(); it != chara_tabs_.end();) {
            if (it->second.owner_mod_id == mod_id) {
                if (selected_tab_id_ == it->first) selected_tab_id_.clear();
                it = chara_tabs_.erase(it);
            } else {
                ++it;
            }
        }
        if (selected_tab_id_.empty() && !chara_tabs_.empty()) {
            selected_tab_id_ = chara_tabs_.begin()->first;
        }
        for (auto it = graph_layouts_.begin(); it != graph_layouts_.end();) {
            if (it->second.owner_mod_id == mod_id) it = graph_layouts_.erase(it);
            else ++it;
        }
        if (graph_overlay_owner_ == mod_id) drop_graph = true;
        if (hide_locked_requesters_.erase(std::string(mod_id)) > 0) {
            sync_progress_gates_locked();
        }
    }

    if (had_vfs_mounts && sdk_.bound() && sdk_.vfs() && sdk_.vfs()->unmount_scoped) {
        const std::string sub = vfs_sub_owner(mod_id);
        sdk_.vfs()->unmount_scoped(sdk_.ctx(), sub.c_str());
        if (services_ && services_->vfs_purge_game_path_cache) services_->vfs_purge_game_path_cache();
    }
    if (drop_graph) clear_story_graph_overlay();
}

bool StandaloneStoryExtension::bind_progress_gates() {
    if (!sdk_.bound() || !sdk_.binding() || !sdk_.binding()->has_code_patch) {
        return false;
    }
    if (!sdk_.binding()->has_code_patch(sdk_.ctx(), kStoryProgressHideLockedPatchKey)) {
        return false;
    }

    std::lock_guard lock(ext_mutex_);
    progress_gates_bound_ = true;
    sync_progress_gates_locked();
    return true;
}

bool StandaloneStoryExtension::set_hide_locked_progress_entries(std::string_view owner_mod_id, bool enabled) {
    if (owner_mod_id.empty()) return false;
    std::lock_guard lock(ext_mutex_);
    if (enabled) {
        if (!progress_gates_bound_) return false;
        hide_locked_requesters_.emplace(owner_mod_id);
    } else {
        hide_locked_requesters_.erase(std::string(owner_mod_id));
    }
    sync_progress_gates_locked();
    return !enabled || progress_gates_patched_;
}

bool StandaloneStoryExtension::hide_locked_progress_entries_active() const {
    std::lock_guard lock(ext_mutex_);
    return progress_gates_patched_;
}

bool StandaloneStoryExtension::progress_filter_supported() const noexcept {
    std::lock_guard lock(ext_mutex_);
    return progress_gates_bound_;
}

void StandaloneStoryExtension::clear_native_extensions() {
    clear_story_graph_overlay();
    std::unordered_set<std::string> mounted_mods;
    {
        std::lock_guard lock(ext_mutex_);
        for (const auto& a : mounted_assets_) mounted_mods.insert(a.owner_mod_id);
        mounted_assets_.clear();
        script_overrides_.clear();
        chara_tabs_.clear();
        selected_tab_id_.clear();
        graph_layouts_.clear();
        graph_overlay_owner_.clear();
        graph_overlay_nodes_.clear();
        graph_btn_actions_.clear();
        hide_locked_requesters_.clear();
        sync_progress_gates_locked();
        progress_gates_bound_ = false;
    }
    if (!mounted_mods.empty() && sdk_.bound() && sdk_.vfs() && sdk_.vfs()->unmount_scoped) {
        for (const auto& mod_id : mounted_mods) {
            const std::string sub = vfs_sub_owner(mod_id);
            sdk_.vfs()->unmount_scoped(sdk_.ctx(), sub.c_str());
        }
        if (services_ && services_->vfs_purge_game_path_cache) services_->vfs_purge_game_path_cache();
    }
}

} // namespace ark_story_ext
