#pragma once

#include "ark/core/binding_profile.hpp"

namespace ark::bindings {

// Process-lifetime Arcaea embedded BindingProfile provider compiled into
// `ark_arcaea_bindings` from `bindings/profiles/*.profile.json`.
//
// Injected into `ark::core::BindingProfileLoader` (which lives in policy-free `ark_fabric`)
// so adding or updating game profiles never triggers recompilation of `ark_fabric` or `ark_loader`.
[[nodiscard]] const core::IProfileSource& arcaea_embedded_profile_source();

} // namespace ark::bindings
