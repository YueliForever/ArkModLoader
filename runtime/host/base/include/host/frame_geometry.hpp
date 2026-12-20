#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>

namespace ark::runtime {

/**
 * Explicit coordinate & matrix conventions for the per-frame unified read-only
 * geometry snapshot (H14 / P1-6). Every layer (layout, hit-test, drag, overlay
 * draw, input pipeline, gameplay projection, WebView) consumes the same frame
 * revision instead of deriving independent screen scales.
 */
enum class GeometryCoordOrigin : uint8_t {
    BottomLeft = 0,  // Cocos2d-x design space: (0,0) bottom-left, +X right, +Y up
    TopLeft = 1,     // Platform surface / UIKit / Android MotionEvent: +Y down
};

enum class GeometryCoordUnits : uint8_t {
    DesignPoints = 0,    // Cocos2d-x logical design units
    SurfacePixels = 1,   // Physical framebuffer / surface pixels
    Normalized01 = 2,    // [0..1] viewport-normalized fractions
};

enum class GeometryHandedness : uint8_t {
    RightHanded = 0,     // OpenGL / Cocos2d-x right-handed 3D space
    LeftHanded = 1,
};

enum class GeometryMatrixOrder : uint8_t {
    ColumnMajor = 0,     // OpenGL / Cocos2d-x Mat4 column-major (m[col*4 + row])
    RowMajor = 1,
};

enum class GeometryClipSpace : uint8_t {
    OpenGlNdcNeg1To1 = 0,  // x,y,z in [-1, 1]
    ZeroToOneZ = 1,
};

enum class GeometryTransformDirection : uint8_t {
    WorldToClip = 0,     // view_proj maps world -> clip; inv_view_proj maps clip -> world
};

struct FrameGeometrySnapshot {
    uint64_t frame_id = 0;
    uint64_t run_id = 0;
    uint64_t scene_generation = 0;
    uint64_t viewport_generation = 0;
    uint64_t geometry_revision = 0;
    uint64_t timing_group_transform_version = 0;

    // Logical design resolution and physical surface / GL viewport
    float design_width = 1280.0f;
    float design_height = 720.0f;
    float surface_width = 1280.0f;
    float surface_height = 720.0f;
    float viewport_x = 0.0f;
    float viewport_y = 0.0f;
    float viewport_width = 1280.0f;
    float viewport_height = 720.0f;

    // Visible rect in design coordinates (handles NO_BORDER letterbox/crop)
    float visible_origin_x = 0.0f;
    float visible_origin_y = 0.0f;
    float visible_width = 1280.0f;
    float visible_height = 720.0f;

    // GLView surface/design scale factors & policy
    float glview_scale_x = 1.0f;
    float glview_scale_y = 1.0f;
    int32_t resolution_policy = 0;
    float pixel_ratio = 1.0f;

    // Safe-area insets in design points AND normalized [0..0.45] fractions
    float safe_top = 0.0f;
    float safe_bottom = 0.0f;
    float safe_left = 0.0f;
    float safe_right = 0.0f;
    float safe_norm_top = 0.0f;
    float safe_norm_bottom = 0.0f;
    float safe_norm_left = 0.0f;
    float safe_norm_right = 0.0f;

    // Explicit coordinate & matrix conventions
    GeometryCoordOrigin coord_origin = GeometryCoordOrigin::BottomLeft;
    GeometryCoordUnits coord_units = GeometryCoordUnits::DesignPoints;
    GeometryHandedness handedness = GeometryHandedness::RightHanded;
    GeometryMatrixOrder matrix_order = GeometryMatrixOrder::ColumnMajor;
    GeometryClipSpace clip_space = GeometryClipSpace::OpenGlNdcNeg1To1;
    GeometryTransformDirection transform_direction = GeometryTransformDirection::WorldToClip;

    // Gameplay camera / mirror / sky-flip state
    bool mirrored = false;
    bool custom_mirror = false;
    bool flipped_sky_plane = false;
    bool camera_valid = false;
    bool inv_vp_valid = false;
    float cam_z = 0.0f;
    float cam_scale = 1.0f;
    float z_reference = 900.0f;
    uint16_t track_camera_mask = 0;

    // Column-major 4x4 world->clip and pre-inverted clip->world matrices
    std::array<float, 16> view_proj{
        1.0f, 0.0f, 0.0f, 0.0f,
        0.0f, 1.0f, 0.0f, 0.0f,
        0.0f, 0.0f, 1.0f, 0.0f,
        0.0f, 0.0f, 0.0f, 1.0f,
    };
    std::array<float, 16> inv_view_proj{
        1.0f, 0.0f, 0.0f, 0.0f,
        0.0f, 1.0f, 0.0f, 0.0f,
        0.0f, 0.0f, 1.0f, 0.0f,
        0.0f, 0.0f, 0.0f, 1.0f,
    };

    [[nodiscard]] bool viewport_metrics_equal(const FrameGeometrySnapshot& other,
                                              float eps = 1e-3f) const noexcept {
        auto eq = [eps](float a, float b) noexcept { return std::fabs(a - b) <= eps; };
        return resolution_policy == other.resolution_policy &&
               eq(design_width, other.design_width) &&
               eq(design_height, other.design_height) &&
               eq(surface_width, other.surface_width) &&
               eq(surface_height, other.surface_height) &&
               eq(viewport_x, other.viewport_x) &&
               eq(viewport_y, other.viewport_y) &&
               eq(viewport_width, other.viewport_width) &&
               eq(viewport_height, other.viewport_height) &&
               eq(visible_origin_x, other.visible_origin_x) &&
               eq(visible_origin_y, other.visible_origin_y) &&
               eq(visible_width, other.visible_width) &&
               eq(visible_height, other.visible_height) &&
               eq(glview_scale_x, other.glview_scale_x) &&
               eq(glview_scale_y, other.glview_scale_y) &&
               eq(pixel_ratio, other.pixel_ratio) &&
               eq(safe_top, other.safe_top) &&
               eq(safe_bottom, other.safe_bottom) &&
               eq(safe_left, other.safe_left) &&
               eq(safe_right, other.safe_right);
    }
};

struct GlViewRawMetrics {
    bool valid = false;
    float design_width = 1280.0f;
    float design_height = 720.0f;
    float surface_width = 1280.0f;
    float surface_height = 720.0f;
    float viewport_x = 0.0f;
    float viewport_y = 0.0f;
    float viewport_width = 1280.0f;
    float viewport_height = 720.0f;
    float scale_x = 1.0f;
    float scale_y = 1.0f;
    int32_t resolution_policy = 0;
};

/**
 * Single authoritative normalization of raw GLView metrics into consistent
 * visible rect, scale factors, and pixel ratio. Retires duplicated scale math
 * in TouchRouterService, CocosNodeOps, and overlay consumers.
 */
inline void populate_viewport_from_glview_metrics(const GlViewRawMetrics& raw,
                                                  FrameGeometrySnapshot& out) noexcept {
    const float dw = (std::isfinite(raw.design_width) && raw.design_width > 1.0f && raw.design_width < 32768.0f)
                         ? raw.design_width : 1280.0f;
    const float dh = (std::isfinite(raw.design_height) && raw.design_height > 1.0f && raw.design_height < 32768.0f)
                         ? raw.design_height : 720.0f;
    const float sw = (std::isfinite(raw.surface_width) && raw.surface_width > 1.0f && raw.surface_width < 32768.0f)
                         ? raw.surface_width : dw;
    const float sh = (std::isfinite(raw.surface_height) && raw.surface_height > 1.0f && raw.surface_height < 32768.0f)
                         ? raw.surface_height : dh;
    const float vpx = (std::isfinite(raw.viewport_x) && std::fabs(raw.viewport_x) < 32768.0f) ? raw.viewport_x : 0.0f;
    const float vpy = (std::isfinite(raw.viewport_y) && std::fabs(raw.viewport_y) < 32768.0f) ? raw.viewport_y : 0.0f;
    const float vpw = (std::isfinite(raw.viewport_width) && raw.viewport_width > 1.0f && raw.viewport_width < 32768.0f)
                          ? raw.viewport_width : sw;
    const float vph = (std::isfinite(raw.viewport_height) && raw.viewport_height > 1.0f && raw.viewport_height < 32768.0f)
                          ? raw.viewport_height : sh;

    float sx = raw.scale_x;
    float sy = raw.scale_y;
    if (!(std::isfinite(sx) && sx > 0.01f && sx < 64.0f)) {
        sx = (vpw > 1.0f && dw > 1.0f) ? (vpw / dw) : (sw / dw);
    }
    if (!(std::isfinite(sy) && sy > 0.01f && sy < 64.0f)) {
        sy = (vph > 1.0f && dh > 1.0f) ? (vph / dh) : (sh / dh);
    }
    if (!(std::isfinite(sy) && sy > 0.01f)) sy = 1.0f;
    if (!(std::isfinite(sx) && sx > 0.01f)) sx = sy;

    out.design_width = dw;
    out.design_height = dh;
    out.surface_width = sw;
    out.surface_height = sh;
    out.viewport_x = vpx;
    out.viewport_y = vpy;
    out.viewport_width = vpw;
    out.viewport_height = vph;
    out.glview_scale_x = sx;
    out.glview_scale_y = sy;
    out.resolution_policy = raw.resolution_policy;

    // Policy 1 == ResolutionPolicy::NO_BORDER (verified on Cocos2d-x 3.12 GLView)
    if (raw.resolution_policy == 1 && sw > 100.0f && sh > 100.0f && sx > 0.01f && sy > 0.01f) {
        const float vw = sw / sx;
        const float vh = sh / sy;
        if (vw > 100.0f && vh > 100.0f) {
            out.visible_origin_x = (dw - vw) * 0.5f;
            out.visible_origin_y = (dh - vh) * 0.5f;
            out.visible_width = vw;
            out.visible_height = vh;
        } else {
            out.visible_origin_x = 0.0f;
            out.visible_origin_y = 0.0f;
            out.visible_width = dw;
            out.visible_height = dh;
        }
    } else {
        out.visible_origin_x = 0.0f;
        out.visible_origin_y = 0.0f;
        out.visible_width = dw;
        out.visible_height = dh;
    }

    const float pr = (out.visible_width > 1.0f) ? (sw / out.visible_width) : sx;
    out.pixel_ratio = (std::isfinite(pr) && pr > 0.01f) ? pr : 1.0f;
}

/**
 * Single authoritative camera Z-scale and sky-input flip formula (replaces
 * duplicated computations in gameplay_notes.cpp).
 */
inline void compute_camera_scale_and_sky_flip(float cam_z,
                                              float visible_h,
                                              bool sky_input_flip,
                                              float& out_z_ref,
                                              float& out_cam_scale,
                                              bool& out_flipped_sky) noexcept {
    const float clamped_vh = std::isfinite(visible_h) && visible_h > 1.0f ? visible_h : 720.0f;
    const float z_ref = 900.0f - std::clamp(clamped_vh - 720.0f, 0.0f, 240.0f) * (100.0f / 240.0f);
    out_z_ref = z_ref;
    if (!std::isfinite(cam_z)) {
        out_cam_scale = 1.0f;
        out_flipped_sky = false;
        return;
    }
    out_cam_scale = (cam_z < 0.0f) ? 2.0f : (cam_z > z_ref ? (cam_z / z_ref) : 1.0f);
    out_flipped_sky = sky_input_flip && (cam_z < 0.0f);
}

/**
 * Double-precision Gauss-Jordan inversion for a column-major 4x4 matrix.
 * Returns false if any entry is non-finite or the matrix is singular / ill-conditioned.
 */
inline bool invert_mat4_col_major(const float m[16], float out_inv[16]) noexcept {
    if (!m || !out_inv) return false;
    double aug[4][8]{};
    for (int row = 0; row < 4; ++row) {
        for (int col = 0; col < 4; ++col) {
            const float v = m[col * 4 + row];
            if (!std::isfinite(v)) return false;
            aug[row][col] = static_cast<double>(v);
            aug[row][4 + col] = (row == col) ? 1.0 : 0.0;
        }
    }
    for (int col = 0; col < 4; ++col) {
        int pivot = col;
        double max_abs = std::fabs(aug[col][col]);
        for (int row = col + 1; row < 4; ++row) {
            const double cand = std::fabs(aug[row][col]);
            if (cand > max_abs) {
                max_abs = cand;
                pivot = row;
            }
        }
        if (!std::isfinite(max_abs) || max_abs < 1e-12) return false;
        if (pivot != col) {
            for (int k = 0; k < 8; ++k) std::swap(aug[col][k], aug[pivot][k]);
        }
        const double inv_piv = 1.0 / aug[col][col];
        for (int k = col; k < 8; ++k) aug[col][k] *= inv_piv;
        for (int row = 0; row < 4; ++row) {
            if (row == col) continue;
            const double factor = aug[row][col];
            if (factor == 0.0) continue;
            for (int k = col; k < 8; ++k) {
                aug[row][k] -= factor * aug[col][k];
            }
        }
    }
    for (int row = 0; row < 4; ++row) {
        for (int col = 0; col < 4; ++col) {
            const double val = aug[row][4 + col];
            if (!std::isfinite(val) || std::fabs(val) > static_cast<double>(std::numeric_limits<float>::max())) {
                return false;
            }
            out_inv[col * 4 + row] = static_cast<float>(val);
        }
    }
    return true;
}

inline bool surface_to_design_with_snapshot(const FrameGeometrySnapshot& snap,
                                            float sx,
                                            float sy,
                                            float& out_dx,
                                            float& out_dy) noexcept {
    if (!std::isfinite(sx) || !std::isfinite(sy) ||
        !(snap.design_height > 1.0f) || !(snap.glview_scale_x > 0.01f) || !(snap.glview_scale_y > 0.01f)) {
        return false;
    }
    out_dx = (sx - snap.viewport_x) / snap.glview_scale_x;
    out_dy = snap.design_height - ((sy - snap.viewport_y) / snap.glview_scale_y);
    return std::isfinite(out_dx) && std::isfinite(out_dy);
}

inline bool design_to_surface_with_snapshot(const FrameGeometrySnapshot& snap,
                                            float dx,
                                            float dy,
                                            float& out_sx,
                                            float& out_sy) noexcept {
    if (!std::isfinite(dx) || !std::isfinite(dy) ||
        !(snap.design_height > 1.0f) || !(snap.glview_scale_x > 0.01f) || !(snap.glview_scale_y > 0.01f)) {
        return false;
    }
    out_sx = snap.viewport_x + dx * snap.glview_scale_x;
    out_sy = snap.viewport_y + (snap.design_height - dy) * snap.glview_scale_y;
    return std::isfinite(out_sx) && std::isfinite(out_sy);
}

inline bool project_world_with_snapshot(const FrameGeometrySnapshot& snap,
                                        float wx,
                                        float wy,
                                        float wz,
                                        float& out_x,
                                        float& out_y,
                                        float& out_ndc_z,
                                        float& out_clip_w,
                                        bool& out_visible) noexcept {
    if (!snap.camera_valid || !std::isfinite(wx) || !std::isfinite(wy) || !std::isfinite(wz) ||
        !(snap.design_width > 0.0f) || !(snap.design_height > 0.0f)) {
        out_visible = false;
        return false;
    }
    const auto& vp = snap.view_proj;
    const float cx = vp[0] * wx + vp[4] * wy + vp[8]  * wz + vp[12];
    const float cy = vp[1] * wx + vp[5] * wy + vp[9]  * wz + vp[13];
    const float cz = vp[2] * wx + vp[6] * wy + vp[10] * wz + vp[14];
    const float cw = vp[3] * wx + vp[7] * wy + vp[11] * wz + vp[15];
    out_clip_w = cw;
    if (!std::isfinite(cw) || cw <= 1e-4f) {
        out_x = 0.0f;
        out_y = 0.0f;
        out_ndc_z = 0.0f;
        out_visible = false;
        return true;
    }
    const float inv_w = 1.0f / cw;
    const float ndc_x = cx * inv_w;
    const float ndc_y = cy * inv_w;
    const float ndc_z = cz * inv_w;
    out_x = (ndc_x + 1.0f) * 0.5f * snap.design_width;
    out_y = (ndc_y + 1.0f) * 0.5f * snap.design_height;
    out_ndc_z = ndc_z;
    out_visible = std::isfinite(out_x) && std::isfinite(out_y) && (ndc_z >= -1.05f && ndc_z <= 1.05f);
    return true;
}

inline bool unproject_screen_with_snapshot(const FrameGeometrySnapshot& snap,
                                           float x,
                                           float y,
                                           float out_origin[3],
                                           float out_dir[3]) noexcept {
    if (!snap.camera_valid || !snap.inv_vp_valid || !out_origin || !out_dir ||
        !std::isfinite(x) || !std::isfinite(y) ||
        !(snap.design_width > 0.0f) || !(snap.design_height > 0.0f)) {
        return false;
    }
    const double ndc_x = 2.0 * static_cast<double>(x) / static_cast<double>(snap.design_width) - 1.0;
    const double ndc_y = 2.0 * static_cast<double>(y) / static_cast<double>(snap.design_height) - 1.0;
    const auto& inv = snap.inv_view_proj;

    auto mul_clip = [&](double ndc_z, double out[4]) noexcept {
        for (int row = 0; row < 4; ++row) {
            out[row] = static_cast<double>(inv[0 * 4 + row]) * ndc_x +
                       static_cast<double>(inv[1 * 4 + row]) * ndc_y +
                       static_cast<double>(inv[2 * 4 + row]) * ndc_z +
                       static_cast<double>(inv[3 * 4 + row]);
        }
    };

    double near_p[4]{};
    double far_p[4]{};
    mul_clip(-1.0, near_p);
    mul_clip(1.0, far_p);
    if (!std::isfinite(near_p[3]) || std::fabs(near_p[3]) < 1e-12) return false;

    double origin[3]{};
    double dir[3]{};
    for (int i = 0; i < 3; ++i) {
        origin[i] = near_p[i] / near_p[3];
        if (!std::isfinite(origin[i]) || std::fabs(origin[i]) > static_cast<double>(std::numeric_limits<float>::max())) {
            return false;
        }
        dir[i] = (std::fabs(far_p[3]) < 1e-12)
                     ? (far_p[i] * std::copysign(1.0, near_p[3]))
                     : (far_p[i] / far_p[3] - origin[i]);
    }
    const double len = std::hypot(dir[0], dir[1], dir[2]);
    if (!std::isfinite(len) || len < 1e-12) return false;
    for (int i = 0; i < 3; ++i) {
        out_origin[i] = static_cast<float>(origin[i]);
        out_dir[i] = static_cast<float>(dir[i] / len);
    }
    return true;
}

} // namespace ark::runtime
