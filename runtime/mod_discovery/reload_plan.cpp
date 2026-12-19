#include "mod_discovery/reload_plan.hpp"

#include <algorithm>
#include <unordered_set>

namespace ark::runtime::hot_reload_detail {

RunningMods snapshot_running(const std::vector<std::string>& mounted, const ManifestMap& known,
                             const ManifestMap& active_native) {
    RunningMods running;
    running.order = mounted;
    for (const auto& id : mounted) {
        // A disabled or withdrawn native image can remain resident. Only
        // mounted activations can provide a dependency to a new script.
        if (auto native = active_native.find(id); native != active_native.end()) {
            const auto& m = native->second;
            running.instances.emplace(id, RunningMod{m.version, m.dependencies, m.incompatibilities, true});
        } else if (auto it = known.find(id); it != known.end()) {
            const auto& m = it->second;
            running.instances.emplace(id, RunningMod{m.version, m.dependencies, m.incompatibilities, false});
        }
    }
    return running;
}

namespace {

ReloadPlan affected_mods(const std::vector<std::string>& targets, const RunningMods& running, const ReloadCandidates* next) {
    std::unordered_map<std::string, std::vector<std::string>> dependents;
    auto add = [&](const std::string& id, const auto& dependencies, const auto& conflicts) {
        for (const auto& dep : dependencies) dependents[dep.id].push_back(id);
        if (!next) return;
        // Only the declaring mod needs reconsideration. A conflicting provider
        // must not be silently upgraded just because its consumer was edited.
        for (const auto& conflict : conflicts) {
            const auto live = running.instances.find(conflict.id);
            const auto disk = next->disk.find(conflict.id);
            if ((live != running.instances.end() && conflict.matches_version(live->second.version)) ||
                (disk != next->disk.end() && !next->unavailable.contains(conflict.id) &&
                 conflict.matches_version(disk->second.version))) {
                dependents[conflict.id].push_back(id);
            }
        }
    };
    for (const auto& [id, m] : running.instances) add(id, m.dependencies, m.conflicts);
    if (next) {
        for (const auto& [id, m] : next->disk) {
            if (m.is_native_entry() || next->unavailable.contains(id)) continue;
            add(id, m.dependencies, m.incompatibilities);
        }
    }

    ReloadPlan plan;
    plan.affected.insert(targets.begin(), targets.end());
    auto queue = targets;
    for (size_t i = 0; i < queue.size(); ++i) {
        auto it = dependents.find(queue[i]);
        if (it == dependents.end()) continue;
        for (const auto& id : it->second) {
            if (plan.affected.insert(id).second) queue.push_back(id);
        }
    }
    for (const auto& id : running.order) {
        if (!plan.affected.contains(id)) {
            plan.keep.push_back(id);
        } else {
            // Forced retirement must also revoke native dependents. plan_reload
            // rejects native replacement before any scheduled stop is applied.
            plan.stop.push_back(id);
        }
    }
    std::ranges::reverse(plan.stop);
    return plan;
}

} // namespace

std::vector<std::string> plan_stop_all(const std::vector<std::string>& mounted) {
    return {mounted.rbegin(), mounted.rend()};
}

ReloadPlan plan_retirement(const std::vector<std::string>& targets, const RunningMods& running) {
    return affected_mods(targets, running, nullptr);
}

ReloadPlan plan_reload(const std::vector<std::string>& targets, const RunningMods& running, const ReloadCandidates& next) {
    auto plan = affected_mods(targets, running, &next);
    std::vector<core::ModManifest> candidates;
    std::unordered_set<std::string> ids;
    for (const auto& id : plan.affected) {
        auto live = running.instances.find(id);
        auto disk = next.disk.find(id);
        if (!next.full && ((live != running.instances.end() && live->second.native) ||
            (disk != next.disk.end() && disk->second.is_native_entry()))) {
            plan.requires_restart = true;
        }
        if (disk != next.disk.end() && !next.unavailable.contains(id)) {
            candidates.push_back(disk->second);
            ids.insert(id);
        }
    }

    auto provided = next.host;
    for (const auto& p : provided) ids.insert(p.id);
    for (const auto& [id, live] : running.instances) {
        if (!plan.affected.contains(id) && ids.insert(id).second) {
            provided.push_back({id, live.version, true, {}});
        }
    }
    for (const auto& [id, m] : next.disk) {
        if (!ids.insert(id).second) continue;
        auto reason = next.unavailable.find(id);
        provided.push_back({id, m.version, false,
                            reason == next.unavailable.end() ? "Not active" : reason->second});
    }
    plan.activation = core::ModResolver::resolve_partial(
        candidates, provided, next.loader_api, core::ModManifest::current_c_abi_version(), next.official);
    for (const auto& mod : plan.activation.ordered_mods) {
        if (next.high_risk_edits.contains(mod.id) && mod.requires_offline_sandbox(next.official, true)) {
            plan.activation.offline_sandbox_required = true;
            break;
        }
    }
    // Reject the replacement if *any* live member would become unsatisfied.
    // Explicit disable and deletion are retirement commands, not replacement.
    for (const auto& rejected : plan.activation.rejected_mods) {
        if (running.instances.contains(rejected.id)) {
            plan.error = rejected.id + ": " + rejected.reason;
            break;
        }
    }
    return plan;
}

} // namespace ark::runtime::hot_reload_detail
