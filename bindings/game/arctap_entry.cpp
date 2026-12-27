#include "game/arctap_entry.hpp"

#include <atomic>

extern "C" bool ark_dispatch_arctap_hit_check(void*, float*, float*, int32_t, float, const void*, uintptr_t, const void*);

namespace ark::bindings {

namespace {

std::atomic<CameraProjectDispatchFn>& camera_project_dispatch_slot() noexcept {
    static std::atomic<CameraProjectDispatchFn> slot{nullptr};
    return slot;
}

} // namespace

void set_camera_project_dispatcher(CameraProjectDispatchFn fn) noexcept {
    camera_project_dispatch_slot().store(fn, std::memory_order_release);
}

CameraProjectDispatchFn camera_project_dispatcher() noexcept {
    return camera_project_dispatch_slot().load(std::memory_order_acquire);
}

} // namespace ark::bindings

extern "C" void ark_camera_project_trampoline_dispatch(void* camera,
                                                       const float* world,
                                                       float* out_screen) noexcept {
    if (auto fn = ark::bindings::camera_project_dispatcher()) {
        fn(camera, world, out_screen);
    } else if (out_screen) {
        out_screen[0] = 0.0f;
        out_screen[1] = 0.0f;
    }
}

namespace ark::bindings {

#if defined(__ANDROID__) && defined(__aarch64__)
__attribute__((naked)) bool arctap_hit_check_entry(void*, float*, float*, int32_t, float) {
    // 7.3.1 + 7.3.1c touch_start keep the child in x28 and its parent in x27.
    asm volatile("hint #34\nmov x4, x28\nmov x5, x30\nmov x6, x27\nb ark_dispatch_arctap_hit_check");
}
#elif defined(__APPLE__) && defined(__aarch64__)
__attribute__((naked)) bool arctap_hit_check_entry(void*, float*, float*, int32_t, float) {
    // iOS 7.3.1: x28 is the iterator, not the child. Preserve the original BL return address.
    asm volatile("hint #34\nmov x4, x20\nmov x5, x30\nmov x6, x26\nb _ark_dispatch_arctap_hit_check");
}
#else
bool arctap_hit_check_entry(void* model, float* touch, float* target, int32_t is_arctap, float pad) {
    return ark_dispatch_arctap_hit_check(model, touch, target, is_arctap, pad, nullptr, 0, nullptr);
}
#endif

#if defined(__aarch64__)
namespace {
__attribute__((naked, noinline)) void call_project_x8_trampoline(
    const void* /*camera_or_ctrl*/,
    const float* /*world*/,
    float* /*out_screen*/,
    uintptr_t /*target*/) noexcept {
    asm volatile(
        "mov x8, x2\n"
        "br x3\n");
}
} // namespace

void call_camera_project_x8(uintptr_t fn_addr,
                            const void* camera_or_ctrl,
                            const float world[3],
                            float out_screen[2]) noexcept {
    if (!out_screen) return;
    out_screen[0] = 0.0f;
    out_screen[1] = 0.0f;
    if (!fn_addr || !camera_or_ctrl || !world) return;
    call_project_x8_trampoline(camera_or_ctrl, world, out_screen, fn_addr);
}

#if defined(__APPLE__) && defined(__MACH__)
#define ARK_CSYM_PREFIXED(name) "_" #name
#else
#define ARK_CSYM_PREFIXED(name) #name
#endif

__attribute__((naked)) void camera_project_hook_entry(void*, const float*) noexcept {
    asm volatile(
        "hint #34\n"
        "mov x2, x8\n"
        "b " ARK_CSYM_PREFIXED(ark_camera_project_trampoline_dispatch) "\n");
}
#undef ARK_CSYM_PREFIXED
#else
void call_camera_project_x8(uintptr_t fn_addr,
                            const void* camera_or_ctrl,
                            const float world[3],
                            float out_screen[2]) noexcept {
    if (!out_screen) return;
    out_screen[0] = 0.0f;
    out_screen[1] = 0.0f;
    if (!fn_addr || !camera_or_ctrl || !world) return;
    using HostProjectFn = void (*)(const void*, const float*, float*);
    reinterpret_cast<HostProjectFn>(fn_addr)(camera_or_ctrl, world, out_screen);
}

void camera_project_hook_entry(void* camera, const float* world) noexcept {
    float dummy[2]{};
    ark_camera_project_trampoline_dispatch(camera, world, dummy);
}
#endif

} // namespace ark::bindings
