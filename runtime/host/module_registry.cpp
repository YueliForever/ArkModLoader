#include "host/module_registry.hpp"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <optional>
#include <queue>
#include <stdexcept>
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
    if (phase_ != Phase::Idle) {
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
        entry.stage = ModuleStage::Registered;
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
}

bool ModuleRegistry::is_started() const noexcept {
    return phase_ == Phase::Initialized || phase_ == Phase::RuntimeReady || phase_ == Phase::GlReady ||
           phase_ == Phase::RegisteringLua || phase_ == Phase::NotifyingRuntime || phase_ == Phase::NotifyingGl;
}

std::optional<ModuleStage> ModuleRegistry::stage(std::string_view id) const noexcept {
    for (const auto& entry : modules_) {
        if (entry.id == id) return entry.stage;
    }
    return std::nullopt;
}

bool ModuleRegistry::has_pending_deferred_hooks() const noexcept {
    return is_started() && std::ranges::any_of(order_, [&](size_t idx) { return modules_[idx].hooks_pending(); });
}

ModuleStartSummary ModuleRegistry::start(RuntimeContext& ctx) {
    ModuleStartSummary summary{};
    if (phase_ == Phase::Initialized || phase_ == Phase::RuntimeReady || phase_ == Phase::GlReady) {
        summary.ok = true;
        summary.initialized = order_.size();
        for (const size_t idx : order_) {
            const auto& entry = modules_[idx];
            summary.startup_order.push_back(entry.id);
            if (entry.hooks_pending()) {
                ++summary.deferred_hook_modules;
            } else if (!is_activation_state_degraded(entry.activation_state)) {
                ++summary.hooks_installed;
            } else {
                summary.degraded_modules.push_back(entry.id);
                if (entry.activation_state == ModuleActivationState::DegradedSafeMode) ++summary.skipped_safe_mode;
                if (entry.activation_state == ModuleActivationState::DegradedMissingBindings) ++summary.skipped_missing_bindings;
                if (entry.activation_state == ModuleActivationState::DegradedHookFailed) summary.failed_hooks.push_back(entry.id);
            }
        }
        return summary;
    }
    if (phase_ != Phase::Idle) {
        summary.error = "ModuleRegistry lifecycle transition in progress";
        return summary;
    }

    phase_ = Phase::Starting;
    try {
        initialize(ctx, summary);
        if (phase_ == Phase::StopRequested) summary.error = "Module startup cancelled";
    } catch (const std::exception& e) {
        summary.error = std::string("Module startup failed: ") + e.what();
    } catch (...) {
        summary.error = "Module startup failed";
    }
    if (!summary.error.empty()) {
        phase_ = Phase::Failed;
        stop_modules();
        ctx.binding_coverage = nullptr;
        ctx.published_capabilities = nullptr;
        ctx.events = nullptr;
        if (ctx.logger) ctx.logger->log(ARK_LOG_ERROR, "ModuleRegistry", summary.error);
        return summary;
    }
    phase_ = Phase::Initialized;
    summary.ok = true;
    return summary;
}

void ModuleRegistry::initialize(RuntimeContext& ctx, ModuleStartSummary& summary) {
    std::vector<size_t> indices;
    if (!resolve_indices(indices, &summary.error)) return;
    teardown_order_ = indices;
    order_.reserve(indices.size());
    snapshot_ = std::make_shared<CapabilitySnapshot>();
    ctx.published_capabilities = snapshot_.get();
    services_.provide(snapshot_.get());
    events_.bind_dispatcher(ctx.main_thread);
    ctx.events = &events_;
    if (core_facets_.rtti && ctx.rtti_class_count == 0) {
        ctx.rtti_class_count = core_facets_.rtti->total_rtti_classes();
    }

    {
        core::ScopedTraceSection trace_cov("ark.boot.binding_coverage");
        const auto t0 = std::chrono::steady_clock::now();
        evaluate_binding_coverage(ctx, indices);
        summary.binding_coverage_us = static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - t0).count());
    }
    ctx.binding_coverage = this;
    frame_tick_ch_ = events_.bind_channel<FrameTickEvent>();
    {
        core::ScopedTraceSection trace_init("ark.boot.module_init");
        const auto t_init = std::chrono::steady_clock::now();
        for (const size_t idx : indices) {
            auto& entry = modules_[idx];
            core::ScopedTraceSection trace_mod("ark.boot.init", entry.id);
            const ModuleManifest* mf = entry.module->manifest();
            if (mf) {
                for (const std::string_view port : mf->requires_ports) {
                    if (!services_.has_port(port)) {
                        summary.error = "module '" + entry.id + "' missing required port '" +
                                        std::string(port) + "' before on_init()";
                        return;
                    }
                }
            }
            for (const auto& req : entry.module->required_services()) {
                if (!services_.has_raw(req.type)) {
                    summary.error = "module '" + entry.id + "' missing required service '" +
                                    std::string(req.name) + "' before on_init()";
                    return;
                }
            }

            // Arm shutdown before the first call that may take ownership. The
            // failing owner is always unwound before its still-live providers.
            order_.push_back(idx);
            entry.stage = ModuleStage::Binding;
            entry.module->bind_dependencies(services_, core_facets_);
            if (phase_ == Phase::StopRequested) return;
            entry.stage = ModuleStage::Bound;
            PublisherAdapter publish(ctx, services_, entry, order_.size() - 1, snapshot_);
            if (!entry.module->on_init(ctx)) {
                summary.error = "module '" + entry.id + "' failed on_init()";
                return;
            }
            if (phase_ == Phase::StopRequested) return;
            if (mf) {
                for (const std::string_view port : mf->provides_ports) {
                    if (!services_.owns_port(port, entry.module.get())) {
                        summary.error = "module '" + entry.id + "' did not publish declared port '" +
                                        std::string(port) + "' during on_init()";
                        return;
                    }
                }
            }
            const uint8_t phase = entry.module->boot_phase();
            entry.stage = ctx.defer_phase1_hooks_to_gl_ready && phase != 0
                ? ModuleStage::Deferred : ModuleStage::Initialized;
            ++summary.initialized;
            summary.startup_order.push_back(entry.id);
            if (phase == 0u) ++summary.phase0_modules;
            else if (phase == 1u) ++summary.phase1_modules;
            else ++summary.phase2_modules;
        }
        summary.module_init_us = static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - t_init).count());
    }

    for (const size_t idx : order_) {
        auto& module = *modules_[idx].module;
        if (!module.manifest()) module.bind_late_services(services_);
        if (phase_ == Phase::StopRequested) return;
    }
    install_hooks_for_phase(ctx, 0u, &summary, &summary.phase0_hooks_us, &summary.phase0_hooked);
    if (!ctx.defer_phase1_hooks_to_gl_ready) {
        install_hooks_for_phase(ctx, 1u, &summary, &summary.phase1_hooks_us, &summary.phase1_hooked);
        install_hooks_for_phase(ctx, 2u, &summary, &summary.phase2_hooks_us, &summary.phase2_hooked);
    } else {
        summary.deferred_hook_modules = summary.phase1_modules + summary.phase2_modules;
    }
    if (phase_ != Phase::StopRequested) rebuild_capability_graph();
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

    for (size_t step = 0; step < order_.size(); ++step) {
        if (phase_ == Phase::StopRequested) break;
        auto& entry = modules_[order_[step]];
        const uint8_t mod_phase = std::min<uint8_t>(entry.module->boot_phase(), 2u);
        if (mod_phase != target_phase) continue;

        if (entry.activation_state == ModuleActivationState::DegradedMissingBindings) {
            if (out_summary) {
                ++out_summary->skipped_missing_bindings;
                out_summary->degraded_modules.push_back(entry.id);
            }
            if (ctx.logger) {
                const auto missing_preview = format_missing_preview(entry.missing_bindings);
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
        PublisherAdapter publish(ctx, services_, entry, step, snapshot_);
        if (entry.module->install_hooks(ctx)) {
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

void ModuleRegistry::notify_runtime_ready(RuntimeContext& ctx, const std::function<void()>& on_failure) {
    if (phase_ == Phase::Initialized) advance(ctx, ModuleStage::RuntimeReady, on_failure);
}

void ModuleRegistry::notify_gl_ready(RuntimeContext& ctx, const std::function<void()>& on_failure) {
    if (phase_ != Phase::RuntimeReady) return;
    core::ScopedTraceSection trace_gl("ark.boot.gl_ready");
    advance(ctx, ModuleStage::GlReady, on_failure);
}

void ModuleRegistry::advance(RuntimeContext& ctx, ModuleStage target, const std::function<void()>& on_failure) {
    const bool gl = target == ModuleStage::GlReady;
    const bool deferred = gl && has_pending_deferred_hooks();
    phase_ = gl ? Phase::NotifyingGl : Phase::NotifyingRuntime;
    events_.bind_dispatcher(ctx.main_thread);
    ctx.events = &events_;
    ctx.binding_coverage = this;
    ctx.published_capabilities = snapshot_.get();
    try {
        if (deferred) {
            ModuleStartSummary hooks;
            install_hooks_for_phase(ctx, 1u, &hooks, &hooks.phase1_hooks_us, &hooks.phase1_hooked);
            install_hooks_for_phase(ctx, 2u, &hooks, &hooks.phase2_hooks_us, &hooks.phase2_hooked);
            if (ctx.summary) {
                ctx.summary->modules_hooked += hooks.hooks_installed;
                ctx.summary->modules_degraded_bindings += hooks.skipped_missing_bindings;
                ctx.summary->modules_skipped_safe_mode += hooks.skipped_safe_mode;
                auto& timings = ctx.summary->boot_timings;
                timings.phase1_hooks_us = hooks.phase1_hooks_us;
                timings.phase2_hooks_us = hooks.phase2_hooks_us;
                timings.phase1_hooked = hooks.phase1_hooked;
                timings.phase2_hooked = hooks.phase2_hooked;
                timings.phase1_hooks_completed = true;
            }
        }
        for (size_t step = 0; step < order_.size(); ++step) {
            if (phase_ == Phase::StopRequested) break;
            auto& entry = modules_[order_[step]];
            if (!gl) {
                entry.module->bind_host_services(services_);
                if (phase_ == Phase::StopRequested) break;
            }
            PublisherAdapter publish(ctx, services_, entry, step, snapshot_);
            if (gl) {
                entry.module->on_gl_ready(ctx);
                entry.stage = ModuleStage::GlReady;
            } else {
                entry.module->on_runtime_ready(ctx);
                entry.stage = entry.hooks_pending() ? ModuleStage::WaitingForGl : ModuleStage::RuntimeReady;
            }
        }
        if (phase_ != Phase::StopRequested) rebuild_capability_graph();
        if (phase_ == Phase::StopRequested) throw std::runtime_error("Module readiness cancelled");
        phase_ = gl ? Phase::GlReady : Phase::RuntimeReady;
    } catch (...) {
        ctx.binding_coverage = nullptr;
        ctx.published_capabilities = nullptr;
        ctx.events = nullptr;
        rollback(on_failure);
        throw;
    }
}

void ModuleRegistry::rollback(const std::function<void()>& on_failure) {
    phase_ = Phase::Failed;
    snapshot_->stop();
    try {
        if (on_failure) {
            // A host-owned rollback may have outstanding borrows. The host
            // finishes shutdown on Main/GL once the last call returns.
            on_failure();
            return;
        }
    } catch (...) {
        // Even a failing host detach must not skip rollback or replace
        // the original lifecycle exception.
    }
    if (phase_ == Phase::Failed) stop_modules();
}

void ModuleRegistry::register_lua_bindings(ILuaBindingRegistrar& registrar,
                                            const std::function<void()>& on_failure) {
    if (phase_ != Phase::Initialized) return;
    phase_ = Phase::RegisteringLua;
    try {
        for (const size_t idx : order_) {
            modules_[idx].module->register_lua(registrar);
            if (phase_ == Phase::StopRequested) throw std::runtime_error("Lua registration cancelled");
        }
        phase_ = Phase::Initialized;
    } catch (...) {
        rollback(on_failure);
        throw;
    }
}

void ModuleRegistry::notify_sandbox_changed(ArkSandboxMode mode) {
    if (!is_started()) return;
    events_.publish(SandboxChangedEvent{mode});
}

void ModuleRegistry::notify_network_mode_changed(ArkNetworkMode mode) {
    if (!is_started()) return;
    events_.publish(NetworkModeChangedEvent{mode});
}

void ModuleRegistry::notify_frame_tick(float dt) {
    if (!is_started()) return;
    frame_tick_ch_.publish(FrameTickEvent{dt});
}

void ModuleRegistry::notify_mod_unload(std::string_view mod_id) {
    if (!is_started() || mod_id.empty()) return;
    events_.publish(ModUnloadEvent{mod_id});
}

bool ModuleRegistry::request_stop_if_transitioning() noexcept {
    switch (phase_) {
        case Phase::Stopping:
        case Phase::StopRequested:
            return true;
        case Phase::Starting:
        case Phase::RegisteringLua:
        case Phase::NotifyingRuntime:
        case Phase::NotifyingGl:
            phase_ = Phase::StopRequested;
            return true;
        default:
            return false;
    }
}

void ModuleRegistry::shutdown() {
    if (phase_ == Phase::Idle || request_stop_if_transitioning()) return;
    stop_modules();
}

void ModuleRegistry::stop_modules() {
    const bool failed = phase_ == Phase::Failed;
    phase_ = Phase::Stopping;
    snapshot_->stop();
    frame_tick_ch_ = {};
    // Invalidate old frame handles and dispatch snapshots before any owner
    // releases storage. A normal unsubscribe keeps snapshot delivery semantics.
    events_.clear();
    for (auto it = order_.rbegin(); it != order_.rend(); ++it) {
        auto& entry = modules_[*it];
        entry.stage = ModuleStage::Stopping;
        services_.withdraw_owner(entry.module.get());
        try {
            entry.module->shutdown();
            entry.stage = failed ? ModuleStage::Failed : ModuleStage::Stopped;
        } catch (...) {
            // A broken consumer must not strand any of its providers.
            entry.stage = ModuleStage::Failed;
        }
        entry.required_bindings_total = 0;
        entry.required_bindings_satisfied = 0;
        entry.missing_bindings.clear();
        entry.capability_bindings.clear();
    }
    order_.clear();
    binding_enforcement_active_ = false;
    binding_image_ = nullptr;
    core_facets_ = {};
    unique_required_bindings_ = 0;
    unique_satisfied_bindings_ = 0;
    services_.clear();
    events_.clear();
    phase_ = Phase::Idle;
}

void ModuleRegistry::clear() {
    shutdown();
    if (phase_ != Phase::Idle) return;
    // Assembly can fail after the host provided services but before start().
    snapshot_->stop();
    core_facets_ = {};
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
    const auto graph = snapshot_->load();
    return graph ? graph->active_capabilities : std::vector<std::string>{};
}

bool ModuleRegistry::is_module_active(std::string_view id) const noexcept {
    const auto graph = snapshot_->load();
    return graph && graph->is_module_active(id);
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

// Called only by the lifecycle owner. Never call a module from the publisher
// (including during a reentrant registry update or an extension load).
void ModuleRegistry::rebuild_capability_graph() {
    CapabilityGraph graph;
    graph.binding_enforcement_active = binding_enforcement_active_;
    graph.total_required_bindings = unique_required_bindings_;
    graph.satisfied_required_bindings = unique_satisfied_bindings_;
    graph.binding_coverage_ratio = unique_required_bindings_ == 0 ? 1.0 :
        static_cast<double>(unique_satisfied_bindings_) / static_cast<double>(unique_required_bindings_);
    graph.modules.reserve(order_.size());
    for (size_t idx : order_) {
        const auto& entry = modules_[idx];
        auto& node = graph.modules.emplace_back();
        node.module_id = entry.id;
        node.state = entry.activation_state;
        node.stage = entry.stage;
        node.required_bindings_total = entry.required_bindings_total;
        node.required_bindings_satisfied = entry.required_bindings_satisfied;
        node.missing_bindings = entry.missing_bindings;
        switch (entry.activation_state) {
            case ModuleActivationState::DegradedSafeMode: node.reason = "Skipped in CrashGuard Safe Mode"; break;
            case ModuleActivationState::DegradedMissingBindings:
                node.reason = "Missing required binding(s): " + format_missing_preview(entry.missing_bindings);
                break;
            case ModuleActivationState::DegradedHookFailed: node.reason = "Module hook installation failed"; break;
            case ModuleActivationState::DegradedQuarantined: node.reason = "Quarantined by CrashGuard"; break;
            default:
                if (!entry.ready()) node.reason = entry.hooks_pending() ? "Waiting for GL" : "Waiting for runtime";
                break;
        }

        std::vector<CapabilityRuntimeEvaluation> evaluations;
        if (entry.ready()) {
            evaluations = entry.module->capability_diagnostics();
            if (evaluations.empty()) {
                for (auto& name : entry.module->provided_capabilities()) {
                    evaluations.push_back({std::move(name), true, {}, {}});
                }
            }
        }
        const auto append = [&](const std::string& name, const CapabilityBindingEval* binding) {
            auto& status = node.capability_statuses.emplace_back();
            status.capability = name;
            status.owner_module_id = entry.id;
            status.required_bindings_total = binding ? binding->required_bindings_total : entry.required_bindings_total;
            status.required_bindings_satisfied = binding ? binding->required_bindings_satisfied : entry.required_bindings_satisfied;
            status.missing_bindings = binding ? binding->missing_bindings : entry.missing_bindings;
            status.supported = status.missing_bindings.empty();
            const auto it = std::ranges::find(evaluations, name, &CapabilityRuntimeEvaluation::capability);
            if (it != evaluations.end()) status.supported = status.supported && it->supported;
            status.active = status.supported && entry.ready() && it != evaluations.end() && it->ready;
            if (it != evaluations.end()) status.missing_prerequisites = it->missing_prerequisites;
            if (!status.active) {
                status.reason = node.reason;
                if (!status.missing_bindings.empty()) status.reason = "Missing required binding(s): " + format_missing_preview(status.missing_bindings);
                if (it != evaluations.end() && !it->reason.empty()) {
                    if (!status.reason.empty()) status.reason += "; ";
                    status.reason += it->reason;
                }
                if (status.reason.empty()) status.reason = "Capability unavailable at runtime";
            }
        };
        for (const auto& binding : entry.capability_bindings) append(binding.capability, &binding);
        for (const auto& eval : evaluations) {
            if (!eval.capability.empty() &&
                std::ranges::find(node.capability_statuses, eval.capability, &CapabilityStatus::capability)
                    == node.capability_statuses.end()) append(eval.capability, nullptr);
        }
    }
    snapshot_->submit_modules(std::move(graph));
}

} // namespace ark::runtime
