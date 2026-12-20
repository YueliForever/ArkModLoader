#include "host/host_registrations.hpp"

#include "i18n_theme_service/i18n_theme_service.hpp"
#include "platform_bridge/platform_bridge_service.hpp"
#include "ui_service/layout_engine.hpp"
#include "ui_service/native_menu_service.hpp"
#include "ui_service/settings_ui_injector.hpp"
#include "ui_service/ui_bridge_port.hpp"
#include "ui_service/ui_tree_port.hpp"

namespace ark::runtime {

constexpr char kSettingsOwner[] = "__ark.settings_ui";

PlatformUiRegistration::PlatformUiRegistration(PlatformBridgeService* platform, IUiBridgePort* ui,
                                               LayoutEngine* layout, SettingsUiInjector* settings,
                                               I18nThemeService* locale, NativeMenuService* menu, IUiTreePort* tree)
    : platform_(platform), ui_(platform && ui ? ui : nullptr), layout_((platform || ui) ? layout : nullptr),
      settings_(settings), menu_(tree ? menu : nullptr), visible_size_(platform && ui), locale_(settings && locale),
      text_(settings && platform && !settings->has_text_input_handler()),
      picker_(settings && platform && !settings->has_file_pick_handler()) {
    if (visible_size_) {
        platform->set_visible_size_provider([ui]() -> std::pair<float, float> {
            const auto sz = ui->get_visible_size();
            return {sz.x, sz.y};
        });
        ui_->set_safe_area_design_provider([platform](float vis_w, float vis_h) -> std::array<float, 4> {
            const auto ins = platform->get_safe_area_insets_for_size(vis_w, vis_h);
            return {ins.top, ins.bottom, ins.left, ins.right};
        });
    }
    if (layout_) {
        layout_->set_safe_area_provider([ui = ui_, platform]() -> LayoutSafeAreaInsets {
            if (ui) {
                const auto geom = ui->frame_geometry_snapshot();
                return LayoutSafeAreaInsets{geom.safe_top, geom.safe_bottom, geom.safe_left, geom.safe_right};
            }
            const auto ins = platform->get_safe_area_insets();
            return LayoutSafeAreaInsets{ins.top, ins.bottom, ins.left, ins.right};
        });
    }
    if (text_) {
        settings->set_text_input_handler([platform](const std::string& title, const std::string& hint,
                                                     const std::string& current, auto done) {
            (void)platform->show_text_input(kSettingsOwner, title, hint, current, "OK", "Cancel",
                [cb = std::move(done)](uint64_t, bool accepted, const std::string& text) {
                    if (cb) cb(accepted, text);
                });
        });
    }
    if (picker_) {
        settings->set_file_pick_handler([platform](const std::string& mime, auto done) {
            (void)platform->pick_file(kSettingsOwner, mime.empty() ? std::string("*/*") : mime,
                [cb = std::move(done)](uint64_t, bool ok, const std::string& staged_path, const std::string&) {
                    if (cb) cb(ok, staged_path);
                });
        });
    }
    if (locale_) settings->set_locale_provider([locale] { return locale->locale(); });
    if (menu_) {
        menu_->set_node_id_tagger([tree](void* raw, void* scene, std::string_view id) {
            (void)tree->set_node_id_raw(raw, scene, id);
        });
    }
}

PlatformUiRegistration::~PlatformUiRegistration() {
    if (menu_) menu_->set_node_id_tagger({});
    if (locale_) settings_->set_locale_provider({});
    if (picker_) settings_->set_file_pick_handler({});
    if (text_) settings_->set_text_input_handler({});
    if (text_ || picker_) platform_->unregister_mod(kSettingsOwner);
    if (layout_) layout_->set_safe_area_provider({});
    if (ui_) ui_->set_safe_area_design_provider({});
    if (visible_size_) platform_->set_visible_size_provider({});
}

} // namespace ark::runtime
