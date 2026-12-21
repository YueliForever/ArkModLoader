#pragma once

#include "host/capability_graph.hpp"

namespace ark::runtime {

// Shared prerequisites of StandaloneWorldExtension::start_attempt. Offline
// status, chart constraints and attempt ownership are checked on each request.
[[nodiscard]] inline CapabilityStatus evaluate_world_play(const CapabilityGraph& graph,
                                                           bool isolation_inline,
                                                           bool verified_layout) {
    CapabilityStatus result;
    result.capability = "world_play";
    result.owner_module_id = "song_select";
    result.supported = verified_layout;
    if (!verified_layout) result.missing_prerequisites.emplace_back("verified_layout");
    if (!isolation_inline) result.missing_prerequisites.emplace_back("iso_inline");
    for (const auto module : {"isolation", "song_select", "gameplay", "catalog", "storage", "c_abi_bridge", "registry"}) {
        const auto* provider = graph.find_module(module);
        if (!provider || provider->user_mod || provider->state == ModuleActivationState::DegradedMissingBindings) {
            result.supported = false;
        }
        if (!provider || provider->user_mod || !provider->is_active()) result.missing_prerequisites.emplace_back(module);
    }
    // Only this first-party extension owns start_attempt. Neither a public
    // "world" tag nor a user module with the same ID can supply that operation.
    const auto* world = graph.find_module("ark.world");
    if (!world || world->user_mod || !world->first_party_instance_id || !world->is_active() ||
        std::ranges::find(world->active_capabilities, "world") == world->active_capabilities.end()) {
        result.missing_prerequisites.emplace_back("world");
    }
    result.active = result.supported && result.missing_prerequisites.empty();
    if (!result.active) result.reason = "Missing world playback prerequisite: " + result.missing_prerequisites.front();
    return result;
}

} // namespace ark::runtime
