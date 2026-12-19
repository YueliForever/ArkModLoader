#pragma once

#include "ark/core/owned_callback.hpp"

#include <atomic>
#include <climits>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

#include "ark/core/hal.hpp"
#include "ark/core/native_hook_registry.hpp"
#include "game/views/gameplay_views.hpp"
#include "storage_service/settings_port.hpp"
#include "ui_service/ui_bridge_port.hpp"

namespace ark::core {
class VirtualFileSystem;
} // namespace ark::core

namespace ark::runtime {

struct NativeMenuStatus {
    bool native_settings_hooked = false;
    bool native_settings_enabled = false;
    int32_t native_settings_extra_tabs = 0;
    bool pause_overlay_hooked = false;
};

struct PauseButtonPlacement {
    float x = 0.0f;
    float y = 0.0f;
    float scale = 1.0f;
    float effective_width = 0.0f;
};

// Native SettingsLayerV2 pages and PauseLayer extensions shared by Mods.
class NativeMenuService {
public:
    using PauseOverlayCallback = std::function<void(ArkNodeHandle overlay_root, void* pause_layer_ptr)>;
    using PauseButtonCallback = std::function<void(const std::string& button_id)>;

    NativeMenuService(ISettingsPort* settings = nullptr,
                      IUiBridgePort* ui = nullptr,
                      core::ILogger* logger = nullptr,
                      const core::VirtualFileSystem* vfs = nullptr);
    ~NativeMenuService();

    NativeMenuService(const NativeMenuService&) = delete;
    NativeMenuService& operator=(const NativeMenuService&) = delete;

    void set_bindings(std::shared_ptr<const bindings::ResolvedBindings> bindings) {
        bindings_.set(std::move(bindings));
    }
    using NodeIdTagger = std::function<void(void* raw_node, void* owner_scene, std::string_view node_id)>;
    void set_node_id_tagger(NodeIdTagger tagger);
    [[nodiscard]] static std::vector<PauseButtonPlacement> compute_pause_button_row_layout(
        size_t count,
        float center_x,
        float y,
        float base_button_width,
        float base_spacing,
        float base_scale,
        float max_row_width);
    bool install(const core::IBinaryImage& image, core::NativeHookRegistry& registry);
    void uninstall();

    /* Native SettingsLayerV2 tab/page injection */
    bool enable_native_settings_pages(bool enable);
    [[nodiscard]] bool is_native_settings_enabled() const noexcept { return native_settings_enabled_.load(); }

    /* PauseLayer lifecycle & native button injection */
    uint64_t on_pause_overlay(std::string owner_mod_id, PauseOverlayCallback cb);
    bool unregister_pause_overlay(uint64_t handle);

    uint64_t add_pause_button(std::string owner_mod_id,
                              std::string button_id,
                              std::string label_utf8,
                              PauseButtonCallback on_click);
    bool remove_pause_button(uint64_t handle);
    [[nodiscard]] ArkNodeHandle pause_overlay_root() const;

    void unregister_mod(std::string_view mod_id);
    void set_blank_sandbox_mode(bool active) noexcept;
    [[nodiscard]] bool is_blank_sandbox_mode() const noexcept {
        return blank_sandbox_mode_.load(std::memory_order_acquire);
    }
    void on_pause_overlay_exit(void* overlay = nullptr);
    void on_gameplay_exit();
    [[nodiscard]] NativeMenuStatus status() const;

    /* Internal native hook entry points */
    void handle_settings_create_pre();
    void handle_settings_tab_title_post(const void* context, uintptr_t caller_rva);
    void handle_settings_page_append_post(void* page_view, uintptr_t caller_rva);
    void handle_pause_overlay_post(void* overlay);
    /* Internal callback dispatch for native row & pause button closures */
    int32_t eval_row_getter(const std::string& item_id, bool is_action, bool is_slider, int32_t slider_steps) const;
    void eval_row_setter(const std::string& item_id, bool is_action, bool is_slider,
                         int32_t slider_steps, int32_t option_index);
    void dispatch_pause_button_click(uint64_t handle, const std::string& button_id);

private:
    core::ResourceDomain ownership_;
    struct PauseOverlayListener {
        uint64_t handle = 0;
        std::string owner_mod_id;
        PauseOverlayCallback cb;
        core::OwnerToken owner = core::current_owner();
    };

    struct PauseButtonSpec {
        uint64_t handle = 0;
        std::string owner_mod_id;
        std::string button_id;
        std::string label_utf8;
        PauseButtonCallback on_click;
        core::OwnerToken owner = core::current_owner();
    };

    struct NativeSettingsTabPlan {
        std::string category_id;
        std::string label;
    };

    struct DetourSlots;

    void log(ArkLogLevel level, std::string_view msg) const;
    bool apply_dialog_index_relocation(int32_t extra_tabs);
    void restore_dialog_index_relocation();
    std::vector<NativeSettingsTabPlan> collect_extra_settings_tabs() const;
    void* build_native_settings_page(const std::string& category_id);
    void* build_native_settings_row(const std::string& item_id);
    void sync_pause_overlay_buttons_locked(void* overlay);
    ISettingsPort* settings_ = nullptr;
    IUiBridgePort* ui_ = nullptr;
    core::ILogger* logger_ = nullptr;
    const core::VirtualFileSystem* vfs_ = nullptr;
    core::NativeHookRegistry* registry_ = nullptr;
    bindings::BindingsHolder bindings_{};

    uintptr_t host_base_ = 0;
    uintptr_t settings_row_factory_ = 0;
    uintptr_t settings_tab_content_ = 0;
    uintptr_t settings_vec_push_back_ = 0;
    uintptr_t ref_release_ = 0;
    uintptr_t button_create_ = 0;
    uintptr_t button_set_title_text_ = 0;
    uintptr_t button_set_title_font_name_ = 0;
    uintptr_t button_set_title_font_size_ = 0;
    uintptr_t widget_update_size_pos_ = 0;
    uintptr_t widget_add_touch_listener_ = 0;
    std::vector<uint64_t> hook_handles_;
    std::unique_ptr<DetourSlots> slots_;
    bool native_settings_hooked_ = false;
    bool pause_overlay_hooked_ = false;

    std::atomic<bool> native_settings_enabled_{false};
    std::atomic<int32_t> patched_extra_tabs_{0};
    uint32_t base_word_0_ = 0;
    uint32_t base_word_1_ = 0;
    uint32_t base_word_2_ = 0;
    std::atomic<bool> extra_tabs_appended_this_open_{false};
    std::atomic<bool> blank_sandbox_mode_{false};


    std::shared_ptr<std::atomic<NativeMenuService*>> service_ref_;
    mutable std::mutex mutex_;
    uint64_t next_handle_ = 1;
    std::vector<NativeSettingsTabPlan> active_tab_plan_;
    std::vector<PauseOverlayListener> pause_overlay_listeners_;
    std::vector<PauseButtonSpec> pause_buttons_;
    void* active_pause_overlay_ = nullptr;
    float pause_base_center_x_ = 0.0f;
    float pause_base_y_ = 0.0f;
    float pause_base_spacing_ = 260.0f;
    float pause_base_button_width_ = 240.0f;
    float pause_base_scale_ = 1.0f;
    NodeIdTagger node_id_tagger_;
    struct InjectedPauseBtn {
        uint64_t handle = 0;
        void* node = nullptr;
    };
    std::vector<InjectedPauseBtn> injected_pause_btns_;

};

} // namespace ark::runtime
