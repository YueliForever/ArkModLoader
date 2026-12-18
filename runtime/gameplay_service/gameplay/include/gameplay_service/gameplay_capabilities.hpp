#pragma once

#include <algorithm>
#include <string_view>

#include "host/capability_graph.hpp"

namespace ark::runtime {

// A second provider may supply the same public tag but cannot make a
// missing binding in the kernel gameplay service callable.
[[nodiscard]] inline bool gameplay_capability_ready(const CapabilitySnapshot* snapshot,
                                                     std::string_view capability) noexcept {
    const auto graph = snapshot ? snapshot->load() : nullptr;
    const auto* module = graph ? graph->find_module("gameplay") : nullptr;
    return module && module->is_active() &&
           std::ranges::find(module->active_capabilities, capability) != module->active_capabilities.end();
}

} // namespace ark::runtime
