#include "game/arctap_entry.hpp"

extern "C" bool ark_dispatch_arctap_hit_check(void*, float*, float*, int32_t, float, const void*, uintptr_t);

namespace ark::bindings {

#if defined(__ANDROID__) && defined(__aarch64__)
__attribute__((naked)) bool arctap_hit_check_entry(void*, float*, float*, int32_t, float) {
    asm volatile("hint #34\nmov x4, x28\nmov x5, x30\nb ark_dispatch_arctap_hit_check");
}
#else
bool arctap_hit_check_entry(void* model, float* touch, float* target, int32_t is_arctap, float pad) {
    return ark_dispatch_arctap_hit_check(model, touch, target, is_arctap, pad, nullptr, 0);
}
#endif

} // namespace ark::bindings
