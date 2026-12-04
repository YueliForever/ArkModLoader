#include "ui_service/settings_ui_injector.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <utility>

#include "game/views.hpp"

namespace ark::runtime {

namespace {

constexpr Color3u8 kColWhite{250, 248, 255};
constexpr Color3u8 kColInkPrimary{48, 36, 66};
constexpr Color3u8 kColInkMuted{102, 90, 124};
constexpr Color3u8 kColDivider{148, 134, 174};
constexpr Color3u8 kColAccentOn{30, 134, 82};
constexpr Color3u8 kColAccentOff{136, 128, 158};
constexpr Color3u8 kColAccentSlider{52, 122, 198};
constexpr Color3u8 kColAccentAction{96, 58, 162};

constexpr float kRowW = 744.0f;
constexpr float kRowH = 72.0f;
constexpr float kRowStep = 80.0f;
constexpr float kRowHalfVis = 36.0f;

std::string format_float_short(float v) {
    char buf[32]{};
    std::snprintf(buf, sizeof(buf), "%.2f", static_cast<double>(v));
    return std::string(buf);
}

std::string format_slider_value(float v, bool is_integer) {
    if (is_integer) {
        char buf[32]{};
        std::snprintf(buf, sizeof(buf), "%lld", static_cast<long long>(std::llround(static_cast<double>(v))));
        return std::string(buf);
    }
    return format_float_short(v);
}

std::string basename_display(std::string_view path) {
    const size_t pos = path.find_last_of("/\\");
    if (pos == std::string_view::npos || pos + 1 >= path.size()) return std::string(path);
    return std::string(path.substr(pos + 1));
}

/* UTF-8 safe display truncation counting wide CJK glyphs as 2 columns. */
std::string truncate_display(std::string_view s, size_t max_cols) {
    size_t cols = 0;
    size_t i = 0;
    size_t cut_pos = 0;
    while (i < s.size()) {
        const uint8_t c = static_cast<uint8_t>(s[i]);
        size_t clen = 1;
        size_t w = 1;
        if ((c & 0x80u) == 0) {
            clen = 1;
            w = 1;
        } else if ((c & 0xE0u) == 0xC0u) {
            clen = 2;
            w = 1;
        } else if ((c & 0xF0u) == 0xE0u) {
            clen = 3;
            w = 2;
        } else if ((c & 0xF8u) == 0xF0u) {
            clen = 4;
            w = 2;
        }
        if (i + clen > s.size()) break;
        if (cols + w > max_cols) {
            return std::string(s.substr(0, cut_pos)) + "...";
        }
        cols += w;
        i += clen;
        if (cols + 3 <= max_cols) {
            cut_pos = i;
        }
    }
    return std::string(s);
}

/* Pixel-accurate UTF-8 label fitting via Cocos getContentSize (falls back to column cap in headless mocks). */
void fit_label_width(IUiBridgePort& bridge,
                     ArkNodeHandle lbl,
                     std::string_view full_text,
                     float scale,
                     float max_px,
                     size_t fallback_cols) {
    if (lbl == kInvalidNodeHandle || full_text.empty()) return;
    bridge.set_text(lbl, full_text);
    const auto sz = bridge.get_content_size(lbl);
    if (!sz || sz->x <= 1.0f) {
        if (fallback_cols > 0) {
            const std::string trimmed = truncate_display(full_text, fallback_cols);
            if (trimmed != full_text) bridge.set_text(lbl, trimmed);
        }
        return;
    }
    const float eff_scale = scale > 0.01f ? scale : 1.0f;
    if (sz->x * eff_scale <= max_px) return;

    std::vector<size_t> bounds{0};
    for (size_t i = 0; i < full_text.size();) {
        const uint8_t c = static_cast<uint8_t>(full_text[i]);
        size_t clen = 1;
        if ((c & 0x80u) == 0) clen = 1;
        else if ((c & 0xE0u) == 0xC0u) clen = 2;
        else if ((c & 0xF0u) == 0xE0u) clen = 3;
        else if ((c & 0xF8u) == 0xF0u) clen = 4;
        if (i + clen > full_text.size()) break;
        i += clen;
        bounds.push_back(i);
    }
    if (bounds.size() <= 2) return;

    size_t lo = 1;
    size_t hi = bounds.size() - 2;
    size_t best = 1;
    while (lo <= hi) {
        const size_t mid = lo + (hi - lo) / 2;
        const std::string cand = std::string(full_text.substr(0, bounds[mid])) + "...";
        bridge.set_text(lbl, cand);
        const auto msz = bridge.get_content_size(lbl);
        if (msz && msz->x * eff_scale <= max_px) {
            best = mid;
            lo = mid + 1;
        } else {
            if (mid == 0) break;
            hi = mid - 1;
        }
    }
    bridge.set_text(lbl, std::string(full_text.substr(0, bounds[best])) + "...");
}

ButtonPressCallback make_press_feedback(IUiBridgePort* bridge,
                                                            ArkNodeHandle bg,
                                                            ArkNodeHandle lbl,
                                                            float bg_sx,
                                                            float bg_sy,
                                                            float lbl_scale) {
    return [bridge, bg, lbl, bg_sx, bg_sy, lbl_scale](bool pressed) {
        if (!bridge) return;
        const float k = pressed ? 0.94f : 1.0f;
        if (bg != kInvalidNodeHandle && bridge->is_valid(bg)) {
            bridge->set_scale(bg, bg_sx * k, bg_sy * k);
        }
        if (lbl != kInvalidNodeHandle && bridge->is_valid(lbl)) {
            bridge->set_scale(lbl, lbl_scale * k, lbl_scale * k);
        }
    };
}

} // namespace

SettingsUiInjector::SettingsUiInjector(ISettingsPort& registry,
                                       IUiBridgePort& bridge,
                                       ITouchRouterPort* touch,
                                       core::ILogger* logger)
    : registry_(registry), bridge_(bridge), touch_(touch), logger_(logger) {}

SettingsUiInjector::~SettingsUiInjector() {
    close_modal();
    if (touch_ && entry_btn_touch_id_ != 0) {
        touch_->unregister_button(entry_btn_touch_id_);
        entry_btn_touch_id_ = 0;
    }
    if (entry_lbl_ != kInvalidNodeHandle && bridge_.is_valid(entry_lbl_)) {
        bridge_.remove_node(entry_lbl_);
    }
    if (entry_btn_ != kInvalidNodeHandle && bridge_.is_valid(entry_btn_)) {
        bridge_.remove_node(entry_btn_);
    }
    entry_lbl_ = kInvalidNodeHandle;
    entry_btn_ = kInvalidNodeHandle;
}

DesignRect SettingsUiInjector::base_rect_to_design(float lx, float ly, float lw, float lh) const noexcept {
    const float dx = base_cx_ + (lx - base_w_ * 0.5f) * panel_scale_;
    const float dy = base_cy_ + (ly - base_h_ * 0.5f) * panel_scale_;
    return DesignRect{dx, dy, lw * panel_scale_, lh * panel_scale_};
}

void SettingsUiInjector::on_scene_enter(std::string_view scene_name, ArkNodeHandle root_handle) {
    if (scene_name != "SettingsLayerV2" || root_handle == kInvalidNodeHandle) return;

    // Clean any stale state from a prior settings layer visit
    if (settings_root_ != kInvalidNodeHandle) {
        on_scene_exit(scene_name, settings_root_);
    }

    if (!native_settings_button_enabled_ || registry_.item_count() == 0) {
        return;
    }

    settings_root_ = root_handle;
    settings_scene_ptr_ = bridge_.owner_scene_of(root_handle);

    const VisibleRect vr = bridge_.get_visible_rect();
    const float btn_w = std::clamp(vr.width * 0.140f, 152.0f, 192.0f);
    const float btn_h = std::clamp(btn_w * (76.0f / 224.0f), 46.0f, 58.0f);
    const float bx = vr.origin_x + vr.width - btn_w * 0.5f - 28.0f;
    const float by = vr.origin_y + btn_h * 0.5f + 16.0f;

    // Attach entry button to DialogLayerV2's animated content container (+0x2F0) so its
    // fade/scale open & close animations stay 100% locked-step with the native Settings dialog!
    ArkNodeHandle entry_parent = settings_root_;
    float local_bx = bx;
    float local_by = by;
    ArkNodeHandle dialog_container = bridge_.get_dialog_v2_content_container(settings_root_);
    if (dialog_container != kInvalidNodeHandle) {
        const auto cpos = bridge_.get_position(dialog_container);
        const auto csz  = bridge_.get_content_size(dialog_container);
        const auto canc = bridge_.get_anchor(dialog_container);
        if (cpos && csz && csz->x > 100.0f && csz->y > 100.0f) {
            const Vec2f a = canc.value_or(Vec2f{0.5f, 0.5f});
            const float origin_x = cpos->x - a.x * csz->x;
            const float origin_y = cpos->y - a.y * csz->y;
            entry_parent = dialog_container;
            local_bx = bx - origin_x;
            local_by = by - origin_y;
        }
    }

    // Prefer native ui::Button (zero TouchRouter dependency); fall back to Sprite + TouchRouter
    entry_btn_ = bridge_.create_native_button(
        kOwnerId,
        entry_parent,
        "img/1080/ark_mod_manager/btn_primary.png",
        "img/1080/ark_mod_manager/btn_primary_pressed.png",
        180,
        [this]() { open_modal(); });

    if (entry_btn_ == kInvalidNodeHandle) {
        entry_btn_ = bridge_.create_sprite(kOwnerId, entry_parent, "layouts/dialog/dialogtop.png", 180);
        if (entry_btn_ != kInvalidNodeHandle && touch_) {
            entry_btn_touch_id_ = touch_->register_button(
                kOwnerId,
                settings_scene_ptr_,
                entry_btn_,
                DesignRect{bx, by, btn_w, btn_h},
                false,
                [this]() {
                    bridge_.play_ui_sfx(bindings::AudioConstants::kDefaultClickSfxId);
                    open_modal();
                });
        }
    }

    if (entry_btn_ != kInvalidNodeHandle) {
        bridge_.set_anchor(entry_btn_, 0.5f, 0.5f);
        bridge_.set_cascade_opacity(entry_btn_, true);
        bridge_.size_sprite(entry_btn_, btn_w, btn_h);
        bridge_.set_position(entry_btn_, local_bx, local_by);

        // Attach label as sibling on the same animated container so typography never distorts
        entry_lbl_ = bridge_.create_label(kOwnerId, entry_parent, "Mod 设定", 0.56f, 181);
        if (entry_lbl_ != kInvalidNodeHandle) {
            bridge_.set_anchor(entry_lbl_, 0.5f, 0.5f);
            bridge_.set_position(entry_lbl_, local_bx, local_by);
            bridge_.set_color(entry_lbl_, kColWhite);
        }
    }
}

void SettingsUiInjector::on_scene_exit(std::string_view scene_name, ArkNodeHandle root_handle) {
    if (modal_open_) {
        void* exiting_scene = (root_handle != kInvalidNodeHandle) ? bridge_.owner_scene_of(root_handle) : nullptr;
        if (root_handle == kInvalidNodeHandle ||
            root_handle == modal_host_root_ ||
            (exiting_scene != nullptr && exiting_scene == modal_scene_ptr_)) {
            close_modal(false);
        }
    }
    if (scene_name != "SettingsLayerV2") return;
    if (modal_open_ && modal_target_ == SettingTarget::NativeSettings) {
        close_modal(false);
    }
    if (touch_ && entry_btn_touch_id_ != 0) {
        touch_->unregister_button(entry_btn_touch_id_);
        entry_btn_touch_id_ = 0;
    }
    if (entry_lbl_ != kInvalidNodeHandle && bridge_.is_valid(entry_lbl_)) {
        bridge_.remove_node(entry_lbl_);
    }
    if (entry_btn_ != kInvalidNodeHandle && bridge_.is_valid(entry_btn_)) {
        bridge_.remove_node(entry_btn_);
    }
    entry_lbl_ = kInvalidNodeHandle;
    entry_btn_ = kInvalidNodeHandle;
    settings_root_ = kInvalidNodeHandle;
    settings_scene_ptr_ = nullptr;
}

void SettingsUiInjector::unregister_mod(std::string_view mod_id) {
    if (modal_open_ && modal_target_ == SettingTarget::ModConfig && modal_mod_id_ == mod_id) {
        close_modal(false);
    }
}

void SettingsUiInjector::set_active_category(std::string_view category_id) {
    active_category_ = std::string(category_id);
    submenu_stack_.clear();
    scroll_offset_ = 0.0f;
    if (modal_open_) {
        rebuild_tabs();
        rebuild_rows();
    }
}

void SettingsUiInjector::refresh() {
    if (!modal_open_) return;
    rebuild_tabs();
    rebuild_rows();
}

bool SettingsUiInjector::open_submenu(std::string_view submenu_id, std::string_view title) {
    if (!modal_open_ || submenu_id.empty()) return false;
    if (!submenu_stack_.empty() && submenu_stack_.back().id == submenu_id) {
        refresh();
        return true;
    }
    if (submenu_stack_.size() >= 4) return false;
    submenu_stack_.push_back(SubmenuFrame{
        std::string(submenu_id),
        title.empty() ? std::string(submenu_id) : std::string(title),
        scroll_offset_,
    });
    scroll_offset_ = 0.0f;
    rebuild_tabs();
    rebuild_rows();
    return true;
}

bool SettingsUiInjector::go_back() {
    if (!modal_open_ || submenu_stack_.empty()) return false;
    scroll_offset_ = submenu_stack_.back().saved_scroll;
    submenu_stack_.pop_back();
    rebuild_tabs();
    rebuild_rows();
    return true;
}

std::string SettingsUiInjector::current_submenu() const {
    return submenu_stack_.empty() ? std::string{} : submenu_stack_.back().id;
}

bool SettingsUiInjector::open_modal() {
    return open_modal_internal(settings_root_, SettingTarget::NativeSettings, {},
                               "ArkModLoader · Mod 设定", nullptr);
}

bool SettingsUiInjector::open_mod_config(std::string_view mod_id,
                                         ArkNodeHandle parent_root,
                                         std::string_view display_name,
                                         std::function<void()> on_close) {
    if (mod_id.empty() || !registry_.has_mod_config(mod_id)) return false;
    if (modal_open_) close_modal(false);
    const std::string title =
        (display_name.empty() ? std::string(mod_id) : std::string(display_name)) + " · 配置";
    return open_modal_internal(parent_root, SettingTarget::ModConfig, mod_id, title, std::move(on_close));
}

bool SettingsUiInjector::open_modal_internal(ArkNodeHandle host_root,
                                             SettingTarget target,
                                             std::string_view mod_id,
                                             std::string_view header_title,
                                             std::function<void()> on_close) {
    if (modal_open_) return true;
    if (host_root == kInvalidNodeHandle || !bridge_.is_valid(host_root)) return false;

    modal_host_root_ = host_root;
    modal_scene_ptr_ = bridge_.owner_scene_of(host_root);
    modal_target_ = target;
    modal_mod_id_ = std::string(mod_id);
    modal_on_close_ = std::move(on_close);
    active_category_.clear();
    submenu_stack_.clear();

    const VisibleRect vr = bridge_.get_visible_rect();
    const float cx = vr.origin_x + vr.width * 0.5f;
    const float cy = vr.origin_y + vr.height * 0.5f;

    // 1. Translucent dark scrim covering full visible rect
    ArkNodeHandle dim = bridge_.create_draw_node(kOwnerId, host_root, 200);
    if (dim != kInvalidNodeHandle) {
        bridge_.draw_solid_rect(dim, vr.origin_x - 20.0f, vr.origin_y - 20.0f,
                                vr.width + 40.0f, vr.height + 40.0f, Color4u8{12, 10, 22, 168});
        modal_nodes_.push_back(dim);
    }

    // 2. Unified centered Arcaea dialog container (`dialogbase.png`, 801x691)
    //    Matches `ark.mod_manager`: all children live in `panel_base_` local space.
    panel_base_ = bridge_.create_sprite(kOwnerId, host_root, "layouts/dialog/dialogbase.png", 201);
    if (panel_base_ == kInvalidNodeHandle) {
        clear_modal_nodes();
        modal_host_root_ = kInvalidNodeHandle;
        modal_scene_ptr_ = nullptr;
        modal_mod_id_.clear();
        modal_on_close_ = nullptr;
        return false;
    }
    modal_nodes_.push_back(panel_base_);

    auto base_sz = bridge_.get_content_size(panel_base_);
    base_w_ = (base_sz && base_sz->x > 200.0f) ? base_sz->x : 801.0f;
    base_h_ = (base_sz && base_sz->y > 200.0f) ? base_sz->y : 691.0f;

    // `dialogtop.png` (801x159) has 28px chamfered bevel + 46px solid plum band (74px opaque) + 85px drop shadow.
    // Overhang = 72du places the chamfered top cleanly above `dialogbase`'s square top corners.
    const float top_overhang = 72.0f;
    const float total_panel_h = base_h_ + top_overhang;
    panel_scale_ = std::clamp(
        std::min({0.84f, (vr.width - 44.0f) / base_w_, (vr.height - 48.0f) / total_panel_h}),
        0.42f, 1.0f);
    base_cx_ = cx;
    base_cy_ = cy - top_overhang * 0.5f * panel_scale_;

    bridge_.set_anchor(panel_base_, 0.5f, 0.5f);
    bridge_.set_position(panel_base_, base_cx_, base_cy_);
    bridge_.set_scale(panel_base_, panel_scale_, panel_scale_);

    // 3. Native dark-plum header banner (`dialogtop.png`) flush with `panel_base_` outer border
    ArkNodeHandle top_bar = bridge_.create_sprite(kOwnerId, panel_base_, "layouts/dialog/dialogtop.png", 10);
    if (top_bar != kInvalidNodeHandle) {
        bridge_.set_anchor(top_bar, 0.5f, 1.0f);
        bridge_.set_position(top_bar, base_w_ * 0.5f, base_h_ + top_overhang);
        auto top_sz = bridge_.get_content_size(top_bar);
        const float target_tw = base_w_ + 4.0f;
        if (top_sz && top_sz->x > 1.0f && top_sz->y > 1.0f) {
            bridge_.size_sprite(top_bar, target_tw, top_sz->y * (target_tw / top_sz->x));
        }
    }

    ArkNodeHandle title = bridge_.create_label(
        kOwnerId, panel_base_, header_title, 0.86f, 15);
    if (title != kInvalidNodeHandle) {
        bridge_.set_anchor(title, 0.5f, 0.5f);
        bridge_.set_position(title, base_w_ * 0.5f, base_h_ + 35.0f);
        bridge_.set_color(title, kColWhite);
        fit_label_width(bridge_, title, header_title, 0.86f, base_w_ - 80.0f, 32);
    }

    // 4. Fixed list viewport geometry + dividers + scrollbar track/thumb
    list_top_ = base_h_ - 98.0f;
    list_bot_ = 104.0f;
    const float vp_h = std::max(80.0f, list_top_ - list_bot_);
    const float vp_cy = list_bot_ + vp_h * 0.5f;

    ArkNodeHandle div_top = bridge_.create_sprite(kOwnerId, panel_base_, "img/white.png", 10);
    if (div_top != kInvalidNodeHandle) {
        bridge_.set_anchor(div_top, 0.5f, 0.5f);
        bridge_.set_position(div_top, base_w_ * 0.5f, list_top_ + 4.0f);
        bridge_.size_sprite(div_top, base_w_ - 56.0f, 2.0f);
        bridge_.set_color(div_top, kColDivider);
        bridge_.set_opacity(div_top, 135);
    }
    ArkNodeHandle div_bot = bridge_.create_sprite(kOwnerId, panel_base_, "img/white.png", 10);
    if (div_bot != kInvalidNodeHandle) {
        bridge_.set_anchor(div_bot, 0.5f, 0.5f);
        bridge_.set_position(div_bot, base_w_ * 0.5f, list_bot_ - 4.0f);
        bridge_.size_sprite(div_bot, base_w_ - 56.0f, 2.0f);
        bridge_.set_color(div_bot, kColDivider);
        bridge_.set_opacity(div_bot, 135);
    }

    scroll_vp_ = bridge_.create_sprite(kOwnerId, panel_base_, "img/white.png", 5);
    if (scroll_vp_ != kInvalidNodeHandle) {
        bridge_.set_anchor(scroll_vp_, 0.5f, 0.5f);
        bridge_.set_position(scroll_vp_, base_w_ * 0.5f, vp_cy);
        bridge_.size_sprite(scroll_vp_, base_w_ - 44.0f, vp_h);
        bridge_.set_opacity(scroll_vp_, 0);
    }

    scrollbar_track_ = bridge_.create_sprite(kOwnerId, panel_base_, "img/white.png", 18);
    if (scrollbar_track_ != kInvalidNodeHandle) {
        bridge_.set_anchor(scrollbar_track_, 0.5f, 0.5f);
        bridge_.set_position(scrollbar_track_, base_w_ - 14.0f, vp_cy);
        bridge_.size_sprite(scrollbar_track_, 5.0f, std::max(24.0f, vp_h - 16.0f));
        bridge_.set_color(scrollbar_track_, kColDivider);
        bridge_.set_opacity(scrollbar_track_, 65);
        bridge_.set_visible(scrollbar_track_, false);
    }
    scrollbar_thumb_ = bridge_.create_sprite(kOwnerId, panel_base_, "img/white.png", 19);
    if (scrollbar_thumb_ != kInvalidNodeHandle) {
        bridge_.set_anchor(scrollbar_thumb_, 0.5f, 0.5f);
        bridge_.set_position(scrollbar_thumb_, base_w_ - 14.0f, vp_cy);
        bridge_.size_sprite(scrollbar_thumb_, 5.0f, 48.0f);
        bridge_.set_color(scrollbar_thumb_, kColAccentAction);
        bridge_.set_opacity(scrollbar_thumb_, 185);
        bridge_.set_visible(scrollbar_thumb_, false);
    }

    // 5. Footer close button inside `panel_base_`
    const float close_w = 216.0f;
    const float close_h = 46.0f;
    const float close_x = base_w_ * 0.5f;
    const float close_y = 54.0f;
    ArkNodeHandle close_bg = bridge_.create_sprite(kOwnerId, panel_base_,
                                                   "img/1080/ark_mod_manager/footer_secondary.png", 25);
    bool close_fallback = false;
    if (close_bg == kInvalidNodeHandle) {
        close_bg = bridge_.create_sprite(kOwnerId, panel_base_, "layouts/dialog/dialogtop.png", 25);
        close_fallback = true;
    }
    if (close_bg != kInvalidNodeHandle) {
        bridge_.set_anchor(close_bg, 0.5f, 0.5f);
        bridge_.size_sprite(close_bg, close_w, close_h);
        bridge_.set_position(close_bg, close_x, close_y);
        auto close_sc = bridge_.get_scale(close_bg);
        const float csx = close_sc ? close_sc->x : 1.0f;
        const float csy = close_sc ? close_sc->y : 1.0f;

        ArkNodeHandle close_lbl = bridge_.create_label(kOwnerId, panel_base_, "关闭", 0.66f, 27);
        if (close_lbl != kInvalidNodeHandle) {
            bridge_.set_anchor(close_lbl, 0.5f, 0.5f);
            bridge_.set_position(close_lbl, close_x, close_y);
            bridge_.set_color(close_lbl, close_fallback ? kColWhite : kColInkPrimary);
        }

        if (touch_) {
            const uint64_t bid = touch_->register_button(
                kOwnerId,
                modal_scene_ptr_,
                close_bg,
                base_rect_to_design(close_x, close_y, close_w, close_h),
                true,
                [this]() {
                    bridge_.play_ui_sfx(bindings::AudioConstants::kDefaultClickSfxId);
                    close_modal(true);
                },
                make_press_feedback(&bridge_, close_bg, close_lbl, csx, csy, 0.66f));
            if (bid != 0) modal_touch_ids_.push_back(bid);
        }
    }

    // 6. Register modal touch capture + zero-allocation scroll region
    if (touch_) {
        touch_->push_modal(kModalId, modal_scene_ptr_);
        scroll_area_id_ = touch_->register_scroll_area(
            kOwnerId,
            modal_scene_ptr_,
            scroll_vp_,
            base_rect_to_design(base_w_ * 0.5f, vp_cy, base_w_ - 44.0f, vp_h),
            true,
            [this](float delta_y) {
                if (max_scroll_ <= 0.5f) return;
                const float local_dy = delta_y / std::max(0.1f, panel_scale_);
                const float next = std::clamp(scroll_offset_ + local_dy, 0.0f, max_scroll_);
                if (std::fabs(next - scroll_offset_) > 0.25f) {
                    scroll_offset_ = next;
                    layout_rows();
                }
            });
    }

    scroll_offset_ = 0.0f;
    modal_open_ = true;
    rebuild_tabs();
    rebuild_rows();
    if (logger_) {
        logger_->log(ARK_LOG_INFO, "SettingsUI",
                     (modal_target_ == SettingTarget::ModConfig
                          ? ("Opened private Mod Config modal for '" + modal_mod_id_ + "' (")
                          : std::string("Opened Mod Settings modal (")) +
                         std::to_string(rendered_rows_) + " visible row(s))");
    }
    return true;
}

void SettingsUiInjector::rebuild_tabs() {
    clear_tab_nodes();
    if (!modal_open_ || panel_base_ == kInvalidNodeHandle || !bridge_.is_valid(panel_base_)) return;

    // Submenu header bar: "< 返回" button + submenu title breadcrumb
    if (!submenu_stack_.empty()) {
        const float tab_y = base_h_ - 38.0f;
        const float back_w = 120.0f;
        const float back_h = 34.0f;
        const float back_x = 96.0f;
        ArkNodeHandle back_btn = bridge_.create_sprite(
            kOwnerId, panel_base_, "img/1080/ark_mod_manager/btn_secondary.png", 14);
        float bsx = 1.0f, bsy = 1.0f;
        if (back_btn != kInvalidNodeHandle) {
            bridge_.set_anchor(back_btn, 0.5f, 0.5f);
            bridge_.size_sprite(back_btn, back_w, back_h);
            bridge_.set_position(back_btn, back_x, tab_y);
            if (auto sc = bridge_.get_scale(back_btn)) {
                bsx = sc->x;
                bsy = sc->y;
            }
            tab_nodes_.push_back(back_btn);
        }
        const float back_lbl_scale = 0.56f;
        ArkNodeHandle back_lbl = bridge_.create_label(kOwnerId, panel_base_, "< 返回", back_lbl_scale, 16);
        if (back_lbl != kInvalidNodeHandle) {
            bridge_.set_anchor(back_lbl, 0.5f, 0.5f);
            bridge_.set_position(back_lbl, back_x, tab_y);
            bridge_.set_color(back_lbl, kColInkPrimary);
            tab_nodes_.push_back(back_lbl);
        }
        if (touch_) {
            const uint64_t bid = touch_->register_button(
                kOwnerId,
                modal_scene_ptr_,
                back_btn,
                base_rect_to_design(back_x, tab_y, back_w, back_h),
                true,
                [this]() {
                    bridge_.play_ui_sfx(bindings::AudioConstants::kDefaultClickSfxId);
                    go_back();
                },
                make_press_feedback(&bridge_, back_btn, back_lbl, bsx, bsy, back_lbl_scale));
            if (bid != 0) tab_touch_ids_.push_back(bid);
        }

        ArkNodeHandle crumb_lbl = bridge_.create_label(
            kOwnerId, panel_base_, truncate_display(submenu_stack_.back().title, 26), 0.64f, 16);
        if (crumb_lbl != kInvalidNodeHandle) {
            bridge_.set_anchor(crumb_lbl, 0.5f, 0.5f);
            bridge_.set_position(crumb_lbl, base_w_ * 0.5f + 40.0f, tab_y);
            bridge_.set_color(crumb_lbl, kColAccentAction);
            tab_nodes_.push_back(crumb_lbl);
        }

        subtitle_lbl_ = bridge_.create_label(kOwnerId, panel_base_, "", 0.50f, 14);
        if (subtitle_lbl_ != kInvalidNodeHandle) {
            bridge_.set_anchor(subtitle_lbl_, 0.5f, 0.5f);
            bridge_.set_position(subtitle_lbl_, base_w_ * 0.5f, base_h_ - 74.0f);
            bridge_.set_color(subtitle_lbl_, kColInkMuted);
            tab_nodes_.push_back(subtitle_lbl_);
        }
        return;
    }

    // Collect non-empty registered categories for the active target (root level)
    std::vector<SettingCategorySpec> non_empty;
    if (modal_target_ == SettingTarget::ModConfig) {
        for (const auto& cat : registry_.mod_categories(modal_mod_id_)) {
            if (!registry_.mod_item_snapshots_in_submenu(modal_mod_id_, cat.id, "").empty()) {
                non_empty.push_back(cat);
            }
        }
    } else {
        for (const auto& cat : registry_.categories()) {
            if (!registry_.all_item_snapshots_in_submenu(cat.id, "").empty()) {
                non_empty.push_back(cat);
            }
        }
    }

    if (!active_category_.empty()) {
        const bool exists = std::any_of(non_empty.begin(), non_empty.end(),
                                        [&](const SettingCategorySpec& c) { return c.id == active_category_; });
        if (!exists) active_category_.clear();
    }

    if (non_empty.size() >= 2) {
        struct TabDef {
            std::string id;
            std::string label;
        };
        std::vector<TabDef> tabs;
        tabs.push_back({"", "全部"});
        for (const auto& c : non_empty) {
            if (tabs.size() >= 6) break;
            tabs.push_back({c.id, c.label.empty() ? c.id : c.label});
        }

        const float usable_w = base_w_ - 64.0f;
        const float gap = 10.0f;
        const float tab_h = 34.0f;
        const float tab_y = base_h_ - 38.0f;
        const float count_f = static_cast<float>(tabs.size());
        const float tab_w = std::min(144.0f, (usable_w - gap * (count_f - 1.0f)) / count_f);
        const float total_w = tab_w * count_f + gap * (count_f - 1.0f);
        const float start_x = base_w_ * 0.5f - total_w * 0.5f + tab_w * 0.5f;

        for (size_t i = 0; i < tabs.size(); ++i) {
            const bool active = (tabs[i].id == active_category_);
            const float tx = start_x + static_cast<float>(i) * (tab_w + gap);
            const char* tex = active ? "img/1080/ark_mod_manager/btn_primary.png"
                                     : "img/1080/ark_mod_manager/btn_secondary.png";
            ArkNodeHandle btn = bridge_.create_sprite(kOwnerId, panel_base_, tex, 14);
            float sx = 1.0f, sy = 1.0f;
            if (btn != kInvalidNodeHandle) {
                bridge_.set_anchor(btn, 0.5f, 0.5f);
                bridge_.size_sprite(btn, tab_w, tab_h);
                bridge_.set_position(btn, tx, tab_y);
                if (auto sc = bridge_.get_scale(btn)) {
                    sx = sc->x;
                    sy = sc->y;
                }
                tab_nodes_.push_back(btn);
            }

            const float lbl_scale = 0.54f;
            ArkNodeHandle lbl = bridge_.create_label(
                kOwnerId, panel_base_, truncate_display(tabs[i].label, 10), lbl_scale, 16);
            if (lbl != kInvalidNodeHandle) {
                bridge_.set_anchor(lbl, 0.5f, 0.5f);
                bridge_.set_position(lbl, tx, tab_y);
                bridge_.set_color(lbl, active ? kColWhite : kColInkPrimary);
                tab_nodes_.push_back(lbl);
            }

            if (touch_) {
                const std::string target_cat = tabs[i].id;
                const uint64_t bid = touch_->register_button(
                    kOwnerId,
                    modal_scene_ptr_,
                    btn,
                    base_rect_to_design(tx, tab_y, tab_w, tab_h),
                    true,
                    [this, target_cat]() {
                        bridge_.play_ui_sfx(bindings::AudioConstants::kDefaultClickSfxId);
                        if (active_category_ != target_cat) {
                            active_category_ = target_cat;
                            scroll_offset_ = 0.0f;
                            rebuild_tabs();
                            rebuild_rows();
                        }
                    },
                    make_press_feedback(&bridge_, btn, lbl, sx, sy, lbl_scale));
                if (bid != 0) tab_touch_ids_.push_back(bid);
            }
        }

        subtitle_lbl_ = bridge_.create_label(kOwnerId, panel_base_, "", 0.50f, 14);
        if (subtitle_lbl_ != kInvalidNodeHandle) {
            bridge_.set_anchor(subtitle_lbl_, 0.5f, 0.5f);
            bridge_.set_position(subtitle_lbl_, base_w_ * 0.5f, base_h_ - 74.0f);
            bridge_.set_color(subtitle_lbl_, kColInkMuted);
            tab_nodes_.push_back(subtitle_lbl_);
        }
    } else {
        subtitle_lbl_ = bridge_.create_label(kOwnerId, panel_base_, "", 0.60f, 14);
        if (subtitle_lbl_ != kInvalidNodeHandle) {
            bridge_.set_anchor(subtitle_lbl_, 0.5f, 0.5f);
            bridge_.set_position(subtitle_lbl_, base_w_ * 0.5f, base_h_ - 52.0f);
            bridge_.set_color(subtitle_lbl_, kColInkPrimary);
            tab_nodes_.push_back(subtitle_lbl_);
        }
    }
}

void SettingsUiInjector::update_subtitle(size_t item_count) {
    if (subtitle_lbl_ == kInvalidNodeHandle || !bridge_.is_valid(subtitle_lbl_)) return;
    std::string text = "共 " + std::to_string(item_count) + " 项设定";
    if (max_scroll_ > 0.5f) {
        text += "  |  上下滑动列表浏览";
    }
    text += "  |  更改自动保存";
    bridge_.set_text(subtitle_lbl_, text);
}

void SettingsUiInjector::rebuild_rows() {
    clear_row_nodes();
    if (!modal_open_ || panel_base_ == kInvalidNodeHandle || !bridge_.is_valid(panel_base_)) return;

    const bool is_mod_cfg = (modal_target_ == SettingTarget::ModConfig);
    const std::string mod_id = modal_mod_id_;
    const std::string cur_sub = current_submenu();
    const std::string cat_filter = cur_sub.empty() ? active_category_ : std::string{};
    const auto items = is_mod_cfg ? registry_.mod_item_snapshots_in_submenu(mod_id, cat_filter, cur_sub)
                                  : registry_.all_item_snapshots_in_submenu(cat_filter, cur_sub);
    const float vp_h = std::max(80.0f, list_top_ - list_bot_);
    const float total_h = static_cast<float>(items.size()) * kRowStep + 12.0f;
    max_scroll_ = std::max(0.0f, total_h - vp_h);
    scroll_offset_ = std::clamp(scroll_offset_, 0.0f, max_scroll_);
    update_subtitle(items.size());

    if (items.empty()) {
        ArkNodeHandle empty_lbl = bridge_.create_label(kOwnerId, panel_base_, "暂无已注册的 Mod 设定", 0.62f, 16);
        if (empty_lbl != kInvalidNodeHandle) {
            bridge_.set_anchor(empty_lbl, 0.5f, 0.5f);
            bridge_.set_position(empty_lbl, base_w_ * 0.5f, (list_top_ + list_bot_) * 0.5f);
            bridge_.set_color(empty_lbl, kColInkMuted);
            row_nodes_.push_back(empty_lbl);
        }
        if (scrollbar_track_ != kInvalidNodeHandle && bridge_.is_valid(scrollbar_track_)) {
            bridge_.set_visible(scrollbar_track_, false);
        }
        if (scrollbar_thumb_ != kInvalidNodeHandle && bridge_.is_valid(scrollbar_thumb_)) {
            bridge_.set_visible(scrollbar_thumb_, false);
        }
        return;
    }

    const float card_x = base_w_ * 0.5f;
    const float accent_x = 44.0f;
    const float text_x = 62.0f;
    const float right_edge = card_x + kRowW * 0.5f - 18.0f;
    const float first_row_y = list_top_ - 42.0f;

    row_visuals_.reserve(items.size());
    for (size_t i = 0; i < items.size(); ++i) {
        const auto& snap = items[i];
        const float ry = first_row_y - static_cast<float>(i) * kRowStep + scroll_offset_;
        RowVisual rv{};
        rv.card_x = card_x;
        rv.accent_x = accent_x;
        rv.title_x = text_x;
        rv.desc_x = text_x;
        rv.has_desc = !snap.spec.description.empty();

        // 1. Row frosted card background (Header renders a sleek section banner without card chrome)
        const bool is_header = (snap.spec.type == SettingControlType::Header);
        if (is_header) {
            ArkNodeHandle bar = bridge_.create_sprite(kOwnerId, panel_base_, "img/white.png", 12);
            if (bar != kInvalidNodeHandle) {
                bridge_.set_anchor(bar, 0.5f, 0.5f);
                bridge_.size_sprite(bar, kRowW, 44.0f);
                bridge_.set_color(bar, kColDivider);
                bridge_.set_opacity(bar, 42);
                rv.card = bar;
                row_nodes_.push_back(bar);
            }
        } else {
            ArkNodeHandle card = bridge_.create_sprite(kOwnerId, panel_base_,
                                                       "img/1080/ark_mod_manager/mod_row_card.png", 12);
            if (card == kInvalidNodeHandle) {
                card = bridge_.create_draw_node(kOwnerId, panel_base_, 12);
                if (card != kInvalidNodeHandle) {
                    bridge_.draw_solid_rect(card, -kRowW * 0.5f, -kRowH * 0.5f, kRowW, kRowH,
                                            Color4u8{246, 244, 252, 240});
                }
            } else {
                bridge_.set_anchor(card, 0.5f, 0.5f);
                bridge_.size_sprite(card, kRowW, kRowH);
            }
            if (card != kInvalidNodeHandle) {
                rv.card = card;
                row_nodes_.push_back(card);
            }
        }

        // 2. Left status accent gem
        Color3u8 accent_col = kColAccentAction;
        if (snap.spec.type == SettingControlType::Toggle) {
            accent_col = (snap.cur_option != 0) ? kColAccentOn : kColAccentOff;
        } else if (snap.spec.type == SettingControlType::Slider ||
                   snap.spec.type == SettingControlType::TextInput ||
                   snap.spec.type == SettingControlType::FilePicker) {
            accent_col = kColAccentSlider;
        } else if (snap.spec.type == SettingControlType::TextDisplay) {
            accent_col = kColInkMuted;
        } else if (is_header) {
            accent_col = kColAccentAction;
        }
        ArkNodeHandle accent = bridge_.create_sprite(kOwnerId, panel_base_,
                                                     "img/1080/ark_mod_manager/mod_status_gem.png", 14);
        if (accent != kInvalidNodeHandle) {
            bridge_.set_anchor(accent, 0.5f, 0.5f);
            bridge_.size_sprite(accent, 6.0f, is_header ? 28.0f : 44.0f);
            bridge_.set_color(accent, accent_col);
            rv.accent = accent;
            row_nodes_.push_back(accent);
        }

        // 3. Title + optional description (left-aligned, pixel-accurate width fitting)
        const float ctrl_reserved_w =
            is_header                                             ? 12.0f
            : (snap.spec.type == SettingControlType::Slider)      ? 192.0f
            : (snap.spec.type == SettingControlType::TextDisplay) ? 204.0f
            : (snap.spec.type == SettingControlType::TextInput ||
               snap.spec.type == SettingControlType::FilePicker)  ? 182.0f
                                                                  : 150.0f;
        const float text_max_px = std::max(220.0f, (right_edge - ctrl_reserved_w) - text_x - 12.0f);
        const size_t max_text_cols = is_header ? 44u : ((snap.spec.type == SettingControlType::Slider) ? 28u : 34u);
        const std::string display_title =
            (!is_header && snap.spec.requires_restart) ? (snap.spec.title + " [需重启]") : snap.spec.title;
        const float title_scale = is_header ? 0.68f : 0.66f;
        ArkNodeHandle title_lbl = bridge_.create_label(
            kOwnerId, panel_base_, display_title, title_scale, 16);
        if (title_lbl != kInvalidNodeHandle) {
            bridge_.set_anchor(title_lbl, 0.0f, 0.5f);
            bridge_.set_color(title_lbl, is_header ? kColAccentAction : kColInkPrimary);
            fit_label_width(bridge_, title_lbl, display_title, title_scale, text_max_px, max_text_cols);
            rv.title_lbl = title_lbl;
            row_nodes_.push_back(title_lbl);
        }
        if (rv.has_desc) {
            ArkNodeHandle desc_lbl = bridge_.create_label(
                kOwnerId, panel_base_, snap.spec.description, 0.50f, 16);
            if (desc_lbl != kInvalidNodeHandle) {
                bridge_.set_anchor(desc_lbl, 0.0f, 0.5f);
                bridge_.set_color(desc_lbl, kColInkMuted);
                fit_label_width(bridge_, desc_lbl, snap.spec.description, 0.50f, text_max_px, max_text_cols + 10u);
                rv.desc_lbl = desc_lbl;
                row_nodes_.push_back(desc_lbl);
            }
        }

        // 4. Right-aligned interactive controls
        const std::string item_id = snap.spec.id;
        if (is_header) {
            // Non-interactive section divider; no right control.
        } else if (snap.spec.type == SettingControlType::Toggle) {
            const float bw = 136.0f;
            const float bh = 40.0f;
            const float bx = right_edge - bw * 0.5f;
            const bool is_on = (snap.cur_option != 0);
            const std::string opt_text =
                (!snap.spec.options.empty() && snap.cur_option >= 0 &&
                 static_cast<size_t>(snap.cur_option) < snap.spec.options.size())
                    ? snap.spec.options[static_cast<size_t>(snap.cur_option)]
                    : std::to_string(snap.cur_option);

            const char* btn_tex = is_on ? "img/1080/ark_mod_manager/btn_primary.png"
                                        : "img/1080/ark_mod_manager/btn_secondary.png";
            ArkNodeHandle btn = bridge_.create_sprite(kOwnerId, panel_base_, btn_tex, 18);
            float sx = 1.0f, sy = 1.0f;
            if (btn != kInvalidNodeHandle) {
                bridge_.set_anchor(btn, 0.5f, 0.5f);
                bridge_.size_sprite(btn, bw, bh);
                if (auto sc = bridge_.get_scale(btn)) {
                    sx = sc->x;
                    sy = sc->y;
                }
                row_nodes_.push_back(btn);
            }
            const float lbl_scale = 0.58f;
            ArkNodeHandle val_lbl = bridge_.create_label(
                kOwnerId, panel_base_, truncate_display(opt_text, 10), lbl_scale, 20);
            if (val_lbl != kInvalidNodeHandle) {
                bridge_.set_anchor(val_lbl, 0.5f, 0.5f);
                bridge_.set_color(val_lbl, is_on ? kColWhite : kColInkPrimary);
                row_nodes_.push_back(val_lbl);
            }
            rv.controls.push_back(ControlVisual{btn, val_lbl, bx});

            if (touch_) {
                const size_t opt_cnt = std::max<size_t>(1, snap.spec.options.size());
                const int32_t next_opt = static_cast<int32_t>((static_cast<size_t>(snap.cur_option) + 1) % opt_cnt);
                const uint64_t bid = touch_->register_button(
                    kOwnerId,
                    modal_scene_ptr_,
                    btn,
                    base_rect_to_design(bx, ry, bw, bh),
                    true,
                    [this, is_mod_cfg, mod_id, item_id, next_opt]() {
                        bridge_.play_ui_sfx(bindings::AudioConstants::kDefaultClickSfxId);
                        if (is_mod_cfg) {
                            registry_.set_mod_option(mod_id, item_id, next_opt);
                        } else {
                            registry_.set_option(item_id, next_opt);
                        }
                        if (modal_open_) rebuild_rows();
                    },
                    make_press_feedback(&bridge_, btn, val_lbl, sx, sy, lbl_scale));
                if (bid != 0) row_touch_ids_.push_back(bid);
            }
        } else if (snap.spec.type == SettingControlType::Slider) {
            const float step_bw = 48.0f;
            const float bh = 38.0f;
            const float plus_x = right_edge - step_bw * 0.5f;
            const float val_x = plus_x - 66.0f;
            const float minus_x = val_x - 66.0f;
            const float step = (snap.spec.step > 0.0f)
                                   ? snap.spec.step
                                   : (snap.spec.is_integer
                                          ? 1.0f
                                          : std::max(0.01f, (snap.spec.max_value - snap.spec.min_value) * 0.1f));
            const float cur_v = snap.cur_float;

            ArkNodeHandle minus_bg = bridge_.create_sprite(kOwnerId, panel_base_,
                                                           "img/1080/ark_mod_manager/btn_secondary.png", 18);
            float msx = 1.0f, msy = 1.0f;
            if (minus_bg != kInvalidNodeHandle) {
                bridge_.set_anchor(minus_bg, 0.5f, 0.5f);
                bridge_.size_sprite(minus_bg, step_bw, bh);
                if (auto sc = bridge_.get_scale(minus_bg)) {
                    msx = sc->x;
                    msy = sc->y;
                }
                row_nodes_.push_back(minus_bg);
            }
            const float step_lbl_scale = 0.66f;
            ArkNodeHandle minus_lbl = bridge_.create_label(kOwnerId, panel_base_, "-", step_lbl_scale, 20);
            if (minus_lbl != kInvalidNodeHandle) {
                bridge_.set_anchor(minus_lbl, 0.5f, 0.5f);
                bridge_.set_color(minus_lbl, kColInkPrimary);
                row_nodes_.push_back(minus_lbl);
            }
            rv.controls.push_back(ControlVisual{minus_bg, minus_lbl, minus_x});

            ArkNodeHandle val_lbl = bridge_.create_label(
                kOwnerId, panel_base_, format_slider_value(cur_v, snap.spec.is_integer), 0.58f, 20);
            if (val_lbl != kInvalidNodeHandle) {
                bridge_.set_anchor(val_lbl, 0.5f, 0.5f);
                bridge_.set_color(val_lbl, kColInkPrimary);
                row_nodes_.push_back(val_lbl);
            }
            rv.controls.push_back(ControlVisual{kInvalidNodeHandle, val_lbl, val_x});

            ArkNodeHandle plus_bg = bridge_.create_sprite(kOwnerId, panel_base_,
                                                          "img/1080/ark_mod_manager/btn_secondary.png", 18);
            float psx = 1.0f, psy = 1.0f;
            if (plus_bg != kInvalidNodeHandle) {
                bridge_.set_anchor(plus_bg, 0.5f, 0.5f);
                bridge_.size_sprite(plus_bg, step_bw, bh);
                if (auto sc = bridge_.get_scale(plus_bg)) {
                    psx = sc->x;
                    psy = sc->y;
                }
                row_nodes_.push_back(plus_bg);
            }
            ArkNodeHandle plus_lbl = bridge_.create_label(kOwnerId, panel_base_, "+", step_lbl_scale, 20);
            if (plus_lbl != kInvalidNodeHandle) {
                bridge_.set_anchor(plus_lbl, 0.5f, 0.5f);
                bridge_.set_color(plus_lbl, kColInkPrimary);
                row_nodes_.push_back(plus_lbl);
            }
            rv.controls.push_back(ControlVisual{plus_bg, plus_lbl, plus_x});

            if (touch_) {
                const uint64_t mid = touch_->register_button(
                    kOwnerId, modal_scene_ptr_, minus_bg, base_rect_to_design(minus_x, ry, step_bw, bh), true,
                    [this, is_mod_cfg, mod_id, item_id, cur_v, step]() {
                        bridge_.play_ui_sfx(bindings::AudioConstants::kDefaultClickSfxId);
                        if (is_mod_cfg) {
                            registry_.set_mod_float(mod_id, item_id, cur_v - step);
                        } else {
                            registry_.set_float(item_id, cur_v - step);
                        }
                        if (modal_open_) rebuild_rows();
                    },
                    make_press_feedback(&bridge_, minus_bg, minus_lbl, msx, msy, step_lbl_scale));
                if (mid != 0) row_touch_ids_.push_back(mid);

                const uint64_t pid = touch_->register_button(
                    kOwnerId, modal_scene_ptr_, plus_bg, base_rect_to_design(plus_x, ry, step_bw, bh), true,
                    [this, is_mod_cfg, mod_id, item_id, cur_v, step]() {
                        bridge_.play_ui_sfx(bindings::AudioConstants::kDefaultClickSfxId);
                        if (is_mod_cfg) {
                            registry_.set_mod_float(mod_id, item_id, cur_v + step);
                        } else {
                            registry_.set_float(item_id, cur_v + step);
                        }
                        if (modal_open_) rebuild_rows();
                    },
                    make_press_feedback(&bridge_, plus_bg, plus_lbl, psx, psy, step_lbl_scale));
                if (pid != 0) row_touch_ids_.push_back(pid);
            }
        } else if (snap.spec.type == SettingControlType::TextDisplay) {
            const float val_x = right_edge - 96.0f;
            ArkNodeHandle val_lbl = bridge_.create_label(
                kOwnerId, panel_base_, truncate_display(snap.cur_text, 20), 0.56f, 20);
            if (val_lbl != kInvalidNodeHandle) {
                bridge_.set_anchor(val_lbl, 0.5f, 0.5f);
                bridge_.set_color(val_lbl, kColInkMuted);
                row_nodes_.push_back(val_lbl);
            }
            rv.controls.push_back(ControlVisual{kInvalidNodeHandle, val_lbl, val_x});
        } else if (snap.spec.type == SettingControlType::TextInput) {
            const float bw = 168.0f;
            const float bh = 40.0f;
            const float bx = right_edge - bw * 0.5f;
            const std::string display = !snap.cur_text.empty()
                                            ? snap.cur_text
                                            : (!snap.spec.hint.empty() ? snap.spec.hint : std::string("编辑"));
            ArkNodeHandle btn = bridge_.create_sprite(
                kOwnerId, panel_base_, "img/1080/ark_mod_manager/btn_secondary.png", 18);
            float sx = 1.0f, sy = 1.0f;
            if (btn != kInvalidNodeHandle) {
                bridge_.set_anchor(btn, 0.5f, 0.5f);
                bridge_.size_sprite(btn, bw, bh);
                if (auto sc = bridge_.get_scale(btn)) {
                    sx = sc->x;
                    sy = sc->y;
                }
                row_nodes_.push_back(btn);
            }
            const float lbl_scale = 0.54f;
            ArkNodeHandle lbl = bridge_.create_label(
                kOwnerId, panel_base_, truncate_display(display, 14), lbl_scale, 20);
            if (lbl != kInvalidNodeHandle) {
                bridge_.set_anchor(lbl, 0.5f, 0.5f);
                bridge_.set_color(lbl, !snap.cur_text.empty() ? kColInkPrimary : kColInkMuted);
                row_nodes_.push_back(lbl);
            }
            rv.controls.push_back(ControlVisual{btn, lbl, bx});

            if (touch_) {
                const bool has_custom_action = static_cast<bool>(snap.spec.on_action);
                const std::string field_title = snap.spec.title;
                const std::string field_hint = snap.spec.hint;
                const std::string field_cur = snap.cur_text;
                const uint64_t bid = touch_->register_button(
                    kOwnerId, modal_scene_ptr_, btn, base_rect_to_design(bx, ry, bw, bh), true,
                    [this, is_mod_cfg, mod_id, item_id, has_custom_action, field_title, field_hint, field_cur]() {
                        bridge_.play_ui_sfx(bindings::AudioConstants::kDefaultClickSfxId);
                        if (has_custom_action) {
                            if (is_mod_cfg) {
                                registry_.trigger_mod_action(mod_id, item_id);
                            } else {
                                registry_.trigger_action(item_id);
                            }
                            return;
                        }
                        if (text_input_handler_) {
                            text_input_handler_(
                                field_title, field_hint, field_cur,
                                [this, is_mod_cfg, mod_id, item_id](bool accepted, const std::string& val) {
                                    if (!accepted) return;
                                    if (is_mod_cfg) {
                                        registry_.set_mod_text(mod_id, item_id, val);
                                    } else {
                                        registry_.set_text(item_id, val);
                                    }
                                    if (modal_open_) rebuild_rows();
                                });
                        }
                    },
                    make_press_feedback(&bridge_, btn, lbl, sx, sy, lbl_scale));
                if (bid != 0) row_touch_ids_.push_back(bid);
            }
        } else if (snap.spec.type == SettingControlType::FilePicker) {
            const float bw = 168.0f;
            const float bh = 40.0f;
            const float bx = right_edge - bw * 0.5f;
            const std::string display = !snap.cur_text.empty()
                                            ? basename_display(snap.cur_text)
                                            : (!snap.spec.hint.empty() ? snap.spec.hint : std::string("选择文件"));
            ArkNodeHandle btn = bridge_.create_sprite(
                kOwnerId, panel_base_, "img/1080/ark_mod_manager/btn_secondary.png", 18);
            float sx = 1.0f, sy = 1.0f;
            if (btn != kInvalidNodeHandle) {
                bridge_.set_anchor(btn, 0.5f, 0.5f);
                bridge_.size_sprite(btn, bw, bh);
                if (auto sc = bridge_.get_scale(btn)) {
                    sx = sc->x;
                    sy = sc->y;
                }
                row_nodes_.push_back(btn);
            }
            const float lbl_scale = 0.54f;
            ArkNodeHandle lbl = bridge_.create_label(
                kOwnerId, panel_base_, truncate_display(display, 14), lbl_scale, 20);
            if (lbl != kInvalidNodeHandle) {
                bridge_.set_anchor(lbl, 0.5f, 0.5f);
                bridge_.set_color(lbl, !snap.cur_text.empty() ? kColInkPrimary : kColInkMuted);
                row_nodes_.push_back(lbl);
            }
            rv.controls.push_back(ControlVisual{btn, lbl, bx});

            if (touch_) {
                const bool has_custom_action = static_cast<bool>(snap.spec.on_action);
                const std::string field_title = snap.spec.title;
                const std::string field_hint = snap.spec.hint;
                const std::string field_cur = snap.cur_text;
                const std::string mime = snap.spec.file_mime.empty() ? std::string("*/*") : snap.spec.file_mime;
                const uint64_t bid = touch_->register_button(
                    kOwnerId, modal_scene_ptr_, btn, base_rect_to_design(bx, ry, bw, bh), true,
                    [this, is_mod_cfg, mod_id, item_id, has_custom_action, field_title, field_hint, field_cur, mime]() {
                        bridge_.play_ui_sfx(bindings::AudioConstants::kDefaultClickSfxId);
                        if (has_custom_action) {
                            if (is_mod_cfg) {
                                registry_.trigger_mod_action(mod_id, item_id);
                            } else {
                                registry_.trigger_action(item_id);
                            }
                            return;
                        }
                        auto apply_path = [this, is_mod_cfg, mod_id, item_id](bool ok, const std::string& val) {
                            if (!ok) return;
                            if (is_mod_cfg) {
                                registry_.set_mod_text(mod_id, item_id, val);
                            } else {
                                registry_.set_text(item_id, val);
                            }
                            if (modal_open_) rebuild_rows();
                        };
                        if (file_pick_handler_) {
                            file_pick_handler_(mime, std::move(apply_path));
                        } else if (text_input_handler_) {
                            text_input_handler_(field_title, field_hint, field_cur, std::move(apply_path));
                        }
                    },
                    make_press_feedback(&bridge_, btn, lbl, sx, sy, lbl_scale));
                if (bid != 0) row_touch_ids_.push_back(bid);
            }
        } else if (snap.spec.type == SettingControlType::Submenu) {
            const float bw = 136.0f;
            const float bh = 40.0f;
            const float bx = right_edge - bw * 0.5f;
            const std::string sub_text =
                (!snap.spec.options.empty() && !snap.spec.options.front().empty())
                    ? snap.spec.options.front()
                    : std::string("进入 >");
            ArkNodeHandle btn = bridge_.create_sprite(
                kOwnerId, panel_base_, "img/1080/ark_mod_manager/btn_primary.png", 18);
            float sx = 1.0f, sy = 1.0f;
            if (btn != kInvalidNodeHandle) {
                bridge_.set_anchor(btn, 0.5f, 0.5f);
                bridge_.size_sprite(btn, bw, bh);
                if (auto sc = bridge_.get_scale(btn)) {
                    sx = sc->x;
                    sy = sc->y;
                }
                row_nodes_.push_back(btn);
            }
            const float lbl_scale = 0.58f;
            ArkNodeHandle lbl = bridge_.create_label(
                kOwnerId, panel_base_, truncate_display(sub_text, 10), lbl_scale, 20);
            if (lbl != kInvalidNodeHandle) {
                bridge_.set_anchor(lbl, 0.5f, 0.5f);
                bridge_.set_color(lbl, kColWhite);
                row_nodes_.push_back(lbl);
            }
            rv.controls.push_back(ControlVisual{btn, lbl, bx});

            if (touch_) {
                const std::string target_sub = snap.spec.target_submenu_id;
                const std::string sub_title = snap.spec.title;
                const uint64_t bid = touch_->register_button(
                    kOwnerId, modal_scene_ptr_, btn, base_rect_to_design(bx, ry, bw, bh), true,
                    [this, is_mod_cfg, mod_id, item_id, target_sub, sub_title]() {
                        bridge_.play_ui_sfx(bindings::AudioConstants::kDefaultClickSfxId);
                        if (is_mod_cfg) {
                            registry_.trigger_mod_action(mod_id, item_id);
                        } else {
                            registry_.trigger_action(item_id);
                        }
                        if (modal_open_ && !target_sub.empty()) {
                            open_submenu(target_sub, sub_title);
                        }
                    },
                    make_press_feedback(&bridge_, btn, lbl, sx, sy, lbl_scale));
                if (bid != 0) row_touch_ids_.push_back(bid);
            }
        } else {
            // ActionButton
            const float bw = 136.0f;
            const float bh = 40.0f;
            const float bx = right_edge - bw * 0.5f;
            const std::string action_text =
                (!snap.spec.options.empty() && !snap.spec.options.front().empty())
                    ? snap.spec.options.front()
                    : std::string("执行");

            ArkNodeHandle btn = bridge_.create_sprite(kOwnerId, panel_base_,
                                                      "img/1080/ark_mod_manager/btn_primary.png", 18);
            float sx = 1.0f, sy = 1.0f;
            if (btn != kInvalidNodeHandle) {
                bridge_.set_anchor(btn, 0.5f, 0.5f);
                bridge_.size_sprite(btn, bw, bh);
                if (auto sc = bridge_.get_scale(btn)) {
                    sx = sc->x;
                    sy = sc->y;
                }
                row_nodes_.push_back(btn);
            }
            const float lbl_scale = 0.58f;
            ArkNodeHandle lbl = bridge_.create_label(
                kOwnerId, panel_base_, truncate_display(action_text, 10), lbl_scale, 20);
            if (lbl != kInvalidNodeHandle) {
                bridge_.set_anchor(lbl, 0.5f, 0.5f);
                bridge_.set_color(lbl, kColWhite);
                row_nodes_.push_back(lbl);
            }
            rv.controls.push_back(ControlVisual{btn, lbl, bx});

            if (touch_) {
                const uint64_t bid = touch_->register_button(
                    kOwnerId, modal_scene_ptr_, btn, base_rect_to_design(bx, ry, bw, bh), true,
                    [this, is_mod_cfg, mod_id, item_id]() {
                        bridge_.play_ui_sfx(bindings::AudioConstants::kDefaultClickSfxId);
                        if (is_mod_cfg) {
                            registry_.trigger_mod_action(mod_id, item_id);
                        } else {
                            registry_.trigger_action(item_id);
                        }
                    },
                    make_press_feedback(&bridge_, btn, lbl, sx, sy, lbl_scale));
                if (bid != 0) row_touch_ids_.push_back(bid);
            }
        }

        row_visuals_.push_back(std::move(rv));
    }

    layout_rows();
}

void SettingsUiInjector::layout_rows() {
    const float first_row_y = list_top_ - 42.0f;
    size_t visible_count = 0;

    for (size_t i = 0; i < row_visuals_.size(); ++i) {
        const auto& rv = row_visuals_[i];
        const float ry = first_row_y - static_cast<float>(i) * kRowStep + scroll_offset_;
        const bool vis = ((ry + kRowHalfVis) <= (list_top_ + 2.0f)) &&
                         ((ry - kRowHalfVis) >= (list_bot_ - 2.0f));
        if (vis) ++visible_count;

        if (rv.card != kInvalidNodeHandle) {
            bridge_.set_position(rv.card, rv.card_x, ry);
            bridge_.set_visible(rv.card, vis);
        }
        if (rv.accent != kInvalidNodeHandle) {
            bridge_.set_position(rv.accent, rv.accent_x, ry);
            bridge_.set_visible(rv.accent, vis);
        }
        if (rv.title_lbl != kInvalidNodeHandle) {
            bridge_.set_position(rv.title_lbl, rv.title_x, rv.has_desc ? (ry + 14.0f) : ry);
            bridge_.set_visible(rv.title_lbl, vis);
        }
        if (rv.desc_lbl != kInvalidNodeHandle) {
            bridge_.set_position(rv.desc_lbl, rv.desc_x, ry - 14.0f);
            bridge_.set_visible(rv.desc_lbl, vis);
        }
        for (const auto& ctrl : rv.controls) {
            if (ctrl.bg != kInvalidNodeHandle) {
                bridge_.set_position(ctrl.bg, ctrl.x, ry);
                bridge_.set_visible(ctrl.bg, vis);
            }
            if (ctrl.lbl != kInvalidNodeHandle) {
                bridge_.set_position(ctrl.lbl, ctrl.x, ry);
                bridge_.set_visible(ctrl.lbl, vis);
            }
        }
    }
    rendered_rows_ = visible_count;

    // Update right-edge scrollbar track & thumb
    const bool show_scroll = (max_scroll_ > 0.5f);
    if (scrollbar_track_ != kInvalidNodeHandle && bridge_.is_valid(scrollbar_track_)) {
        bridge_.set_visible(scrollbar_track_, show_scroll);
    }
    if (scrollbar_thumb_ != kInvalidNodeHandle && bridge_.is_valid(scrollbar_thumb_)) {
        bridge_.set_visible(scrollbar_thumb_, show_scroll);
        if (show_scroll) {
            const float vp_h = std::max(80.0f, list_top_ - list_bot_);
            const float total_h = vp_h + max_scroll_;
            const float track_h = std::max(24.0f, vp_h - 16.0f);
            const float thumb_h = std::clamp(track_h * (vp_h / total_h), 32.0f, track_h);
            const float ratio = std::clamp(scroll_offset_ / max_scroll_, 0.0f, 1.0f);
            const float top_y = list_top_ - 8.0f - thumb_h * 0.5f;
            const float bot_y = list_bot_ + 8.0f + thumb_h * 0.5f;
            const float thumb_y = top_y - ratio * (top_y - bot_y);
            bridge_.size_sprite(scrollbar_thumb_, 5.0f, thumb_h);
            bridge_.set_position(scrollbar_thumb_, base_w_ - 14.0f, thumb_y);
        }
    }
}

void SettingsUiInjector::clear_tab_nodes() {
    if (touch_) {
        for (uint64_t id : tab_touch_ids_) touch_->unregister_button(id);
    }
    tab_touch_ids_.clear();
    for (ArkNodeHandle h : tab_nodes_) {
        if (bridge_.is_valid(h)) bridge_.remove_node(h);
    }
    tab_nodes_.clear();
    subtitle_lbl_ = kInvalidNodeHandle;
}

void SettingsUiInjector::clear_row_nodes() {
    if (touch_) {
        for (uint64_t id : row_touch_ids_) touch_->unregister_button(id);
    }
    row_touch_ids_.clear();
    for (ArkNodeHandle h : row_nodes_) {
        if (bridge_.is_valid(h)) bridge_.remove_node(h);
    }
    row_nodes_.clear();
    row_visuals_.clear();
    rendered_rows_ = 0;
}

void SettingsUiInjector::clear_modal_nodes() {
    clear_row_nodes();
    clear_tab_nodes();

    if (touch_) {
        for (uint64_t id : modal_touch_ids_) touch_->unregister_button(id);
        if (scroll_area_id_ != 0) {
            touch_->unregister_scroll_area(scroll_area_id_);
            scroll_area_id_ = 0;
        }
    }
    modal_touch_ids_.clear();

    for (ArkNodeHandle h : modal_nodes_) {
        if (bridge_.is_valid(h)) bridge_.remove_node(h);
    }
    modal_nodes_.clear();

    panel_base_ = kInvalidNodeHandle;
    scroll_vp_ = kInvalidNodeHandle;
    scrollbar_track_ = kInvalidNodeHandle;
    scrollbar_thumb_ = kInvalidNodeHandle;
    rendered_rows_ = 0;
}

void SettingsUiInjector::close_modal(bool invoke_on_close) {
    auto on_close = std::move(modal_on_close_);
    modal_on_close_ = nullptr;
    modal_host_root_ = kInvalidNodeHandle;
    modal_scene_ptr_ = nullptr;
    modal_mod_id_.clear();
    modal_target_ = SettingTarget::NativeSettings;
    submenu_stack_.clear();

    if (!modal_open_) {
        clear_modal_nodes();
        return;
    }
    modal_open_ = false;
    clear_modal_nodes();
    if (touch_) {
        touch_->pop_modal(kModalId);
    }
    if (invoke_on_close && on_close) {
        on_close();
    }
}

} // namespace ark::runtime
