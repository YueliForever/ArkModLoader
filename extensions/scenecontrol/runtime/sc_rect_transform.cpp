#include "sc_rect_transform.hpp"

#include <algorithm>
#include <cmath>

namespace ark_scenecontrol_ext {

namespace {

inline float safe_finite(float v, float fallback) noexcept {
    return std::isfinite(v) ? v : fallback;
}

inline float positive_or(float v, float fallback) noexcept {
    return (std::isfinite(v) && v > 0.0f) ? v : fallback;
}

} // namespace

float background_perspective_scale(const ScViewportMetrics& vp, float depth, float fov_offset) noexcept {
    // Unity BackgroundCanvas is screen-space camera. Its plane spans the
    // viewport height at z=0. Project the authored local depth before moving
    // the child to the orthographic UI camera.
    const float width = positive_or(vp.design_width, 1280.0f);
    const float height = positive_or(vp.design_height, 720.0f);
    const float aspect = std::clamp((16.0f * height / width - 9.0f) / 3.0f, 0.0f, 1.0f);
    const float fov = std::clamp(50.0f + 15.0f * aspect + safe_finite(fov_offset, 0.0f), 1.0f, 179.0f);
    const float distance = 0.5f * height / std::tan(fov * 0.00872664626f);
    const float z = distance + safe_finite(depth, 0.0f) * compute_canvas_scale(vp);
    return z > 0.001f ? distance / z : 0.0f;
}

float compute_hud_scale(const ScViewportMetrics& vp) noexcept {
    // Gameplay.unity: HUD inherits Overlay's 1280 x 720 CanvasScaler (match = 0.5).
    const float x = positive_or(vp.design_width, 1280.0f) / 1280.0f;
    const float y = positive_or(vp.design_height, 720.0f) / 720.0f;
    return std::sqrt(x * y);
}

float compute_canvas_scale(const ScViewportMetrics& vp) noexcept {
    const float dw = positive_or(vp.design_width, 1280.0f);
    const float dh = positive_or(vp.design_height, 720.0f);
    const float rw = positive_or(vp.reference_width, 2048.0f);
    const float rh = positive_or(vp.reference_height, 1536.0f);
    const float match = std::clamp(safe_finite(vp.match_width_or_height, 0.0f), 0.0f, 1.0f);

    const float log_w = std::log2(dw / rw);
    const float log_h = std::log2(dh / rh);
    return std::pow(2.0f, log_w * (1.0f - match) + log_h * match);
}

void resolve_root_canvas_rect(const ScViewportMetrics& vp,
                              bool use_safe_area,
                              ScResolvedRect& out_root) noexcept {
    const float dw = positive_or(vp.design_width, 1280.0f);
    const float dh = positive_or(vp.design_height, 720.0f);
    const float sl = use_safe_area ? std::clamp(safe_finite(vp.safe_left, 0.0f), 0.0f, dw * 0.45f) : 0.0f;
    const float sr = use_safe_area ? std::clamp(safe_finite(vp.safe_right, 0.0f), 0.0f, dw * 0.45f) : 0.0f;
    const float sb = use_safe_area ? std::clamp(safe_finite(vp.safe_bottom, 0.0f), 0.0f, dh * 0.45f) : 0.0f;
    const float st = use_safe_area ? std::clamp(safe_finite(vp.safe_top, 0.0f), 0.0f, dh * 0.45f) : 0.0f;

    out_root = ScResolvedRect{};
    out_root.origin_x = sl;
    out_root.origin_y = sb;
    out_root.width = std::max(1.0f, dw - sl - sr);
    out_root.height = std::max(1.0f, dh - sb - st);
    out_root.pos_x = out_root.origin_x + out_root.width * 0.5f;
    out_root.pos_y = out_root.origin_y + out_root.height * 0.5f;
    out_root.pos_z = 0.0f;
    out_root.anchor_x = 0.5f;
    out_root.anchor_y = 0.5f;
    out_root.world_left = out_root.origin_x;
    out_root.world_bottom = out_root.origin_y;
    out_root.world_right = out_root.origin_x + out_root.width;
    out_root.world_top = out_root.origin_y + out_root.height;
    out_root.canvas_scale = compute_canvas_scale(vp);
}

void resolve_rect_transform(const ScResolvedRect& parent_rect,
                            const ScViewportMetrics& vp,
                            const ScRectTransformInput& input,
                            ScResolvedRect& out) noexcept {
    const float cscale = positive_or(parent_rect.canvas_scale > 0.0f
                                         ? parent_rect.canvas_scale
                                         : compute_canvas_scale(vp),
                                     1.0f);
    const float amin_x = safe_finite(input.anchor_min_x, 0.5f);
    const float amin_y = safe_finite(input.anchor_min_y, 0.5f);
    const float amax_x = safe_finite(input.anchor_max_x, 0.5f);
    const float amax_y = safe_finite(input.anchor_max_y, 0.5f);
    const float piv_x = safe_finite(input.pivot_x, 0.5f);
    const float piv_y = safe_finite(input.pivot_y, 0.5f);

    const float pw = std::max(0.0f, safe_finite(parent_rect.width, 0.0f));
    const float ph = std::max(0.0f, safe_finite(parent_rect.height, 0.0f));

    const float anchor_min_px = pw * amin_x;
    const float anchor_min_py = ph * amin_y;
    const float anchor_max_px = pw * amax_x;
    const float anchor_max_py = ph * amax_y;
    const float anchor_span_w = anchor_max_px - anchor_min_px;
    const float anchor_span_h = anchor_max_py - anchor_min_py;

    const float req_w = safe_finite(input.rect_w, 0.0f) * cscale;
    const float req_h = safe_finite(input.rect_h, 0.0f) * cscale;
    const float resolved_w = input.use_size_delta ? std::max(0.0f, anchor_span_w + req_w)
                                                  : std::max(0.0f, req_w);
    const float resolved_h = input.use_size_delta ? std::max(0.0f, anchor_span_h + req_h)
                                                  : std::max(0.0f, req_h);

    const float anchor_ref_x = anchor_min_px + anchor_span_w * piv_x;
    const float anchor_ref_y = anchor_min_py + anchor_span_h * piv_y;

    const float local_x = anchor_ref_x + safe_finite(input.anchored_x, 0.0f) * cscale;
    const float local_y = anchor_ref_y + safe_finite(input.anchored_y, 0.0f) * cscale;
    const float local_z = safe_finite(input.anchored_z, 0.0f) * cscale;

    const float world_pivot_x = parent_rect.origin_x + local_x;
    const float world_pivot_y = parent_rect.origin_y + local_y;

    const float sx = safe_finite(input.scale_x, 1.0f);
    const float sy = safe_finite(input.scale_y, 1.0f);
    const float sz = safe_finite(input.scale_z, 1.0f);

    out.pos_x = local_x;
    out.pos_y = local_y;
    out.pos_z = local_z;
    out.width = resolved_w;
    out.height = resolved_h;
    out.anchor_x = piv_x;
    out.anchor_y = piv_y;
    out.scale_x = sx;
    out.scale_y = sy;
    out.scale_z = sz;
    out.origin_x = world_pivot_x - resolved_w * piv_x;
    out.origin_y = world_pivot_y - resolved_h * piv_y;

    const float scaled_w = resolved_w * std::fabs(sx);
    const float scaled_h = resolved_h * std::fabs(sy);
    out.world_left = world_pivot_x - scaled_w * piv_x;
    out.world_bottom = world_pivot_y - scaled_h * piv_y;
    out.world_right = out.world_left + scaled_w;
    out.world_top = out.world_bottom + scaled_h;
    out.canvas_scale = cscale;
}

void resolve_screen_rect_transform(const ScViewportMetrics& vp,
                                   const ScRectTransformInput& input,
                                   ScResolvedRect& out) noexcept {
    ScResolvedRect root{};
    resolve_root_canvas_rect(vp, input.use_safe_area, root);
    resolve_rect_transform(root, vp, input, out);
    // Top-level screen node coordinates in Cocos are expressed in design space (including safe-area origin).
    out.pos_x += root.origin_x;
    out.pos_y += root.origin_y;
}

void resolve_jacket_anchor_rect(const ArkScreenRect2D& jacket_rect,
                                const ScViewportMetrics& vp,
                                const ScRectTransformInput& input,
                                ScResolvedRect& out) noexcept {
    ScResolvedRect parent{};
    parent.origin_x = safe_finite(jacket_rect.x, 0.0f);
    parent.origin_y = safe_finite(jacket_rect.y, 0.0f);
    parent.width = std::max(0.0f, safe_finite(jacket_rect.width, 0.0f));
    parent.height = std::max(0.0f, safe_finite(jacket_rect.height, 0.0f));
    parent.world_left = parent.origin_x;
    parent.world_bottom = parent.origin_y;
    parent.world_right = parent.origin_x + parent.width;
    parent.world_top = parent.origin_y + parent.height;
    parent.canvas_scale = compute_canvas_scale(vp);
    resolve_rect_transform(parent, vp, input, out);
}

void resolve_camera_canvas_rect(const ArkCameraPlane& plane,
                                const ScViewportMetrics& vp,
                                const ScRectTransformInput& input,
                                ScResolvedRect& out) noexcept {
    ScResolvedRect plane_parent{};
    const float plane_w = std::max(1.0f, safe_finite(plane.half_width, 640.0f) * 2.0f);
    const float plane_h = std::max(1.0f, safe_finite(plane.half_height, 360.0f) * 2.0f);
    const float upp = positive_or(plane.units_per_point, 1.0f);
    plane_parent.origin_x = -plane_w * 0.5f;
    plane_parent.origin_y = -plane_h * 0.5f;
    plane_parent.width = plane_w;
    plane_parent.height = plane_h;
    plane_parent.canvas_scale = compute_canvas_scale(vp) * upp;
    resolve_rect_transform(plane_parent, vp, input, out);
    // Express coordinates centered at the camera plane origin (0, 0).
    out.pos_x += plane_parent.origin_x;
    out.pos_y += plane_parent.origin_y;
}

void resolve_world_space_transform(float tx, float ty, float tz,
                                   float rx, float ry, float rz,
                                   float sx, float sy, float sz,
                                   ScWorldTransformResult& out, bool world_canvas_axes) noexcept {
    // Unity to Cocos reflects X. Gameplay.unity additionally applies (-1,1,-1)
    // above WorldCanvas, so that subtree reflects Z instead. Conjugate each
    // local rotation by the same basis. Cocos uses clockwise Euler Z.
    const float sign = world_canvas_axes ? -1.0f : 1.0f;
    out.pos_x = -sign * safe_finite(tx, 0.0f) * 100.0f;
    out.pos_y = safe_finite(ty, 0.0f) * 100.0f;
    out.pos_z = sign * safe_finite(tz, 0.0f) * 100.0f;
    out.rot_x = sign * safe_finite(rx, 0.0f);
    out.rot_y = -safe_finite(ry, 0.0f);
    out.rot_z = sign * safe_finite(rz, 0.0f);
    out.scale_x = safe_finite(sx, 1.0f);
    out.scale_y = safe_finite(sy, 1.0f);
    out.scale_z = safe_finite(sz, 1.0f);
}

} // namespace ark_scenecontrol_ext
