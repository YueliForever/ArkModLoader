#pragma once

#include <cstdint>

namespace ark::runtime {

using ArkNodeHandle = uint64_t;
inline constexpr ArkNodeHandle kInvalidNodeHandle = 0;

} // namespace ark::runtime
