#pragma once

#include <cstdint>

#include "ark_gameplay_visuals_api.h"

namespace ark_scenecontrol_ext {

/**
 * Multi-resolution viewport & CanvasScaler descriptor mapping ArcCreate's Unity
 * ScreenCanvas (2048x1536, width match) onto Cocos2d-x `DesignResolution`
 * across 16:9 phones, 4:3 tablets, and 21:9 notched/ultrawide displays.
 */
struct ScViewportMetrics {
    bool operator==(const ScViewportMetrics&) const = default;
    float design_width = 1280.0f;
    float design_height = 720.0f;
    float safe_left = 0.0f;
    float safe_right = 0.0f;
    float safe_top = 0.0f;
    float safe_bottom = 0.0f;
    float reference_width = 2048.0f;
    float reference_height = 1536.0f;
    float match_width_or_height = 0.0f; // ScreenCanvas and BackgroundCanvas

    // The background camera spans the render surface. The default UI
    // camera uses design pixels, which may have a different resolution.
    float surface_width = 0.0f;
    float surface_height = 0.0f;

    [[nodiscard]] static ScViewportMetrics make_16_by_9(float w = 1280.0f, float h = 720.0f) noexcept {
        ScViewportMetrics m{};
        m.design_width = w;
        m.design_height = h;
        return m;
    }

    [[nodiscard]] static ScViewportMetrics make_4_by_3(float w = 1024.0f, float h = 768.0f) noexcept {
        ScViewportMetrics m{};
        m.design_width = w;
        m.design_height = h;
        return m;
    }

    [[nodiscard]] static ScViewportMetrics make_21_by_9_notched(
        float w = 1680.0f, float h = 720.0f, float notch_inset_x = 88.0f) noexcept {
        ScViewportMetrics m{};
        m.design_width = w;
        m.design_height = h;
        m.safe_left = notch_inset_x;
        m.safe_right = notch_inset_x;
        return m;
    }
};

struct ScRectTransformInput {
    float rect_w = 100.0f;
    float rect_h = 100.0f;
    float anchor_min_x = 0.5f;
    float anchor_min_y = 0.5f;
    float anchor_max_x = 0.5f;
    float anchor_max_y = 0.5f;
    float pivot_x = 0.5f;
    float pivot_y = 0.5f;
    float anchored_x = 0.0f;
    float anchored_y = 0.0f;
    float anchored_z = 0.0f;
    float scale_x = 1.0f;
    float scale_y = 1.0f;
    float scale_z = 1.0f;
    bool use_safe_area = false;
    bool use_size_delta = false; // false = Unity SetSizeWithCurrentAnchors(rect_w, rect_h)
};

struct ScResolvedRect {
    float origin_x = 0.0f;     // Bottom-left X in Cocos design coordinates
    float origin_y = 0.0f;     // Bottom-left Y in Cocos design coordinates
    float width = 0.0f;        // Resolved width in Cocos design points
    float height = 0.0f;       // Resolved height in Cocos design points
    float pos_x = 0.0f;        // Cocos node local/parent-relative X at pivot
    float pos_y = 0.0f;        // Cocos node local/parent-relative Y at pivot
    float pos_z = 0.0f;        // Cocos Z
    float anchor_x = 0.5f;     // Cocos anchor X (= pivot_x)
    float anchor_y = 0.5f;     // Cocos anchor Y (= pivot_y)
    float scale_x = 1.0f;
    float scale_y = 1.0f;
    float scale_z = 1.0f;
    float world_left = 0.0f;
    float world_bottom = 0.0f;
    float world_right = 0.0f;
    float world_top = 0.0f;
    float canvas_scale = 1.0f;
};

struct ScWorldTransformResult {
    float pos_x = 0.0f;
    float pos_y = 0.0f;
    float pos_z = 0.0f;
    float rot_x = 0.0f;
    float rot_y = 0.0f;
    float rot_z = 0.0f;
    float scale_x = 1.0f;
    float scale_y = 1.0f;
    float scale_z = 1.0f;
};

/**
 * Computes the Unity `CanvasScaler.ScaleWithScreenSize` factor converting Unity
 * reference pixels to Cocos `DesignResolution` points.
 */
[[nodiscard]] float background_perspective_scale(const ScViewportMetrics& vp, float depth, float fov_offset = 0.0f) noexcept;

float compute_hud_scale(const ScViewportMetrics& vp) noexcept;
[[nodiscard]] float compute_canvas_scale(const ScViewportMetrics& vp) noexcept;

/**
 * Resolves the root ScreenCanvas rectangle (in Cocos design points), optionally
 * constrained by safe-area insets on 21:9 notched/cutout screens.
 */
void resolve_root_canvas_rect(const ScViewportMetrics& vp,
                              bool use_safe_area,
                              ScResolvedRect& out_root) noexcept;

/**
 * Resolves a Unity `RectTransform` inside an arbitrary parent `ScResolvedRect`
 * into Cocos2d-x node coordinates (position at pivot, anchor, content size, and
 * world-space bounding box). Strictly zero heap allocations.
 */
void resolve_rect_transform(const ScResolvedRect& parent_rect,
                            const ScViewportMetrics& vp,
                            const ScRectTransformInput& input,
                            ScResolvedRect& out) noexcept;

/**
 * Convenience overload resolving a top-level ScreenCanvas element directly from
 * `ScViewportMetrics`.
 */
void resolve_screen_rect_transform(const ScViewportMetrics& vp,
                                   const ScRectTransformInput& input,
                                   ScResolvedRect& out) noexcept;

/**
 * Resolves a child element anchored to a live native `JacketAnchor` screen rect
 * queried via `ArkGameplayVisualsAPI::get_native_target_screen_rect()`.
 */
void resolve_jacket_anchor_rect(const ArkScreenRect2D& jacket_rect,
                                const ScViewportMetrics& vp,
                                const ScRectTransformInput& input,
                                ScResolvedRect& out) noexcept;

/**
 * Resolves a `CameraCanvas` element onto the camera-facing world plane supplied by
 * `ArkGameplayVisualsAPI::get_camera_plane()`.
 */
void resolve_camera_canvas_rect(const ArkCameraPlane& plane,
                                const ScViewportMetrics& vp,
                                const ScRectTransformInput& input,
                                ScResolvedRect& out) noexcept;

/**
 * Maps Unity WorldSpace coordinates (meters, left-handed +X right) into Arcaea
 * Cocos3D world coordinates (100 units/meter, right-handed X-reflected).
 * Scene.worldCanvas has a separate WorldCanvasRealign parent in Gameplay.unity.
 */
void resolve_world_space_transform(float tx, float ty, float tz,
                                   float rx, float ry, float rz,
                                   float sx, float sy, float sz,
                                   ScWorldTransformResult& out, bool world_canvas_axes = false) noexcept;

} // namespace ark_scenecontrol_ext
