#include "host/runtime_host.hpp"

#include "game/resolved_bindings.hpp"
#include "song_select_service/world_play_policy.hpp"

namespace ark::runtime {

void RuntimeHost::submit_host_capabilities(bool isolation_inline) {
    std::vector<CapabilityStatus> facts;
    const auto offer = [&](const char* name, bool supported, bool ready) {
        auto& status = facts.emplace_back();
        status.owner_module_id = "host";
        status.capability = name;
        status.supported = supported;
        status.active = supported && ready;
        if (!supported) status.reason = "Unavailable on this platform or build";
        else if (!ready) status.reason = runtime_ctx_.safe_mode ? "Safe mode" : "Provider not ready";
    };
    offer("runtime_host_modules", modules_.module_count() != 0, modules_.is_started());
    offer("main_thread_dispatcher", main_thread_ != nullptr, main_thread_ != nullptr);
    offer("runtime_binding_profiles", image_raw_ != nullptr, binding_profile() != nullptr);
    offer("mod_interop", loader_ != nullptr, loader_->host_api().import_mod_api != nullptr);
    offer("native_plugins", runtime_ctx_.native_plugins_available, !runtime_ctx_.safe_mode);
    const auto* backend = loader_->hook_backend();
    const bool inline_supported = runtime_ctx_.inline_hooks_available ||
        (backend && backend->supports_strategy(core::HookStrategy::InlineCode));
    offer("native_hook_inline", inline_supported, runtime_ctx_.inline_hooks_available);
    offer("inline_hooks", inline_supported, runtime_ctx_.inline_hooks_available);
    const bool slots = backend && (backend->supports_strategy(core::HookStrategy::VTableSlot) ||
                                   backend->supports_strategy(core::HookStrategy::ShadowVTable));
    offer("native_hook_chain", inline_supported || slots,
          (runtime_ctx_.inline_hooks_available || slots) && !runtime_ctx_.safe_mode);
    modules_.capability_snapshot()->submit_host(std::move(facts),
        [isolation_inline, verified = runtime_ctx_.bindings && runtime_ctx_.bindings->verified_layout](const CapabilityGraph& graph) {
            return evaluate_world_play(graph, isolation_inline, verified);
        });
}

} // namespace ark::runtime
