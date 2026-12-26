#pragma once

#include <cstdint>

namespace ark::bindings {

bool arctap_hit_check_entry(void* model, float* touch, float* target, int32_t is_arctap, float pad);

using CameraProjectDispatchFn = void (*)(void* camera, const float* world, float* out_screen) noexcept;

/**
 * Registers or clears the callback invoked by `camera_project_hook_entry`.
 * Stored inside `ark_arcaea_bindings` so standalone targets linking bindings
 * without `input_pipeline` have no unresolved external symbol dependencies.
 */
void set_camera_project_dispatcher(CameraProjectDispatchFn fn) noexcept;
[[nodiscard]] CameraProjectDispatchFn camera_project_dispatcher() noexcept;

/**
 * Invokes `CameraController::project(const Vec3&)` or `cocos2d::Camera::project(const Vec3&)`,
 * which returns `cocos2d::Vec2` via ARM64 indirect return register `x8`.
 */
void call_camera_project_x8(uintptr_t fn_addr,
                            const void* camera_or_ctrl,
                            const float world[3],
                            float out_screen[2]) noexcept;

/**
 * ARM64 `x8` indirect-return detour entry for `cocos2d::Camera::project`.
 * Forwards `(camera, world, out_screen_x8)` to the registered camera-project dispatcher.
 */
void camera_project_hook_entry(void* camera, const float* world) noexcept;

} // namespace ark::bindings
