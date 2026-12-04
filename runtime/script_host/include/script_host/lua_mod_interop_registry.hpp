#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace ark::core {
class ModBus;
} // namespace ark::core

namespace ark::runtime {

/**
 * Tracks mod-owned `ark.dispatch` registrations for automatic teardown on mod unload or VM reset.
 */
class LuaModInteropRegistry {
public:
    void track_dispatch(std::string owner, uint64_t handle) {
        dispatch_registrations_.push_back({std::move(owner), handle});
    }

    void prune_mod(core::ModBus* mod_bus, std::string_view mod_id);
    void clear_all(core::ModBus* mod_bus);

private:
    struct DispatchRegistration {
        std::string owner;
        uint64_t handle;
    };
    std::vector<DispatchRegistration> dispatch_registrations_;
};

} // namespace ark::runtime
