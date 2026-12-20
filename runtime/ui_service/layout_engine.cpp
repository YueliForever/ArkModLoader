#include "ui_service/layout_engine.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <unordered_set>

namespace ark::runtime {

namespace {

std::string to_lower_ascii(std::string_view s) {
    std::string out(s);
    std::transform(out.begin(), out.end(), out.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return out;
}

float sanitize_dim(float v, float fallback) noexcept {
    if (!std::isfinite(v) || v < 0.0f) return fallback;
    return v;
}

float sanitize_scale(float v) noexcept {
    if (!std::isfinite(v) || std::abs(v) < 1e-4f) return 1.0f;
    return v;
}

} // namespace

LayoutEngine::LayoutEngine(CocosBridge& ui, core::ILogger* logger)
    : ui_(ui), logger_(logger) {}

void LayoutEngine::set_safe_area_provider(SafeAreaProvider provider) {
    std::lock_guard lock(mutex_);
    safe_area_provider_ = std::move(provider);
}

LayoutSafeAreaInsets LayoutEngine::current_safe_area() const {
    SafeAreaProvider fn;
    {
        std::lock_guard lock(mutex_);
        fn = safe_area_provider_;
    }
    if (fn) {
        auto ins = fn();
        ins.top = sanitize_dim(ins.top, 0.0f);
        ins.bottom = sanitize_dim(ins.bottom, 0.0f);
        ins.left = sanitize_dim(ins.left, 0.0f);
        ins.right = sanitize_dim(ins.right, 0.0f);
        return ins;
    }
    const auto snap = ui_.frame_geometry_snapshot();
    return LayoutSafeAreaInsets{
        sanitize_dim(snap.safe_top, 0.0f),
        sanitize_dim(snap.safe_bottom, 0.0f),
        sanitize_dim(snap.safe_left, 0.0f),
        sanitize_dim(snap.safe_right, 0.0f),
    };
}

void LayoutEngine::on_viewport_changed() {
    std::vector<ArkNodeHandle> containers;
    {
        std::lock_guard lock(mutex_);
        containers.reserve(layouts_.size());
        for (const auto& [h, _] : layouts_) containers.push_back(h);
    }
    for (ArkNodeHandle h : containers) {
        (void)update_layout(h);
    }
}

LayoutAxis LayoutEngine::parse_axis(std::string_view s, LayoutAxis fallback) noexcept {
    const std::string low = to_lower_ascii(s);
    if (low == "row" || low == "horizontal" || low == "h" || low == "x") return LayoutAxis::Row;
    if (low == "column" || low == "col" || low == "vertical" || low == "v" || low == "y") return LayoutAxis::Column;
    return fallback;
}

AxisAlignment LayoutEngine::parse_alignment(std::string_view s, AxisAlignment fallback) noexcept {
    const std::string low = to_lower_ascii(s);
    if (low == "start" || low == "left" || low == "top") return AxisAlignment::Start;
    if (low == "center" || low == "middle") return AxisAlignment::Center;
    if (low == "end" || low == "right" || low == "bottom") return AxisAlignment::End;
    if (low == "even" || low == "space_evenly") return AxisAlignment::Even;
    if (low == "between" || low == "space_between") return AxisAlignment::Between;
    return fallback;
}

LayoutAnchor LayoutEngine::parse_anchor(std::string_view s, LayoutAnchor fallback) noexcept {
    const std::string low = to_lower_ascii(s);
    if (low == "top_left" || low == "topleft" || low == "tl") return LayoutAnchor::TopLeft;
    if (low == "top_center" || low == "topcenter" || low == "top" || low == "tc") return LayoutAnchor::TopCenter;
    if (low == "top_right" || low == "topright" || low == "tr") return LayoutAnchor::TopRight;
    if (low == "center_left" || low == "centerleft" || low == "left" || low == "cl") return LayoutAnchor::CenterLeft;
    if (low == "center" || low == "middle" || low == "c") return LayoutAnchor::Center;
    if (low == "center_right" || low == "centerright" || low == "right" || low == "cr") return LayoutAnchor::CenterRight;
    if (low == "bottom_left" || low == "bottomleft" || low == "bl") return LayoutAnchor::BottomLeft;
    if (low == "bottom_center" || low == "bottomcenter" || low == "bottom" || low == "bc") return LayoutAnchor::BottomCenter;
    if (low == "bottom_right" || low == "bottomright" || low == "br") return LayoutAnchor::BottomRight;
    return fallback;
}

LayoutEngine::ManagedLayout* LayoutEngine::claim_layout_locked(ArkNodeHandle container) {
    // A mod may install a layout on a borrowed game container that outlives the mod.
    if (auto it = layouts_.find(container); it != layouts_.end()) {
        return core::same_owner(it->second.owner) ? &it->second : nullptr;
    }
    const auto& owner = core::current_owner();
    if (owner && !ownership_.track(owner->mod_id, [this](std::string_view) {
            std::lock_guard lock(mutex_);
            std::erase_if(layouts_, [](const auto& pair) { return pair.second.owner == core::current_owner(); });
        }, 500)) return nullptr;
    return &layouts_[container];
}

bool LayoutEngine::set_axis_layout(ArkNodeHandle container, const AxisLayoutSpec& spec, bool apply_now) {
    if (container == kInvalidNodeHandle || !ui_.is_valid(container)) return false;
    std::lock_guard lock(mutex_);
    auto* claimed = claim_layout_locked(container);
    if (!claimed) return false;
    auto& entry = *claimed;
    entry.kind = LayoutKind::Axis;
    entry.owner_scene = ui_.owner_scene_of(container);
    entry.axis = spec;
    if (!apply_now) return true;
    return apply_axis_layout_locked(container, entry);
}

bool LayoutEngine::set_anchor_layout(ArkNodeHandle container, const AnchorLayoutSpec& spec, bool apply_now) {
    if (container == kInvalidNodeHandle || !ui_.is_valid(container)) return false;
    std::lock_guard lock(mutex_);
    auto* claimed = claim_layout_locked(container);
    if (!claimed) return false;
    auto& entry = *claimed;
    entry.kind = LayoutKind::Anchor;
    entry.owner_scene = ui_.owner_scene_of(container);
    entry.anchor = spec;
    if (!apply_now) return true;
    return apply_anchor_layout_locked(container, entry);
}

bool LayoutEngine::set_anchor_child_constraint(ArkNodeHandle container,
                                               ArkNodeHandle child,
                                               const AnchorChildConstraint& constraint,
                                               bool apply_now) {
    if (container == kInvalidNodeHandle || child == kInvalidNodeHandle || !ui_.is_valid(child) || !ui_.is_valid(container)) {
        return false;
    }
    std::lock_guard lock(mutex_);
    auto it = layouts_.find(container);
    if (it == layouts_.end() || !core::same_owner(it->second.owner) || it->second.kind != LayoutKind::Anchor) {
        return false;
    }
    it->second.anchor_children[child] = constraint;
    if (!apply_now) return true;
    return apply_anchor_layout_locked(container, it->second);
}

bool LayoutEngine::clear_layout(ArkNodeHandle container) {
    std::lock_guard lock(mutex_);
    const auto it = layouts_.find(container);
    if (it == layouts_.end() || !core::same_owner(it->second.owner)) return false;
    layouts_.erase(it);
    return true;
}

bool LayoutEngine::has_layout(ArkNodeHandle container) const {
    std::lock_guard lock(mutex_);
    return layouts_.contains(container);
}

std::optional<AxisLayoutSpec> LayoutEngine::get_axis_layout(ArkNodeHandle container) const {
    std::lock_guard lock(mutex_);
    auto it = layouts_.find(container);
    if (it == layouts_.end() || it->second.kind != LayoutKind::Axis) return std::nullopt;
    return it->second.axis;
}

std::optional<AnchorLayoutSpec> LayoutEngine::get_anchor_layout(ArkNodeHandle container) const {
    std::lock_guard lock(mutex_);
    auto it = layouts_.find(container);
    if (it == layouts_.end() || it->second.kind != LayoutKind::Anchor) return std::nullopt;
    return it->second.anchor;
}

bool LayoutEngine::update_layout(ArkNodeHandle container) {
    if (container == kInvalidNodeHandle || !ui_.is_valid(container)) return false;
    std::lock_guard lock(mutex_);
    auto it = layouts_.find(container);
    if (it == layouts_.end() || (it->second.owner && !core::same_owner(it->second.owner))) return false;
    // Published host containers reflow all participants under their original layout owner.
    core::OwnerScope scope(it->second.owner);
    if (it->second.kind == LayoutKind::Axis) {
        return apply_axis_layout_locked(container, it->second);
    }
    return apply_anchor_layout_locked(container, it->second);
}

void LayoutEngine::on_children_changed(ArkNodeHandle container) {
    if (container == kInvalidNodeHandle) return;
    std::lock_guard lock(mutex_);
    auto it = layouts_.find(container);
    if (it == layouts_.end()) return;
    core::OwnerScope scope(it->second.owner);
    if (!ui_.is_valid(container)) {
        layouts_.erase(it);
        return;
    }
    if (it->second.kind == LayoutKind::Axis) {
        (void)apply_axis_layout_locked(container, it->second);
    } else {
        (void)apply_anchor_layout_locked(container, it->second);
    }
}

void LayoutEngine::on_node_invalidated(ArkNodeHandle node) {
    if (node == kInvalidNodeHandle) return;
    std::lock_guard lock(mutex_);
    layouts_.erase(node);
    for (auto& [cid, entry] : layouts_) {
        entry.baseline_scales.erase(node);
        entry.last_applied_scales.erase(node);
        entry.anchor_children.erase(node);
    }
}

void LayoutEngine::on_scene_will_exit(void* scene_ptr) {
    if (!scene_ptr) return;
    std::lock_guard lock(mutex_);
    std::erase_if(layouts_, [scene_ptr](const auto& kv) {
        return kv.second.owner_scene == scene_ptr;
    });
}

void LayoutEngine::clear_all() {
    std::lock_guard lock(mutex_);
    layouts_.clear();
}

bool LayoutEngine::apply_axis_layout_locked(ArkNodeHandle container, ManagedLayout& entry) {
    if (!ui_.is_valid(container)) return false;
    const AxisLayoutSpec& spec = entry.axis;

    std::vector<ArkNodeHandle> all_children = ui_.get_children(container);
    std::unordered_set<ArkNodeHandle> live_set(all_children.begin(), all_children.end());
    std::erase_if(entry.baseline_scales, [&](const auto& kv) { return !live_set.contains(kv.first); });
    std::erase_if(entry.last_applied_scales, [&](const auto& kv) { return !live_set.contains(kv.first); });

    struct ChildMetrics {
        ArkNodeHandle handle = kInvalidNodeHandle;
        float content_w = 0.0f;
        float content_h = 0.0f;
        float base_sx = 1.0f;
        float base_sy = 1.0f;
        float eff_w = 0.0f;
        float eff_h = 0.0f;
        float ax = 0.5f;
        float ay = 0.5f;
    };

    std::vector<ChildMetrics> items;
    items.reserve(all_children.size());
    for (ArkNodeHandle ch : all_children) {
        if (!ui_.is_valid(ch)) continue;
        if (spec.ignore_invisible && !ui_.is_visible(ch).value_or(true)) continue;

        const Vec2f cur_sc = ui_.get_scale(ch).value_or(Vec2f{1.0f, 1.0f});
        const Vec2f san_sc{sanitize_scale(cur_sc.x), sanitize_scale(cur_sc.y)};
        auto sc_it = entry.baseline_scales.find(ch);
        auto applied_it = entry.last_applied_scales.find(ch);
        const bool externally_rescaled =
            applied_it != entry.last_applied_scales.end() &&
            (std::fabs(san_sc.x - applied_it->second.x) > 1e-3f ||
             std::fabs(san_sc.y - applied_it->second.y) > 1e-3f);
        if (sc_it == entry.baseline_scales.end()) {
            sc_it = entry.baseline_scales.emplace(ch, san_sc).first;
        } else if (externally_rescaled) {
            sc_it->second = san_sc;
        }
        const Vec2f csz = ui_.get_content_size(ch).value_or(Vec2f{0.0f, 0.0f});
        const Vec2f anc = ui_.get_anchor(ch).value_or(Vec2f{0.5f, 0.5f});

        ChildMetrics m{};
        m.handle = ch;
        m.content_w = (csz.x > 0.01f) ? csz.x : sanitize_dim(spec.default_child_w, 0.0f);
        m.content_h = (csz.y > 0.01f) ? csz.y : sanitize_dim(spec.default_child_h, 0.0f);
        m.base_sx = sc_it->second.x;
        m.base_sy = sc_it->second.y;
        m.eff_w = m.content_w * std::abs(m.base_sx);
        m.eff_h = m.content_h * std::abs(m.base_sy);
        m.ax = anc.x;
        m.ay = anc.y;
        items.push_back(m);
    }

    if (items.empty()) return true;
    if (spec.reverse) {
        std::reverse(items.begin(), items.end());
    }

    Vec2f container_sz = ui_.get_content_size(container).value_or(Vec2f{0.0f, 0.0f});
    if (container_sz.x <= 0.01f && container_sz.y <= 0.01f) {
        container_sz = ui_.get_visible_size();
    }

    LayoutSafeAreaInsets safe{};
    if (spec.respect_safe_area) {
        if (safe_area_provider_) {
            safe = safe_area_provider_();
        } else {
            const auto snap = ui_.frame_geometry_snapshot();
            safe = LayoutSafeAreaInsets{snap.safe_top, snap.safe_bottom, snap.safe_left, snap.safe_right};
        }
        safe.top = sanitize_dim(safe.top, 0.0f);
        safe.bottom = sanitize_dim(safe.bottom, 0.0f);
        safe.left = sanitize_dim(safe.left, 0.0f);
        safe.right = sanitize_dim(safe.right, 0.0f);
    }

    const float pad_l = sanitize_dim(spec.padding_left, 0.0f) + safe.left;
    const float pad_r = sanitize_dim(spec.padding_right, 0.0f) + safe.right;
    const float pad_t = sanitize_dim(spec.padding_top, 0.0f) + safe.top;
    const float pad_b = sanitize_dim(spec.padding_bottom, 0.0f) + safe.bottom;
    const float gap = sanitize_dim(spec.gap, 0.0f);
    const bool is_row = (spec.axis == LayoutAxis::Row);

    float avail_main = is_row ? std::max(0.0f, container_sz.x - pad_l - pad_r)
                              : std::max(0.0f, container_sz.y - pad_t - pad_b);
    if (spec.max_main_extent > 0.01f) {
        avail_main = spec.max_main_extent;
    }
    const float avail_cross = is_row ? std::max(0.0f, container_sz.y - pad_t - pad_b)
                                     : std::max(0.0f, container_sz.x - pad_l - pad_r);

    // Partition into lines (single line unless wrap == true and bounded extent > 0)
    struct Line {
        size_t begin = 0;
        size_t end = 0;
        float main_sum = 0.0f;
        float cross_max = 0.0f;
    };
    std::vector<Line> lines;
    if (spec.wrap && avail_main > 1.0f) {
        size_t idx = 0;
        while (idx < items.size()) {
            Line ln{};
            ln.begin = idx;
            float cur_main = 0.0f;
            float cur_cross = 0.0f;
            while (idx < items.size()) {
                const float item_main = is_row ? items[idx].eff_w : items[idx].eff_h;
                const float item_cross = is_row ? items[idx].eff_h : items[idx].eff_w;
                const float add = (idx == ln.begin) ? item_main : (gap + item_main);
                if (idx > ln.begin && (cur_main + add) > avail_main + 0.01f) {
                    break;
                }
                cur_main += add;
                cur_cross = std::max(cur_cross, item_cross);
                ++idx;
            }
            ln.end = idx;
            ln.main_sum = cur_main;
            ln.cross_max = cur_cross;
            lines.push_back(ln);
        }
    } else {
        Line ln{};
        ln.begin = 0;
        ln.end = items.size();
        for (size_t i = 0; i < items.size(); ++i) {
            const float item_main = is_row ? items[i].eff_w : items[i].eff_h;
            const float item_cross = is_row ? items[i].eff_h : items[i].eff_w;
            ln.main_sum += item_main + (i > 0 ? gap : 0.0f);
            ln.cross_max = std::max(ln.cross_max, item_cross);
        }
        lines.push_back(ln);
    }

    // Optional auto_grow adjusts container main extent to fit items
    if (spec.auto_grow && !spec.wrap && !lines.empty()) {
        const float req_main = lines[0].main_sum + (is_row ? (pad_l + pad_r) : (pad_t + pad_b));
        const float req_cross = lines[0].cross_max + (is_row ? (pad_t + pad_b) : (pad_l + pad_r));
        if (is_row) {
            container_sz.x = std::max(container_sz.x, req_main);
            container_sz.y = std::max(container_sz.y, req_cross);
            avail_main = std::max(0.0f, container_sz.x - pad_l - pad_r);
        } else {
            container_sz.y = std::max(container_sz.y, req_main);
            container_sz.x = std::max(container_sz.x, req_cross);
            avail_main = std::max(0.0f, container_sz.y - pad_t - pad_b);
        }
        (void)ui_.set_content_size(container, container_sz.x, container_sz.y);
    }

    // Compute total cross height/width of all lines for multi-line alignment
    float total_lines_cross = 0.0f;
    for (size_t li = 0; li < lines.size(); ++li) {
        total_lines_cross += lines[li].cross_max + (li > 0 ? gap : 0.0f);
    }

    // Cross offset start for line 0
    float line_cross_cursor = 0.0f;
    if (is_row) {
        // Rows stack top-to-bottom inside [pad_b, container_sz.y - pad_t]
        const float top_edge = container_sz.y - pad_t;
        if (spec.cross_align == AxisAlignment::Start) {
            line_cross_cursor = top_edge;
        } else if (spec.cross_align == AxisAlignment::End) {
            line_cross_cursor = pad_b + total_lines_cross;
        } else {
            line_cross_cursor = pad_b + (avail_cross + total_lines_cross) * 0.5f;
        }
    } else {
        // Columns stack left-to-right inside [pad_l, container_sz.x - pad_r]
        if (spec.cross_align == AxisAlignment::Start) {
            line_cross_cursor = pad_l;
        } else if (spec.cross_align == AxisAlignment::End) {
            line_cross_cursor = container_sz.x - pad_r - total_lines_cross;
        } else {
            line_cross_cursor = pad_l + (avail_cross - total_lines_cross) * 0.5f;
        }
    }

    for (const Line& ln : lines) {
        const size_t n = ln.end - ln.begin;
        if (n == 0) continue;

        float sum_item_main = 0.0f;
        for (size_t i = ln.begin; i < ln.end; ++i) {
            sum_item_main += is_row ? items[i].eff_w : items[i].eff_h;
        }
        const float gaps_total = gap * static_cast<float>(n - 1);
        const float natural_total = sum_item_main + gaps_total;

        // Idempotent auto-scaling against stored baseline scale so children never overlap
        float scale_factor = 1.0f;
        float eff_gap = gap;
        if (spec.auto_scale && !spec.auto_grow && avail_main > 1.0f && natural_total > avail_main + 0.01f) {
            if (sum_item_main > 0.01f && avail_main > gaps_total + 1.0f) {
                scale_factor = std::clamp((avail_main - gaps_total) / sum_item_main, 0.15f, 1.0f);
            } else if (natural_total > 0.01f) {
                scale_factor = std::clamp(avail_main / natural_total, 0.15f, 1.0f);
                eff_gap = gap * scale_factor;
            }
        }

        float scaled_item_sum = 0.0f;
        float scaled_cross_max = 0.0f;
        for (size_t i = ln.begin; i < ln.end; ++i) {
            const float sx = items[i].base_sx * scale_factor;
            const float sy = items[i].base_sy * scale_factor;
            (void)ui_.set_scale(items[i].handle, sx, sy);
            entry.last_applied_scales[items[i].handle] = Vec2f{sx, sy};
            items[i].eff_w = items[i].content_w * std::abs(sx);
            items[i].eff_h = items[i].content_h * std::abs(sy);
            scaled_item_sum += is_row ? items[i].eff_w : items[i].eff_h;
            scaled_cross_max = std::max(scaled_cross_max, is_row ? items[i].eff_h : items[i].eff_w);
        }

        const float line_main_used = scaled_item_sum + eff_gap * static_cast<float>(n - 1);
        const float free_main = std::max(0.0f, avail_main - line_main_used);

        float start_offset = 0.0f;
        float step_gap = eff_gap;
        switch (spec.main_align) {
            case AxisAlignment::Start:
                start_offset = 0.0f;
                break;
            case AxisAlignment::Center:
                start_offset = free_main * 0.5f;
                break;
            case AxisAlignment::End:
                start_offset = free_main;
                break;
            case AxisAlignment::Between:
                start_offset = 0.0f;
                if (n > 1) step_gap = eff_gap + free_main / static_cast<float>(n - 1);
                else start_offset = free_main * 0.5f;
                break;
            case AxisAlignment::Even:
                step_gap = eff_gap + free_main / static_cast<float>(n + 1);
                start_offset = free_main / static_cast<float>(n + 1);
                break;
        }

        if (is_row) {
            const float band_h = (lines.size() == 1 && avail_cross > 0.01f) ? avail_cross : scaled_cross_max;
            const float band_bottom = (lines.size() == 1 && avail_cross > 0.01f)
                                          ? pad_b
                                          : (line_cross_cursor - scaled_cross_max);
            float cursor_x = pad_l + start_offset;
            for (size_t i = ln.begin; i < ln.end; ++i) {
                const auto& m = items[i];
                const float px = cursor_x + m.eff_w * m.ax;
                float py = band_bottom + band_h * 0.5f + m.eff_h * (m.ay - 0.5f);
                if (spec.cross_align == AxisAlignment::Start) {
                    // Top-aligned within row band
                    py = (band_bottom + band_h) - m.eff_h * (1.0f - m.ay);
                } else if (spec.cross_align == AxisAlignment::End) {
                    // Bottom-aligned within row band
                    py = band_bottom + m.eff_h * m.ay;
                }
                (void)ui_.set_position(m.handle, px, py);
                cursor_x += m.eff_w + step_gap;
            }
            line_cross_cursor -= (scaled_cross_max + eff_gap);
        } else {
            const float band_w = (lines.size() == 1 && avail_cross > 0.01f) ? avail_cross : scaled_cross_max;
            const float band_left = (lines.size() == 1 && avail_cross > 0.01f) ? pad_l : line_cross_cursor;
            float cursor_y = (container_sz.y - pad_t) - start_offset;
            for (size_t i = ln.begin; i < ln.end; ++i) {
                const auto& m = items[i];
                const float py = cursor_y - m.eff_h * (1.0f - m.ay);
                float px = band_left + band_w * 0.5f + m.eff_w * (m.ax - 0.5f);
                if (spec.cross_align == AxisAlignment::Start) {
                    px = band_left + m.eff_w * m.ax;
                } else if (spec.cross_align == AxisAlignment::End) {
                    px = (band_left + band_w) - m.eff_w * (1.0f - m.ax);
                }
                (void)ui_.set_position(m.handle, px, py);
                cursor_y -= (m.eff_h + step_gap);
            }
            line_cross_cursor += (scaled_cross_max + eff_gap);
        }
    }
    return true;
}

bool LayoutEngine::apply_anchor_layout_locked(ArkNodeHandle container, ManagedLayout& entry) {
    if (!ui_.is_valid(container)) return false;
    const AnchorLayoutSpec& spec = entry.anchor;

    Vec2f container_sz = ui_.get_content_size(container).value_or(Vec2f{0.0f, 0.0f});
    if (container_sz.x <= 0.01f && container_sz.y <= 0.01f) {
        container_sz = ui_.get_visible_size();
    }

    LayoutSafeAreaInsets safe{};
    if (spec.respect_safe_area) {
        if (safe_area_provider_) {
            safe = safe_area_provider_();
        } else {
            const auto snap = ui_.frame_geometry_snapshot();
            safe = LayoutSafeAreaInsets{snap.safe_top, snap.safe_bottom, snap.safe_left, snap.safe_right};
        }
        safe.top = sanitize_dim(safe.top, 0.0f);
        safe.bottom = sanitize_dim(safe.bottom, 0.0f);
        safe.left = sanitize_dim(safe.left, 0.0f);
        safe.right = sanitize_dim(safe.right, 0.0f);
    }

    const float x0 = sanitize_dim(spec.margin_left, 0.0f) + safe.left;
    const float x1 = std::max(x0, container_sz.x - sanitize_dim(spec.margin_right, 0.0f) - safe.right);
    const float y0 = sanitize_dim(spec.margin_bottom, 0.0f) + safe.bottom;
    const float y1 = std::max(y0, container_sz.y - sanitize_dim(spec.margin_top, 0.0f) - safe.top);

    std::vector<ArkNodeHandle> children = ui_.get_children(container);
    for (ArkNodeHandle ch : children) {
        if (!ui_.is_valid(ch)) continue;
        if (spec.ignore_invisible && !ui_.is_visible(ch).value_or(true)) continue;

        AnchorChildConstraint con{spec.default_anchor, 0.0f, 0.0f};
        if (auto cit = entry.anchor_children.find(ch); cit != entry.anchor_children.end()) {
            con = cit->second;
        }

        const Vec2f csz = ui_.get_content_size(ch).value_or(Vec2f{0.0f, 0.0f});
        const Vec2f sc = ui_.get_scale(ch).value_or(Vec2f{1.0f, 1.0f});
        const Vec2f anc = ui_.get_anchor(ch).value_or(Vec2f{0.5f, 0.5f});
        const float w = csz.x * std::abs(sanitize_scale(sc.x));
        const float h = csz.y * std::abs(sanitize_scale(sc.y));

        const int col = static_cast<int>(con.anchor) % 3; // 0=Left, 1=Center, 2=Right
        const int row = static_cast<int>(con.anchor) / 3; // 0=Top, 1=Center, 2=Bottom

        float px = 0.0f;
        if (col == 0) {
            px = x0 + w * anc.x;
        } else if (col == 1) {
            px = (x0 + x1) * 0.5f + w * (anc.x - 0.5f);
        } else {
            px = x1 - w * (1.0f - anc.x);
        }

        float py = 0.0f;
        if (row == 0) {
            py = y1 - h * (1.0f - anc.y);
        } else if (row == 1) {
            py = (y0 + y1) * 0.5f + h * (anc.y - 0.5f);
        } else {
            py = y0 + h * anc.y;
        }

        (void)ui_.set_position(ch, px + con.offset_x, py + con.offset_y);
    }
    return true;
}

} // namespace ark::runtime
