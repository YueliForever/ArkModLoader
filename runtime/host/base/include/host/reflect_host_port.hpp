#pragma once

#include <cstddef>
#include <memory>
#include <string>
#include <string_view>

#include "ark/core/binding_profile.hpp"
#include "ark/core/shadow_vtable_manager.hpp"

namespace ark::core {
class RttiResolver;
} // namespace ark::core

namespace ark::runtime {

/**
 * Narrow Pure-Virtual Host Port for Whitelist-Driven Controlled Engine Reflection (`ark.reflect`).
 *
 * Keeps `ark_lua_projection` decoupled from `RuntimeHost` / `ArkLoader` singletons while
 * exposing generation-verified profile metadata, RTTI identification, thread checks, and
 * `ShadowVTableManager` lifecycle tracking for both production and unit-test hosts.
 */
class IReflectHostPort {
public:
    static constexpr std::string_view kPortName = "IReflectHostPort";

    virtual ~IReflectHostPort() = default;

    [[nodiscard]] virtual std::shared_ptr<const core::BindingProfile> binding_profile() const = 0;
    [[nodiscard]] virtual const core::RttiResolver* rtti_resolver() const = 0;
    [[nodiscard]] virtual core::ShadowVTableManager* shadow_vtables() const = 0;
    [[nodiscard]] virtual bool is_main_thread() const = 0;
    [[nodiscard]] virtual bool is_safe_mode() const = 0;
    [[nodiscard]] virtual bool supports_native_game_abi() const = 0;
    [[nodiscard]] virtual std::string identify_rtti_class(const void* obj) const = 0;

    virtual bool track_object_lifetime(void* obj,
                                       std::string_view expected_rtti,
                                       void*** out_orig_vtable,
                                       size_t* out_vtable_slots) = 0;
    virtual void track_existing_class_objects() = 0;
    virtual bool track_hooks(core::ShadowVTableManager& shadow) = 0;
};

} // namespace ark::runtime
