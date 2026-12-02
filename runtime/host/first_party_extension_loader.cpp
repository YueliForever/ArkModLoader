#include "host/runtime_host.hpp"

#include <algorithm>
#include <queue>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "ark/core/crash_breadcrumb.hpp"
#include "game/resolved_bindings.hpp"
#include "host/native_extension_lifecycle.hpp"
#include "host/registry_port.hpp"
#include "safety_service/crash_guard.hpp"

namespace ark::runtime {
namespace {

struct ExtensionTopoResult {
    std::vector<core::ModManifest> ordered;
    std::vector<std::pair<core::ModManifest, std::string>> rejected;
};

ExtensionTopoResult resolve_extension_load_order(
    const std::vector<core::ModManifest>& input,
    const ModuleRegistry& registry) {
    ExtensionTopoResult out{};
    std::unordered_map<std::string, size_t> id_to_idx;
    std::vector<core::ModManifest> unique;
    unique.reserve(input.size());

    for (const auto& m : input) {
        if (m.id.empty()) continue;
        if (!id_to_idx.emplace(m.id, unique.size()).second) {
            out.rejected.emplace_back(m, "Duplicate extension id: " + m.id);
            continue;
        }
        unique.push_back(m);
    }

    const size_t n = unique.size();
    std::vector<bool> valid(n, true);
    std::vector<std::string> reject_reason(n);

    // Prune any extension whose declared dependency is neither in the batch nor an active kernel module.
    bool pruned = true;
    while (pruned) {
        pruned = false;
        for (size_t i = 0; i < n; ++i) {
            if (!valid[i]) continue;
            for (const auto& dep : unique[i].dependencies) {
                const auto it = id_to_idx.find(dep.id);
                if (it != id_to_idx.end()) {
                    if (!valid[it->second]) {
                        valid[i] = false;
                        reject_reason[i] = "Dependency unavailable: " + dep.id;
                        pruned = true;
                        break;
                    }
                    if (unique[it->second].version < dep.min_version) {
                        valid[i] = false;
                        reject_reason[i] = "Dependency '" + dep.id + "' version below required " +
                                           dep.min_version.to_string();
                        pruned = true;
                        break;
                    }
                } else if (!registry.is_module_active(dep.id)) {
                    valid[i] = false;
                    reject_reason[i] = "Missing required dependency: " + dep.id;
                    pruned = true;
                    break;
                }
            }
        }
    }

    // Deterministic Kahn topological sort among valid manifests (priority asc -> id lexical).
    std::vector<std::vector<size_t>> adj(n);
    std::vector<size_t> indegree(n, 0);
    for (size_t i = 0; i < n; ++i) {
        if (!valid[i]) continue;
        for (const auto& dep : unique[i].dependencies) {
            const auto it = id_to_idx.find(dep.id);
            if (it != id_to_idx.end() && valid[it->second]) {
                adj[it->second].push_back(i);
                ++indegree[i];
            }
        }
    }

    auto cmp = [&](size_t a, size_t b) {
        if (unique[a].priority != unique[b].priority) {
            return unique[a].priority > unique[b].priority;
        }
        return unique[a].id > unique[b].id;
    };
    std::priority_queue<size_t, std::vector<size_t>, decltype(cmp)> ready(cmp);
    size_t valid_count = 0;
    for (size_t i = 0; i < n; ++i) {
        if (!valid[i]) {
            out.rejected.emplace_back(unique[i], reject_reason[i]);
            continue;
        }
        ++valid_count;
        if (indegree[i] == 0) ready.push(i);
    }

    std::vector<bool> emitted(n, false);
    out.ordered.reserve(valid_count);
    while (!ready.empty()) {
        const size_t cur = ready.top();
        ready.pop();
        emitted[cur] = true;
        out.ordered.push_back(unique[cur]);
        for (const size_t next : adj[cur]) {
            if (--indegree[next] == 0) {
                ready.push(next);
            }
        }
    }

    for (size_t i = 0; i < n; ++i) {
        if (valid[i] && !emitted[i]) {
            out.rejected.emplace_back(unique[i], "Dependency cycle detected involving '" + unique[i].id + "'");
        }
    }
    return out;
}

} // namespace

void RuntimeHost::load_first_party_extensions() {
    if (!loader_ || !open_first_party_extension_cb_ || first_party_extensions_.empty()) {
        return;
    }

    const bool safe_mode = runtime_ctx_.safe_mode || (crash_guard_ && crash_guard_->in_safe_mode());
    std::vector<core::ModManifest> candidates;
    if (safe_mode) {
        std::unordered_set<std::string> seen_ids;
        for (const auto& manifest : first_party_extensions_) {
            if (manifest.id.empty() || !seen_ids.insert(manifest.id).second) continue;
            // Ops extensions (diagnostics & updater) stay active in Safe Mode so users
            // can still export crash logs and pull recovery updates, unless individually quarantined.
            if (manifest.extension_group == "ops") {
                candidates.push_back(manifest);
                continue;
            }
            NativeExtensionPreflightResult pre{};
            pre.state = ModuleActivationState::DegradedSafeMode;
            pre.error = "Skipped in CrashGuard Safe Mode";
            modules_.record_external_capability_node(
                make_native_extension_capability_node(manifest, pre, ModuleActivationState::DegradedSafeMode));
            if (logger_raw_) {
                logger_raw_->log(ARK_LOG_WARN, "RuntimeHost",
                                 "First-party extension '" + manifest.id +
                                     "' skipped before load: Skipped in CrashGuard Safe Mode");
            }
        }
        if (candidates.empty()) {
            return;
        }
    } else {
        candidates = first_party_extensions_;
    }

    auto* registry = modules_.service<IRegistryPort>();
    const uint32_t provided_abi = loader_->host_api().api_version;
    const core::SemVer loader_api_ver = core::ModManifest::current_loader_api_version();

    std::unordered_map<std::string, std::string> unavailable_reasons;
    const auto topo = resolve_extension_load_order(candidates, modules_);
    for (const auto& [bad_manifest, reason] : topo.rejected) {
        unavailable_reasons[bad_manifest.id] = reason;
        NativeExtensionPreflightResult pre{};
        pre.state = ModuleActivationState::DegradedHookFailed;
        pre.error = reason;
        modules_.record_external_capability_node(
            make_native_extension_capability_node(bad_manifest, pre, ModuleActivationState::DegradedHookFailed));
        if (logger_raw_) {
            logger_raw_->log(ARK_LOG_WARN, "RuntimeHost",
                             "First-party extension '" + bad_manifest.id + "' skipped: " + reason);
        }
    }

    struct ScopedActiveExtensionLoad {
        CrashGuard* guard = nullptr;
        explicit ScopedActiveExtensionLoad(CrashGuard* g, std::string_view id) : guard(g) {
            if (guard) guard->set_active_loading_mod(id);
        }
        ~ScopedActiveExtensionLoad() {
            if (guard) guard->clear_active_loading_mod();
        }
    };

    std::unordered_set<std::string> active_ext_ids;
    for (const auto& manifest : topo.ordered) {
        if (crash_guard_ && crash_guard_->is_quarantined(manifest.id)) {
            const auto q = crash_guard_->quarantine_info(manifest.id);
            std::string q_reason = "Quarantined by CrashGuard";
            if (q && !q->reason.empty()) {
                q_reason += ": " + q->reason;
            }
            unavailable_reasons[manifest.id] = q_reason;
            NativeExtensionPreflightResult pre{};
            pre.state = ModuleActivationState::DegradedQuarantined;
            pre.error = q_reason;
            modules_.record_external_capability_node(
                make_native_extension_capability_node(manifest, pre, ModuleActivationState::DegradedQuarantined));
            if (logger_raw_) {
                logger_raw_->log(ARK_LOG_WARN, "RuntimeHost",
                                 "First-party extension '" + manifest.id + "' skipped before load: " + q_reason);
            }
            continue;
        }

        const auto preflight = evaluate_native_extension_preflight(
            manifest, provided_abi, loader_api_ver, &modules_, active_ext_ids, &unavailable_reasons);
        if (!preflight.ok) {
            unavailable_reasons[manifest.id] = preflight.error;
            modules_.record_external_capability_node(
                make_native_extension_capability_node(manifest, preflight, preflight.state));
            if (logger_raw_) {
                logger_raw_->log(ARK_LOG_WARN, "RuntimeHost",
                                 "First-party extension '" + manifest.id + "' degraded before load: " +
                                     preflight.error);
            }
            continue;
        }

        ScopedActiveExtensionLoad active_load(crash_guard_.get(), manifest.id);
        core::CrashBreadcrumb::Scope load_bc(manifest.id, "boot.load_extension");

        LoadedFirstPartyExtension loaded;
        std::string err;
        if (!open_first_party_extension_cb_(manifest, loaded, err)) {
            const std::string fail_reason = err.empty() ? "Failed to open extension library" : err;
            unavailable_reasons[manifest.id] = fail_reason;
            modules_.record_external_capability_node(
                make_native_extension_capability_node(
                    manifest, preflight, ModuleActivationState::DegradedHookFailed, fail_reason));
            if (logger_raw_) {
                logger_raw_->log(ARK_LOG_WARN, "RuntimeHost",
                                 "First-party standalone extension '" + manifest.id + "' not loaded: " + fail_reason);
            }
            continue;
        }
        if (loaded.min_api_version) {
            const uint32_t required = loaded.min_api_version();
            if (!verify_loaded_extension_abi(manifest, required, provided_abi, err)) {
                const std::string fail_reason = err.empty() ? "Incompatible extension ABI" : err;
                unavailable_reasons[manifest.id] = fail_reason;
                modules_.record_external_capability_node(
                    make_native_extension_capability_node(
                        manifest, preflight, ModuleActivationState::DegradedHookFailed, fail_reason));
                if (logger_raw_) {
                    logger_raw_->log(ARK_LOG_WARN, "RuntimeHost", fail_reason);
                }
                if (loaded.close_library) loaded.close_library();
                continue;
            }
        }
        if (!loader_->initialize_first_party_extension(manifest, loaded.init, loaded.shutdown, err)) {
            const std::string fail_reason = err.empty() ? "Extension init failed" : err;
            unavailable_reasons[manifest.id] = fail_reason;
            modules_.record_external_capability_node(
                make_native_extension_capability_node(
                    manifest, preflight, ModuleActivationState::DegradedHookFailed, fail_reason));
            if (logger_raw_) {
                logger_raw_->log(ARK_LOG_WARN, "RuntimeHost",
                                 "First-party standalone extension '" + manifest.id + "' init failed: " + fail_reason);
            }
            if (loaded.close_library) loaded.close_library();
            continue;
        }
        if (loaded.close_library) {
            first_party_extension_closers_.push_back(std::move(loaded.close_library));
        }
        active_ext_ids.insert(manifest.id);
        modules_.record_external_capability_node(
            make_native_extension_capability_node(manifest, preflight, ModuleActivationState::Active));
        if (registry && !manifest.provided_capabilities.empty()) {
            registry->add_host_capabilities(manifest.provided_capabilities);
        }
        if (logger_raw_) {
            logger_raw_->log(ARK_LOG_INFO, "RuntimeHost",
                             "First-party standalone extension '" + manifest.id + "' initialized via C-ABI v" +
                                 std::to_string(provided_abi >> 16) + "." +
                                 std::to_string(provided_abi & 0xffffu));
        }
    }
}

void RuntimeHost::sync_capability_graph_to_host() {
    modules_.rebuild_capability_graph();
    summary_.capability_graph = modules_.capability_graph();
    runtime_ctx_.capability_graph = &modules_.capability_graph();

    const auto& g = summary_.capability_graph;
    for (const auto& m : g.modules) {
        if (!m.is_active()) {
            summary_.set_health(m.module_id, false);
        }
    }
    const bool has_story = g.has_capability("story") || g.has_capability("story_graph_injection");
    summary_.set_health("story", has_story);

    std::vector<std::string> extra_caps;
    const bool verified_layout = runtime_ctx_.bindings && runtime_ctx_.bindings->verified_layout;
    if (summary_.health("iso_inline") && g.is_module_active("isolation") &&
        g.is_module_active("song_select") && verified_layout && g.has_capability("world")) {
        extra_caps.emplace_back("world_play");
        if (!summary_.capability_graph.has_capability("world_play")) {
            summary_.capability_graph.active_capabilities.push_back("world_play");
            std::sort(summary_.capability_graph.active_capabilities.begin(),
                      summary_.capability_graph.active_capabilities.end());
        }
    }

    if (auto* registry = modules_.service<IRegistryPort>()) {
        registry->sync_capability_graph(summary_.capability_graph, extra_caps);
    }
}

void RuntimeHost::unload_first_party_extensions() {
    for (auto it = first_party_extension_closers_.rbegin(); it != first_party_extension_closers_.rend(); ++it) {
        if (*it) (*it)();
    }
    first_party_extension_closers_.clear();
    first_party_extensions_.clear();
    open_first_party_extension_cb_ = {};
}

} // namespace ark::runtime
