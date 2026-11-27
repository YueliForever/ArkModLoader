#pragma once

#include <cstdint>

namespace ark::bindings {

bool arctap_hit_check_entry(void* model, float* touch, float* target, int32_t is_arctap, float pad);

} // namespace ark::bindings
