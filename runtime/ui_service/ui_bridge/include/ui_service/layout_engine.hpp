#pragma once

#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "host/node_handle.hpp"
#include "ui_service/cocos_bridge.hpp"

namespace ark::runtime {

enum class LayoutAxis : uint8_t {
    Row = 0,
    Column = 1,
};

enum class AxisAlignment : uint8_t {
    Start = 0,
    Center = 1,
    End = 2,
    Even = 3,
    Between = 4,
};

enum class LayoutAnchor : uint8_t {
    TopLeft = 0,
    TopCenter = 1,
    TopRight = 2,
    CenterLeft = 3,
    Center = 4,
    CenterRight = 5,
    BottomLeft = 6,
    BottomCenter = 7,
    BottomRight = 8,
};

struct LayoutSafeAreaInsets {
    float top = 0.0f;
    float bottom = 0.0f;
    float left = 0.0f;
    float right = 0.0f;
};

struct AxisLayoutSpec {
    LayoutAxis axis = LayoutAxis::Row;
    AxisAlignment main_align = AxisAlignment::Center;
    AxisAlignment cross_align = AxisAlignment::Center;
    float gap = 8.0f;
    float padding_left = 0.0f;
    float padding_right = 0.0f;
    float padding_top = 0.0f;
    float padding_bottom = 0.0f;
    bool auto_scale = true;
    bool auto_grow = false;
    bool wrap = false;
    bool reverse = false;
    bool ignore_invisible = true;
    bool respect_safe_area = false;
    float max_main_extent = 0.0f;
    float default_child_w = 0.0f;
    float default_child_h = 0.0f;
};

struct AnchorLayoutSpec {
    LayoutAnchor default_anchor = LayoutAnchor::Center;
    float margin_top = 0.0f;
    float margin_bottom = 0.0f;
    float margin_left = 0.0f;
    float margin_right = 0.0f;
    bool respect_safe_area = true;
    bool ignore_invisible = true;
};

struct AnchorChildConstraint {
    LayoutAnchor anchor = LayoutAnchor::Center;
    float offset_x = 0.0f;
    float offset_y = 0.0f;
};

/**
 * Lightweight Cocos2d-x Layout Engine (`AxisLayout` + `AnchorLayout` + Safe Area).
 *
 * Enables multi-Mod UI containers (such as `ark:main-menu/bottom-actions`,
 * `ark:top-bar/right-actions`, and `ark:pause/button-column`) to arrange dynamic
 * children cleanly without hardcoded coordinates or overlapping bounding boxes.
 */
class LayoutEngine {
public:
    using SafeAreaProvider = std::function<LayoutSafeAreaInsets()>;

    explicit LayoutEngine(CocosBridge& ui, core::ILogger* logger = nullptr);
    ~LayoutEngine() = default;

    LayoutEngine(const LayoutEngine&) = delete;
    LayoutEngine& operator=(const LayoutEngine&) = delete;

    void set_safe_area_provider(SafeAreaProvider provider);
    [[nodiscard]] LayoutSafeAreaInsets current_safe_area() const;

    bool set_axis_layout(ArkNodeHandle container, const AxisLayoutSpec& spec, bool apply_now = true);
    bool set_anchor_layout(ArkNodeHandle container, const AnchorLayoutSpec& spec, bool apply_now = true);
    bool set_anchor_child_constraint(ArkNodeHandle container,
                                     ArkNodeHandle child,
                                     const AnchorChildConstraint& constraint,
                                     bool apply_now = true);
    bool clear_layout(ArkNodeHandle container);
    [[nodiscard]] bool has_layout(ArkNodeHandle container) const;
    [[nodiscard]] std::optional<AxisLayoutSpec> get_axis_layout(ArkNodeHandle container) const;
    [[nodiscard]] std::optional<AnchorLayoutSpec> get_anchor_layout(ArkNodeHandle container) const;

    /* Recomputes child positions/scales for a layout-managed container. */
    bool update_layout(ArkNodeHandle container);

    /* Lifecycle hooks invoked automatically by CocosBridge / UiBridgeModule. */
    void on_children_changed(ArkNodeHandle container);
    void on_node_invalidated(ArkNodeHandle node);
    void on_scene_will_exit(void* scene_ptr);
    void on_viewport_changed();
    void clear_all();

    /* String parsing helpers for Lua/C-ABI ergonomics */
    [[nodiscard]] static LayoutAxis parse_axis(std::string_view s, LayoutAxis fallback = LayoutAxis::Row) noexcept;
    [[nodiscard]] static AxisAlignment parse_alignment(std::string_view s, AxisAlignment fallback = AxisAlignment::Center) noexcept;
    [[nodiscard]] static LayoutAnchor parse_anchor(std::string_view s, LayoutAnchor fallback = LayoutAnchor::Center) noexcept;

private:
    enum class LayoutKind : uint8_t { Axis = 0, Anchor = 1 };

    struct ManagedLayout {
        core::OwnerToken owner = core::current_owner();
        LayoutKind kind = LayoutKind::Axis;
        void* owner_scene = nullptr;
        AxisLayoutSpec axis{};
        AnchorLayoutSpec anchor{};
        std::unordered_map<ArkNodeHandle, Vec2f> baseline_scales;
        std::unordered_map<ArkNodeHandle, Vec2f> last_applied_scales;
        std::unordered_map<ArkNodeHandle, AnchorChildConstraint> anchor_children;
    };

    ManagedLayout* claim_layout_locked(ArkNodeHandle container);
    bool apply_axis_layout_locked(ArkNodeHandle container, ManagedLayout& entry);
    bool apply_anchor_layout_locked(ArkNodeHandle container, ManagedLayout& entry);

    CocosBridge& ui_;
    core::ILogger* logger_ = nullptr;
    mutable std::mutex mutex_;
    SafeAreaProvider safe_area_provider_;
    std::unordered_map<ArkNodeHandle, ManagedLayout> layouts_;
    core::ResourceDomain ownership_;
};

} // namespace ark::runtime
