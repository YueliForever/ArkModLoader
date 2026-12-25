#pragma once

#include <cstddef>
#include <cstdint>

#include "ark_api.h"

namespace ark::core {

enum class VCallSignature : uint8_t {
    Void_This,
    Void_This_Float,
    Bool_This,
    Ptr_This,
    Void_This_Ptr,
    Int_This_Ptr,
    Void_This_Ptr_Int,
    Void_This_Float_Float,
    Int_This,
    Float_This,
    Void_This_Bool,
    Void_This_Bool_Bool,
    Void_This_Int,
    Uint8_This,
    Void_This_Uint8,
    Arm64Registers,
};

inline constexpr size_t kVCallSlotCount = 256;

// One static entry per slot and signature. ARM64 forwards through one shared
// register trampoline; native host tests use matching C++ function types.
void* vcall_thunk(size_t slot, VCallSignature signature) noexcept;
void* destructor_thunk(size_t slot) noexcept;

} // namespace ark::core
