#include "host/module_registry.hpp"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <optional>
#include <queue>
#include <unordered_set>

#include "ark/core/binding_profile.hpp"
#include "ark/core/rtti_resolver.hpp"
#include "ark/core/signature_resolver.hpp"
#include "ark/core/trace_marker.hpp"

namespace ark::runtime {

namespace {

std::string format_missing_preview(const std::vector<std::string>& items) {
    std::string out;
    const size_t show = std::min<size_t>(items.size(), 4u);
    for (size_t i = 0; i < show; ++i) {
        if (i > 0) out += ", ";
        out += items[i];
    }
    if (items.size() > show) {
        out += " (+" + std::to_string(items.size() - show) + " more)";
    }
    return out;
}

bool check_single_binding_key(std::string_view key,
                              const core::BindingProfile* profile,
                              const std::optional<core::SignatureResolver>& sig,
                              bool has_rtti,
                              const core::IRttiFacet* rtti_facet) {
    if (key.starts_with("symbol:")) {
        const std::string_view sym_name = key.substr(7);
        const auto* sym = profile ? profile->find_symbol(sym_name) : nullptr;
        if (sym && !sym->disabled && sym->rva != 0) {
            if (sig.has_value()) {
                const core::VerifiedEntry ve{sym_name, sym->rva, sym->expected_bytes};
                return sig->verify_entry(ve).has_value();
            }
            return true;
        }
        return false;
    }
    if (key.starts_with("code_patch:")) {
        const std::string_view patch_name = key.substr(11);
        const auto* patch = profile ? profile->find_code_patch(patch_name) : nullptr;
        if (!patch || patch->disabled || patch->sites.empty()) {
            return false;
        }
        for (const auto& site : patch->sites) {
            const auto* sym = profile->find_symbol(site.symbol);
            if (!sym || sym->disabled || sym->rva == 0 || (site.word_offset % 4u) != 0u) {
                return false;
            }
            if (site.word_offset + 4u <= sym->expected_bytes.size()) {
                uint32_t expected_le = 0;
                std::memcpy(&expected_le, sym->expected_bytes.data() + site.word_offset, sizeof(expected_le));
                if (expected_le != site.expected_word) {
                    return false;
                }
            }
            if (sig.has_value()) {
                const core::VerifiedEntry ve{site.symbol, sym->rva, sym->expected_bytes};
                if (!sig->verify_entry(ve).has_value()) {
                    return false;
                }
            }
        }
        return true;
    }
    if (key.starts_with("rtti:")) {
        const std::string_view cls_name = key.substr(5);
        if (has_rtti && rtti_facet) {
            const auto& rtti = rtti_facet->rtti_resolver();
            if (rtti.find_class(cls_name) != nullptr) {
                return true;
            }
            if (profile) {
                const std::string_view alias = profile->rtti_name(cls_name, {});
                return !alias.empty() && rtti.find_class(alias) != nullptr;
            }
        }
        return false;
    }
    if (key.starts_with("vtable_slot:")) {
        return profile && profile->vtable_slots.contains(std::string(key.substr(12)));
    }
    if (key.starts_with("struct_offset:")) {
        return profile && profile->struct_offsets.contains(std::string(key.substr(14)));
    }
    if (key.starts_with("data_rva:")) {
        return profile && profile->data_rvas.contains(std::string(key.substr(9)));
    }
    return false;
}

} // namespace

ModuleRegistry::~ModuleRegistry() {
    clear();
}

bool ModuleRegistry::register_module(std::unique_ptr<IRuntimeModule> module, std::string* out_error) {
    if (started_) {
        if (out_error) *out_error = "cannot register module after ModuleRegistry::start()";
        return false;
    }
    if (!module) {
        if (out_error) *out_error = "module pointer is null";
        return false;
    }
    const std::string_view mod_id = module->id();
    if (mod_id.empty()) {
        if (out_error) *out_error = "module id must not be empty";
        return false;
    }
    const std::string id_str(mod_id);
    if (index_by_id_.contains(id_str)) {
        if (out_error) *out_error = "duplicate module id: " + id_str;
        return false;
    }
    const size_t idx = modules_.size();
    index_by_id_.emplace(id_str, idx);
    Entry e{};
    e.id = id_str;
    e.module = std::move(module);
    modules_.push_back(std::move(e));
    return true;
}

bool ModuleRegistry::resolve_indices(std::vector<size_t>& out_indices, std::string* out_error) const {
    out_indices.clear();
    const size_t n = modules_.size();
    if (n == 0) return true;

    std::vector<std::vector<size_t>> dependents(n);
    std::vector<size_t> indegree(n, 0);

    // Assembly may omit a provider or supply a replacement. Resolve ownership
    // from the actual manifests, independent of static library linkage.
    std::unordered_map<std::string_view, size_t> providers;
    for (size_t i = 0; i < n; ++i) {
        const auto* manifest = modules_[i].module->manifest();
        if (!manifest) continue;
        for (const auto port : manifest->provides_ports) {
            const auto [it, inserted] = providers.emplace(port, i);
            if (!inserted) {
                if (out_error) {
                    *out_error = "duplicate provider of port '" + std::string(port) + "': " +
                                 modules_[it->second].id + ", " + modules_[i].id;
                }
                return false;
            }
        }
    }

    for (size_t i = 0; i < n; ++i) {
        const auto& module = *modules_[i].module;
        const auto* manifest = module.manifest();
        std::unordered_set<size_t> predecessors;
        for (const auto dep_id : module.depends_on()) {
            const auto it = index_by_id_.find(std::string(dep_id));
            if (it == index_by_id_.end()) {
                // Manifest order_depends only constrains present modules. A
                // custom module's explicit depends_on() retains its hard contract.
                if (manifest) continue;
                if (out_error) {
                    *out_error = "module '" + modules_[i].id +
                                 "' depends on missing module '" + std::string(dep_id) + "'";
                }
                return false;
            }
            predecessors.insert(it->second);
        }
        if (manifest) {
            // Both types bind before on_init. Only requires_ports is checked
            // for presence at that boundary, including host-supplied services.
            for (const auto ports : {manifest->requires_ports, manifest->optional_ports}) {
                for (const auto port : ports) {
                    if (const auto it = providers.find(port); it != providers.end()) {
                        predecessors.insert(it->second);
                    }
                }
            }
        }
        for (const auto dep_idx : predecessors) {
            if (dep_idx == i) {
                if (out_error) *out_error = "module '" + modules_[i].id + "' cannot depend on itself";
                return false;
            }
            if (manifest && modules_[dep_idx].module->boot_phase() > module.boot_phase()) {
                if (out_error) {
                    *out_error = "boot_phase inversion: " + modules_[i].id + " after " + modules_[dep_idx].id;
                }
                return false;
            }
            dependents[dep_idx].push_back(i);
            ++indegree[i];
        }
    }

    // Min-heap by registration index gives a 100% deterministic topological ordering
    // that respects original registration priority among independent modules.
    std::priority_queue<size_t, std::vector<size_t>, std::greater<size_t>> ready;
    for (size_t i = 0; i < n; ++i) {
        if (indegree[i] == 0) ready.push(i);
    }

    out_indices.reserve(n);
    while (!ready.empty()) {
        const size_t cur = ready.top();
        ready.pop();
        out_indices.push_back(cur);
        for (const size_t next : dependents[cur]) {
            if (--indegree[next] == 0) {
                ready.push(next);
            }
        }
    }

    if (out_indices.size() != n) {
        if (out_error) {
            std::string cycle_list;
            for (size_t i = 0; i < n; ++i) {
                if (indegree[i] > 0) {
                    if (!cycle_list.empty()) cycle_list += ", ";
                    cycle_list += modules_[i].id;
                }
            }
            *out_error = "module dependency cycle detected involving: " + cycle_list;
        }
        out_indices.clear();
        return false;
    }

    return true;
}

bool ModuleRegistry::resolve_order(std::vector<std::string_view>& out_order,
                                   std::string* out_error) const {
    out_order.clear();
    std::vector<size_t> indices;
    if (!resolve_indices(indices, out_error)) return false;
    out_order.reserve(indices.size());
    for (const size_t idx : indices) {
        out_order.push_back(modules_[idx].id);
    }
    return true;
}

void ModuleRegistry::evaluate_binding_coverage(const RuntimeContext& ctx,
                                               const std::vector<size_t>& indices) {
    binding_image_ = ctx.image;
    const bool has_text = ctx.image && ctx.image->text_section().has_value();
    const bool has_rtti = (core_facets_.rtti && core_facets_.rtti->total_rtti_classes() > 0) ||
                          ctx.rtti_class_count > 0;
    binding_enforcement_active_ = ctx.enforce_binding_coverage || has_text || has_rtti;

    const auto profile = ctx.image ? ctx.image->binding_profile() : nullptr;
    std::optional<core::SignatureResolver> sig;
    if (has_text) {
        sig.emplace(*ctx.image, profile);
    }

    std::unordered_map<std::string, bool> key_cache;
    auto check_key = [&](std::string_view key) -> bool {
        const std::string key_str(key);
        if (const auto it = key_cache.find(key_str); it != key_cache.end()) {
            return it->second;
        }
        const bool ok = !binding_enforcement_active_
            ? true
            : check_single_binding_key(key, profile.get(), sig, has_rtti, core_facets_.rtti);
        key_cache.emplace(key_str, ok);
        return ok;
    };

    for (const size_t idx : indices) {
        auto& entry = modules_[idx];
        entry.missing_bindings.clear();
        entry.required_bindings_total = 0;
        entry.required_bindings_satisfied = 0;
        entry.capability_bindings.clear();

        const ModuleManifest* mf = entry.module->manifest();
        if (mf && !mf->required_binding_keys.empty()) {
            entry.required_bindings_total = mf->required_binding_keys.size();
            for (const std::string_view key : mf->required_binding_keys) {
                if (check_key(key)) {
                    ++entry.required_bindings_satisfied;
                } else {
                    entry.missing_bindings.emplace_back(key);
                }
            }
        }

        if (mf && !mf->declared_capabilities.empty()) {
            entry.capability_bindings.reserve(mf->declared_capabilities.size());
            for (const std::string_view cap : mf->declared_capabilities) {
                if (cap.empty()) continue;
                CapabilityBindingEval eval{};
                eval.capability = std::string(cap);
                std::unordered_set<std::string_view> seen_keys;
                auto eval_key = [&](std::string_view key) {
                    if (key.empty() || !seen_keys.insert(key).second) return;
                    ++eval.required_bindings_total;
                    if (check_key(key)) {
                        ++eval.required_bindings_satisfied;
                    } else {
                        eval.missing_bindings.emplace_back(key);
                    }
                };
                for (const std::string_view key : mf->required_binding_keys) {
                    eval_key(key);
                }
                for (const std::string_view key : manifests::find_capability_binding_keys(*mf, cap)) {
                    eval_key(key);
                }
                entry.capability_bindings.push_back(std::move(eval));
            }
        }

        if (!binding_enforcement_active_) {
            entry.activation_state = ModuleActivationState::HostStubMode;
        } else if (!entry.missing_bindings.empty()) {
            entry.activation_state = ModuleActivationState::DegradedMissingBindings;
        } else {
            entry.activation_state = ModuleActivationState::Active;
        }
    }

    unique_required_bindings_ = key_cache.size();
    unique_satisfied_bindings_ = 0;
    for (const auto& [k, ok] : key_cache) {
        (void)k;
        if (ok) ++unique_satisfied_bindings_;
    }

    // Seed pre-init capability graph so modules inspecting ctx.is_module_binding_ready() or
    // ctx.is_capability_binding_ready() during on_init() see accurate binding states immediately.
    capability_graph_ = {};
    capability_graph_.binding_enforcement_active = binding_enforcement_active_;
    capability_graph_.total_required_bindings = unique_required_bindings_;
    capability_graph_.satisfied_required_bindings = unique_satisfied_bindings_;
    capability_graph_.binding_coverage_ratio = (unique_required_bindings_ == 0)
        ? 1.0
        : static_cast<double>(unique_satisfied_bindings_) / static_cast<double>(unique_required_bindings_);
    capability_graph_.modules.reserve(indices.size());
    for (const size_t idx : indices) {
        const auto& e = modules_[idx];
        ModuleCapabilityStatus st{};
        st.module_id = e.id;
        st.state = e.activation_state;
        st.required_bindings_total = e.required_bindings_total;
        st.required_bindings_satisfied = e.required_bindings_satisfied;
        st.missing_bindings = e.missing_bindings;
        st.capability_statuses.reserve(e.capability_bindings.size());
        for (const auto& cb : e.capability_bindings) {
            CapabilityStatus cs{};
            cs.capability = cb.capability;
            cs.owner_module_id = e.id;
            cs.active = !is_activation_state_degraded(e.activation_state) && cb.missing_bindings.empty();
            cs.required_bindings_total = cb.required_bindings_total;
            cs.required_bindings_satisfied = cb.required_bindings_satisfied;
            cs.missing_bindings = cb.missing_bindings;
            if (!cs.active && !cs.missing_bindings.empty()) {
                cs.reason = "Missing required binding(s): " + format_missing_preview(cs.missing_bindings);
            }
            capability_graph_.capability_statuses.push_back(cs);
            st.capability_statuses.push_back(std::move(cs));
        }
        capability_graph_.modules.push_back(std::move(st));
    }
    std::sort(capability_graph_.capability_statuses.begin(), capability_graph_.capability_statuses.end(),
              [](const CapabilityStatus& a, const CapabilityStatus& b) {
                  return a.capability < b.capability;
              });
}

ModuleStartSummary ModuleRegistry::start(RuntimeContext& ctx) {
    ModuleStartSummary summary{};
    if (started_) {
        summary.ok = true;
        summary.initialized = order_.size();
        for (const size_t idx : order_) {
            summary.startup_order.push_back(modules_[idx].id);
            if (modules_[idx].hooked) ++summary.hooks_installed;
            if (modules_[idx].activation_state == ModuleActivationState::DegradedSafeMode) {
                ++summary.skipped_safe_mode;
            } else if (modules_[idx].activation_state == ModuleActivationState::DegradedMissingBindings) {
                ++summary.skipped_missing_bindings;
            }
            if (is_activation_state_degraded(modules_[idx].activation_state)) {
                summary.degraded_modules.push_back(modules_[idx].id);
            }
        }
        return summary;
    }

    ctx.publish = &publisher_;
    ctx.events = &events_;
    if (core_facets_.rtti && ctx.rtti_class_count == 0) {
        ctx.rtti_class_count = core_facets_.rtti->total_rtti_classes();
    }
    std::vector<size_t> indices;
    if (!resolve_indices(indices, &summary.error)) {
        if (ctx.logger) {
            ctx.logger->log(ARK_LOG_ERROR, "ModuleRegistry", "Dependency resolution failed: " + summary.error);
        }
        return summary;
    }

    // A failed start must still destroy dependent objects before their providers.
    teardown_order_ = indices;

    // Phase 0: Evaluate module.yaml required_binding_keys against active image/profile/RTTI.
    external_nodes_.clear();
    {
        core::ScopedTraceSection trace_cov("ark.boot.binding_coverage");
        const auto t0 = std::chrono::steady_clock::now();
        evaluate_binding_coverage(ctx, indices);
        summary.binding_coverage_us = static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - t0).count());
    }
    ctx.capability_graph = &capability_graph_;

    // Phase 1: on_init in topological order with startup-time required-service enforcement
    // and atomic reverse rollback on failure.
    std::vector<size_t> init_done;
    init_done.reserve(indices.size());
    auto rollback_init = [&]() {
        for (auto it = init_done.rbegin(); it != init_done.rend(); ++it) {
            modules_[*it].module->shutdown();
            modules_[*it].initialized = false;
        }
        services_.clear();
        events_.clear();
        capability_graph_ = {};
        ctx.capability_graph = nullptr;
    };
    frame_tick_ch_ = events_.bind_channel<FrameTickEvent>();
    {
        core::ScopedTraceSection trace_init("ark.boot.module_init");
        const auto t_init = std::chrono::steady_clock::now();
        for (size_t step = 0; step < indices.size(); ++step) {
            const size_t idx = indices[step];
            auto& entry = modules_[idx];
            core::ScopedTraceSection trace_mod("ark.boot.init", entry.id);
            ctx.module_topo_order = static_cast<int32_t>(step);
            const ModuleManifest* mf = entry.module->manifest();
            if (mf) {
                for (const std::string_view req_port : mf->requires_ports) {
                    if (!services_.has_port(req_port)) {
                        summary.error = "module '" + entry.id + "' missing required port '" +
                                        std::string(req_port) + "' before on_init()";
                        if (ctx.logger) {
                            ctx.logger->log(ARK_LOG_ERROR, "ModuleRegistry", summary.error);
                        }
                        rollback_init();
                        return summary;
                    }
                }
            }
            for (const auto& req : entry.module->required_services()) {
                if (!services_.has_raw(req.type)) {
                    summary.error = "module '" + entry.id + "' missing required service '" +
                                    std::string(req.name) + "' before on_init()";
                    if (ctx.logger) {
                        ctx.logger->log(ARK_LOG_ERROR, "ModuleRegistry", summary.error);
                    }
                    rollback_init();
                    return summary;
                }
            }
            entry.module->bind_dependencies(services_, core_facets_);
            if (!entry.module->on_init(ctx)) {
                summary.error = "module '" + entry.id + "' failed on_init()";
                if (ctx.logger) {
                    ctx.logger->log(ARK_LOG_ERROR, "ModuleRegistry", summary.error);
                }
                rollback_init();
                return summary;
            }
            if (mf) {
                for (const std::string_view prov_port : mf->provides_ports) {
                    if (!services_.has_port(prov_port)) {
                        entry.module->shutdown();
                        summary.error = "module '" + entry.id + "' did not publish declared port '" +
                                        std::string(prov_port) + "' during on_init()";
                        if (ctx.logger) {
                            ctx.logger->log(ARK_LOG_ERROR, "ModuleRegistry", summary.error);
                        }
                        rollback_init();
                        return summary;
                    }
                }
            }
            entry.initialized = true;
            init_done.push_back(idx);
            ++summary.initialized;
        }
        summary.module_init_us = static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - t_init).count());
    }

    order_ = std::move(indices);
    started_ = true;
    deferred_phases_pending_ = false;

    for (const size_t idx : order_) {
        const auto& entry = modules_[idx];
        summary.startup_order.push_back(entry.id);
        const uint8_t phase = entry.module->boot_phase();
        if (phase == 0u) ++summary.phase0_modules;
        else if (phase == 1u) ++summary.phase1_modules;
        else ++summary.phase2_modules;
    }

    // Phase 2: install_hooks in phased topological order (Boot-0 always synchronous;
    // Boot-1 & Boot-2 either immediate or deferred to GL Ready when opt-in phased boot is active).
    install_hooks_for_phase(ctx, 0u, &summary, &summary.phase0_hooks_us, &summary.phase0_hooked);
    if (!ctx.defer_phase1_hooks_to_gl_ready) {
        install_hooks_for_phase(ctx, 1u, &summary, &summary.phase1_hooks_us, &summary.phase1_hooked);
        install_hooks_for_phase(ctx, 2u, &summary, &summary.phase2_hooks_us, &summary.phase2_hooked);
    } else {
        summary.deferred_hook_modules = summary.phase1_modules + summary.phase2_modules;
        deferred_phases_pending_ = (summary.deferred_hook_modules > 0);
    }

    rebuild_capability_graph();
    ctx.capability_graph = &capability_graph_;

    summary.ok = true;
    return summary;
}

void ModuleRegistry::install_hooks_for_phase(RuntimeContext& ctx,
                                             uint8_t target_phase,
                                             ModuleStartSummary* out_summary,
                                             uint64_t* out_elapsed_us,
                                             size_t* out_hooked_count) {
    const char* trace_label = (target_phase == 0u)
        ? "ark.boot.phase0_hooks"
        : (target_phase == 1u ? "ark.boot.phase1_hooks" : "ark.boot.phase2_hooks");
    core::ScopedTraceSection trace_phase(trace_label);
    const auto t0 = std::chrono::steady_clock::now();
    size_t hooked_in_phase = 0;

    for (const size_t idx : order_) {
        auto& entry = modules_[idx];
        if (!entry.initialized || entry.hooked) continue;
        const uint8_t mod_phase = std::min<uint8_t>(entry.module->boot_phase(), 2u);
        if (mod_phase != target_phase) continue;

        if (entry.activation_state == ModuleActivationState::DegradedMissingBindings) {
            if (out_summary) {
                ++out_summary->skipped_missing_bindings;
                out_summary->degraded_modules.push_back(entry.id);
            }
            if (ctx.logger) {
                std::string missing_preview;
                const size_t show = std::min<size_t>(entry.missing_bindings.size(), 4u);
                for (size_t i = 0; i < show; ++i) {
                    if (i > 0) missing_preview += ", ";
                    missing_preview += entry.missing_bindings[i];
                }
                if (entry.missing_bindings.size() > show) {
                    missing_preview += " (+" + std::to_string(entry.missing_bindings.size() - show) + " more)";
                }
                ctx.logger->log(ARK_LOG_WARN, "ModuleRegistry",
                                "Module '" + entry.id + "' degraded (missing " +
                                    std::to_string(entry.missing_bindings.size()) + "/" +
                                    std::to_string(entry.required_bindings_total) +
                                    " required bindings: " + missing_preview + "); hooks skipped");
            }
            continue;
        }
        if (ctx.safe_mode && !entry.module->required_in_safe_mode()) {
            entry.activation_state = ModuleActivationState::DegradedSafeMode;
            if (out_summary) {
                ++out_summary->skipped_safe_mode;
                out_summary->degraded_modules.push_back(entry.id);
            }
            continue;
        }
        core::ScopedTraceSection trace_mod("ark.boot.hook", entry.id);
        entry.module->bind_dependencies(services_, core_facets_);
        if (entry.module->install_hooks(ctx)) {
            entry.hooked = true;
            ++hooked_in_phase;
            if (out_summary) ++out_summary->hooks_installed;
        } else {
            entry.activation_state = ModuleActivationState::DegradedHookFailed;
            if (out_summary) {
                out_summary->failed_hooks.push_back(entry.id);
                out_summary->degraded_modules.push_back(entry.id);
            }
            if (ctx.logger) {
                ctx.logger->log(ARK_LOG_WARN, "ModuleRegistry",
                                "Module '" + entry.id + "' install_hooks() degraded cleanly");
            }
        }
    }

    if (out_hooked_count) *out_hooked_count = hooked_in_phase;
    if (out_elapsed_us) {
        *out_elapsed_us = static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - t0).count());
    }
}

void ModuleRegistry::notify_runtime_ready(RuntimeContext& ctx) {
    if (!started_) return;
    ctx.publish = &publisher_;
    ctx.events = &events_;
    for (size_t step = 0; step < order_.size(); ++step) {
        const size_t idx = order_[step];
        if (modules_[idx].initialized) {
            ctx.module_topo_order = static_cast<int32_t>(step);
            modules_[idx].module->bind_dependencies(services_, core_facets_);
            modules_[idx].module->on_runtime_ready(ctx);
        }
    }
}

void ModuleRegistry::notify_gl_ready(RuntimeContext& ctx) {
    if (!started_) return;
    core::ScopedTraceSection trace_gl("ark.boot.gl_ready");
    ctx.publish = &publisher_;
    ctx.events = &events_;
    if (deferred_phases_pending_) {
        ModuleStartSummary deferred_summary{};
        uint64_t p1_us = 0, p2_us = 0;
        size_t p1_hooked = 0, p2_hooked = 0;
        install_hooks_for_phase(ctx, 1u, &deferred_summary, &p1_us, &p1_hooked);
        install_hooks_for_phase(ctx, 2u, &deferred_summary, &p2_us, &p2_hooked);
        deferred_phases_pending_ = false;
        rebuild_capability_graph();
        ctx.capability_graph = &capability_graph_;
        if (ctx.summary) {
            ctx.summary->modules_hooked += deferred_summary.hooks_installed;
            ctx.summary->modules_degraded_bindings += deferred_summary.skipped_missing_bindings;
            ctx.summary->modules_skipped_safe_mode += deferred_summary.skipped_safe_mode;
            ctx.summary->boot_timings.phase1_hooks_us = p1_us;
            ctx.summary->boot_timings.phase2_hooks_us = p2_us;
            ctx.summary->boot_timings.phase1_hooked = p1_hooked;
            ctx.summary->boot_timings.phase2_hooked = p2_hooked;
            ctx.summary->boot_timings.phase1_hooks_completed = true;
        }
    }
    for (size_t step = 0; step < order_.size(); ++step) {
        const size_t idx = order_[step];
        if (modules_[idx].initialized) {
            ctx.module_topo_order = static_cast<int32_t>(step);
            modules_[idx].module->on_gl_ready(ctx);
        }
    }
}

void ModuleRegistry::register_lua_bindings(ILuaBindingRegistrar& registrar) {
    if (!started_) return;
    for (const size_t idx : order_) {
        if (modules_[idx].initialized) {
            modules_[idx].module->register_lua(registrar);
        }
    }
}

void ModuleRegistry::notify_sandbox_changed(ArkSandboxMode mode) {
    if (!started_) return;
    events_.publish(SandboxChangedEvent{mode});
}

void ModuleRegistry::notify_network_mode_changed(ArkNetworkMode mode) {
    if (!started_) return;
    events_.publish(NetworkModeChangedEvent{mode});
}

void ModuleRegistry::notify_frame_tick(float dt) {
    if (!started_) return;
    frame_tick_ch_.publish(FrameTickEvent{dt});
}

void ModuleRegistry::notify_mod_unload(std::string_view mod_id) {
    if (!started_ || mod_id.empty()) return;
    events_.publish(ModUnloadEvent{mod_id});
}

void ModuleRegistry::shutdown() {
    if (!started_) return;
    for (auto it = order_.rbegin(); it != order_.rend(); ++it) {
        auto& entry = modules_[*it];
        if (entry.initialized) {
            entry.module->shutdown();
            entry.initialized = false;
            entry.hooked = false;
            entry.activation_state = ModuleActivationState::Active;
            entry.required_bindings_total = 0;
            entry.required_bindings_satisfied = 0;
            entry.missing_bindings.clear();
            entry.capability_bindings.clear();
        }
    }
    order_.clear();
    external_nodes_.clear();
    capability_graph_ = {};
    binding_enforcement_active_ = false;
    binding_image_ = nullptr;
    core_facets_ = {};
    unique_required_bindings_ = 0;
    unique_satisfied_bindings_ = 0;
    services_.clear();
    events_.clear();
    frame_tick_ch_ = {};
    started_ = false;
    deferred_phases_pending_ = false;
}

void ModuleRegistry::clear() {
    shutdown();
    // Destroy module objects in strict reverse topological order so dependent service
    // destructors always run before the foundational services they reference.
    for (auto it = teardown_order_.rbegin(); it != teardown_order_.rend(); ++it) {
        if (*it < modules_.size()) {
            modules_[*it].module.reset();
        }
    }
    for (auto it = modules_.rbegin(); it != modules_.rend(); ++it) {
        it->module.reset();
    }
    services_.clear();
    events_.clear();
    teardown_order_.clear();
    modules_.clear();
    index_by_id_.clear();
}

IRuntimeModule* ModuleRegistry::find(std::string_view id) const noexcept {
    const auto it = index_by_id_.find(std::string(id));
    if (it == index_by_id_.end()) return nullptr;
    return modules_[it->second].module.get();
}

std::vector<std::string_view> ModuleRegistry::startup_order() const {
    std::vector<std::string_view> out;
    out.reserve(order_.size());
    for (const size_t idx : order_) {
        out.push_back(modules_[idx].id);
    }
    return out;
}

std::vector<std::string> ModuleRegistry::collect_capabilities() const {
    std::vector<std::string> caps;
    std::unordered_set<std::string> seen;
    for (const size_t idx : order_) {
        const auto& entry = modules_[idx];
        if (!entry.initialized || is_activation_state_degraded(entry.activation_state)) continue;
        for (auto& c : entry.module->provided_capabilities()) {
            if (!c.empty() &&
                (!binding_enforcement_active_ || is_capability_binding_ready(entry.id, c)) &&
                seen.insert(c).second) {
                caps.push_back(std::move(c));
            }
        }
    }
    for (const auto& ext : external_nodes_) {
        if (!ext.is_active()) continue;
        for (const auto& c : ext.active_capabilities) {
            if (!c.empty() && seen.insert(c).second) {
                caps.push_back(c);
            }
        }
    }
    return caps;
}

bool ModuleRegistry::is_module_active(std::string_view id) const noexcept {
    const auto it = index_by_id_.find(std::string(id));
    if (it != index_by_id_.end()) {
        const auto& e = modules_[it->second];
        return e.initialized && !is_activation_state_degraded(e.activation_state);
    }
    return capability_graph_.is_module_active(id);
}

bool ModuleRegistry::is_module_binding_ready(std::string_view id) const noexcept {
    const auto it = index_by_id_.find(std::string(id));
    if (it == index_by_id_.end()) return true;
    return modules_[it->second].activation_state != ModuleActivationState::DegradedMissingBindings;
}

bool ModuleRegistry::is_capability_binding_ready(std::string_view module_id,
                                                 std::string_view capability) const noexcept {
    const auto it = index_by_id_.find(std::string(module_id));
    if (it == index_by_id_.end()) return true;
    const auto& entry = modules_[it->second];
    if (entry.activation_state == ModuleActivationState::DegradedMissingBindings) return false;
    if (!binding_enforcement_active_) return true;
    for (const auto& cb : entry.capability_bindings) {
        if (cb.capability == capability) {
            return cb.missing_bindings.empty();
        }
    }
    return true;
}

ModuleRegistry::BindingKeyCheckResult ModuleRegistry::evaluate_binding_keys(
    const std::vector<std::string>& keys) const {
    BindingKeyCheckResult res{};
    res.enforcement_active = binding_enforcement_active_;
    res.total = keys.size();
    if (keys.empty()) return res;
    if (!binding_enforcement_active_) {
        res.satisfied = keys.size();
        return res;
    }

    const bool has_text = binding_image_ && binding_image_->text_section().has_value();
    const bool has_rtti = core_facets_.rtti && core_facets_.rtti->total_rtti_classes() > 0;
    const auto profile = binding_image_ ? binding_image_->binding_profile() : nullptr;
    std::optional<core::SignatureResolver> sig;
    if (has_text) {
        sig.emplace(*binding_image_, profile);
    }

    for (const std::string& key : keys) {
        const bool ok = check_single_binding_key(key, profile.get(), sig, has_rtti, core_facets_.rtti);
        if (ok) {
            ++res.satisfied;
        } else {
            res.missing.push_back(key);
        }
    }
    return res;
}

void ModuleRegistry::record_external_capability_node(ModuleCapabilityStatus node) {
    for (auto& existing : external_nodes_) {
        if (existing.module_id == node.module_id) {
            existing = std::move(node);
            rebuild_capability_graph();
            return;
        }
    }
    external_nodes_.push_back(std::move(node));
    rebuild_capability_graph();
}

void ModuleRegistry::rebuild_capability_graph() {
    CapabilityGraph g{};
    g.binding_enforcement_active = binding_enforcement_active_;
    g.total_required_bindings = unique_required_bindings_;
    g.satisfied_required_bindings = unique_satisfied_bindings_;
    g.binding_coverage_ratio = (unique_required_bindings_ == 0)
        ? 1.0
        : static_cast<double>(unique_satisfied_bindings_) / static_cast<double>(unique_required_bindings_);

    std::unordered_set<std::string> active_set;
    std::unordered_set<std::string> declared_set;
    std::unordered_map<std::string, CapabilityStatus> cap_status_by_id;
    auto record_cap_status = [&](const CapabilityStatus& cs) {
        if (cs.capability.empty()) return;
        const auto it = cap_status_by_id.find(cs.capability);
        if (it == cap_status_by_id.end() || (!it->second.active && cs.active)) {
            cap_status_by_id.insert_or_assign(cs.capability, cs);
        }
    };

    g.modules.reserve(order_.size() + external_nodes_.size());
    for (const size_t idx : order_) {
        const auto& entry = modules_[idx];
        ModuleCapabilityStatus st{};
        st.module_id = entry.id;
        st.state = entry.activation_state;
        st.required_bindings_total = entry.required_bindings_total;
        st.required_bindings_satisfied = entry.required_bindings_satisfied;
        st.missing_bindings = entry.missing_bindings;
        switch (entry.activation_state) {
            case ModuleActivationState::DegradedSafeMode:
                st.reason = "Skipped in CrashGuard Safe Mode";
                break;
            case ModuleActivationState::DegradedMissingBindings: {
                st.reason = "Missing required binding(s)";
                if (!entry.missing_bindings.empty()) {
                    st.reason += ": " + format_missing_preview(entry.missing_bindings);
                }
                break;
            }
            case ModuleActivationState::DegradedHookFailed:
                st.reason = "Module hook installation failed";
                break;
            case ModuleActivationState::DegradedQuarantined:
                st.reason = "Quarantined by CrashGuard";
                break;
            case ModuleActivationState::Active:
            case ModuleActivationState::HostStubMode:
                break;
        }

        if (const ModuleManifest* mf = entry.module->manifest()) {
            st.declared_capabilities.reserve(mf->declared_capabilities.size());
            for (const std::string_view cap : mf->declared_capabilities) {
                if (!cap.empty()) {
                    st.declared_capabilities.emplace_back(cap);
                    declared_set.emplace(cap);
                }
            }
        }

        std::unordered_map<std::string, const CapabilityBindingEval*> cb_by_cap;
        for (const auto& cb : entry.capability_bindings) {
            cb_by_cap.emplace(cb.capability, &cb);
        }
        std::unordered_map<std::string, CapabilityRuntimeEvaluation> diag_by_cap;
        if (entry.initialized) {
            for (auto& d : entry.module->capability_diagnostics()) {
                if (!d.capability.empty()) {
                    diag_by_cap.insert_or_assign(d.capability, std::move(d));
                }
            }
        }

        if (entry.initialized && !is_activation_state_degraded(entry.activation_state)) {
            std::unordered_set<std::string> mod_active_seen;
            for (auto& cap : entry.module->provided_capabilities()) {
                if (cap.empty()) continue;
                const auto cbit = cb_by_cap.find(cap);
                const bool cap_bindings_ok = !binding_enforcement_active_ ||
                                             cbit == cb_by_cap.end() ||
                                             cbit->second->missing_bindings.empty();
                if (cap_bindings_ok && mod_active_seen.insert(cap).second) {
                    st.active_capabilities.push_back(cap);
                    active_set.insert(cap);
                }
            }
        }

        for (const auto& decl_cap : st.declared_capabilities) {
            if (std::ranges::find(st.active_capabilities, decl_cap) == st.active_capabilities.end()) {
                st.degraded_capabilities.push_back(decl_cap);
            }
        }

        std::vector<std::string> status_caps = st.declared_capabilities;
        for (const auto& acap : st.active_capabilities) {
            if (std::ranges::find(status_caps, acap) == status_caps.end()) {
                status_caps.push_back(acap);
            }
        }
        st.capability_statuses.reserve(status_caps.size());
        for (const auto& cap : status_caps) {
            CapabilityStatus cs{};
            cs.capability = cap;
            cs.owner_module_id = entry.id;
            cs.active = std::ranges::find(st.active_capabilities, cap) != st.active_capabilities.end();
            if (const auto cbit = cb_by_cap.find(cap); cbit != cb_by_cap.end()) {
                cs.required_bindings_total = cbit->second->required_bindings_total;
                cs.required_bindings_satisfied = cbit->second->required_bindings_satisfied;
                cs.missing_bindings = cbit->second->missing_bindings;
            } else {
                cs.required_bindings_total = entry.required_bindings_total;
                cs.required_bindings_satisfied = entry.required_bindings_satisfied;
                cs.missing_bindings = entry.missing_bindings;
            }
            const auto dit = diag_by_cap.find(cap);
            if (dit != diag_by_cap.end()) {
                cs.missing_prerequisites = dit->second.missing_prerequisites;
            }
            if (!cs.active) {
                if (is_activation_state_degraded(st.state)) {
                    cs.reason = st.reason;
                } else {
                    std::string reason;
                    if (!cs.missing_bindings.empty()) {
                        reason = "Missing required binding(s): " + format_missing_preview(cs.missing_bindings);
                    }
                    if (dit != diag_by_cap.end() && !dit->second.reason.empty()) {
                        if (!reason.empty()) reason += "; ";
                        reason += dit->second.reason;
                    } else if (!cs.missing_prerequisites.empty()) {
                        if (!reason.empty()) reason += "; ";
                        reason += "Missing runtime prerequisite(s): " +
                                  format_missing_preview(cs.missing_prerequisites);
                    }
                    if (reason.empty()) {
                        reason = "Capability unavailable at runtime";
                    }
                    cs.reason = std::move(reason);
                }
            }
            record_cap_status(cs);
            st.capability_statuses.push_back(std::move(cs));
        }

        if (is_activation_state_degraded(st.state)) {
            g.degraded_modules.push_back(st.module_id);
        }
        g.modules.push_back(std::move(st));
    }

    for (const auto& ext : external_nodes_) {
        ModuleCapabilityStatus st = ext;
        for (const auto& cap : st.declared_capabilities) {
            if (!cap.empty()) declared_set.insert(cap);
        }
        if (st.is_active()) {
            for (const auto& cap : st.active_capabilities) {
                if (!cap.empty()) active_set.insert(cap);
            }
        } else {
            st.active_capabilities.clear();
        }
        st.degraded_capabilities.clear();
        for (const auto& decl_cap : st.declared_capabilities) {
            if (std::ranges::find(st.active_capabilities, decl_cap) == st.active_capabilities.end()) {
                st.degraded_capabilities.push_back(decl_cap);
            }
        }
        if (st.capability_statuses.empty()) {
            std::vector<std::string> ext_caps = st.declared_capabilities;
            for (const auto& acap : st.active_capabilities) {
                if (std::ranges::find(ext_caps, acap) == ext_caps.end()) {
                    ext_caps.push_back(acap);
                }
            }
            st.capability_statuses.reserve(ext_caps.size());
            for (const auto& cap : ext_caps) {
                CapabilityStatus cs{};
                cs.capability = cap;
                cs.owner_module_id = st.module_id;
                cs.active = std::ranges::find(st.active_capabilities, cap) != st.active_capabilities.end();
                cs.required_bindings_total = st.required_bindings_total;
                cs.required_bindings_satisfied = st.required_bindings_satisfied;
                cs.missing_bindings = st.missing_bindings;
                if (!cs.active) {
                    cs.reason = st.reason.empty() ? "Extension capability unavailable" : st.reason;
                }
                record_cap_status(cs);
                st.capability_statuses.push_back(std::move(cs));
            }
        } else {
            for (const auto& cs : st.capability_statuses) {
                record_cap_status(cs);
            }
        }
        if (is_activation_state_degraded(st.state)) {
            g.degraded_modules.push_back(st.module_id);
        }
        g.modules.push_back(std::move(st));
    }

    g.capability_statuses.reserve(cap_status_by_id.size());
    for (auto& [k, cs] : cap_status_by_id) {
        (void)k;
        g.capability_statuses.push_back(std::move(cs));
    }
    std::sort(g.capability_statuses.begin(), g.capability_statuses.end(),
              [](const CapabilityStatus& a, const CapabilityStatus& b) {
                  return a.capability < b.capability;
              });

    g.active_capabilities.assign(active_set.begin(), active_set.end());
    std::sort(g.active_capabilities.begin(), g.active_capabilities.end());

    for (const auto& cap : declared_set) {
        if (!active_set.contains(cap)) {
            g.degraded_capabilities.push_back(cap);
        }
    }
    std::sort(g.degraded_capabilities.begin(), g.degraded_capabilities.end());

    capability_graph_ = std::move(g);
}

} // namespace ark::runtime
