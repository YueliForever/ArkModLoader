#include "script_host/bindings/lua_bind_common.hpp"
#include "script_host/bindings/lua_bindings.hpp"
#include "script_host/lua_json_codec.hpp"

#include "ark/core/activation.hpp"
#include "ark/core/resource_budget.hpp"
#include "hook_service/hook_arbitration_port.hpp"
#include "host/host_diagnostics_port.hpp"
#include "host/net_transport.hpp"
#include "host/registry_port.hpp"

#include <optional>
#include <string>
#include <string_view>

#include "generated/registry_hooks_lua_deps.generated.hpp"

namespace ark::runtime {

using lua_bind::caller_mod_id;
using lua_bind::get_host;
using lua_bind::retain_lua_ref;
using lua_bind::set_string_field;

inline void encode_host_profile_base(lua_State* L, const HostProfile& value);
inline void encode_capability_status(lua_State* L, const CapabilityStatus& value);
inline void encode_module_capability(lua_State* L, const ModuleCapabilityStatus& value);

int lua_registry_host_profile(lua_State* L) {
    auto* host = get_host(L);
    HostProfile p{};
    if (host && registry_hooks_ports(host).registry) {
        p = registry_hooks_ports(host).registry->host_profile();
    } else if (host) {
        p.build_id = host->build_id();
        p.loader_version = host->loader_version();
        p.sandbox_mode = host->sandbox_mode();
    }
    encode_host_profile_base(L, p);
    lua_createtable(L, 0, static_cast<int>(p.module_capabilities.size()));
    for (const auto& mc : p.module_capabilities) {
        encode_module_capability(L, mc);
        lua_createtable(L, 0, static_cast<int>(mc.capability_statuses.size()));
        for (const auto& cs : mc.capability_statuses) {
            encode_capability_status(L, cs);
            lua_setfield(L, -2, cs.capability.c_str());
        }
        lua_setfield(L, -2, "capability_statuses");
        lua_setfield(L, -2, mc.module_id.c_str());
    }
    lua_setfield(L, -2, "module_capabilities");
    lua_createtable(L, 0, static_cast<int>(p.capability_statuses.size()));
    for (const auto& cs : p.capability_statuses) {
        encode_capability_status(L, cs);
        lua_setfield(L, -2, cs.capability.c_str());
    }
    lua_setfield(L, -2, "capability_statuses");
    return 1;
}

namespace {

struct LuaHookStackPayload {
    lua_State* L = nullptr;
    int value_index = 0;
};

enum class StackHook { Observe, Modify, Replace };

bool invoke_stack_hook(LuaScriptHost& host, lua_State* vm, int ref, const LuaHookStackPayload& payload,
                       StackHook operation) {
    lua_rawgeti(payload.L, LUA_REGISTRYINDEX, LUA_RIDX_MAINTHREAD);
    const bool same_registry = lua_tothread(payload.L, -1) == vm;
    lua_pop(payload.L, 1);
    const bool returns_value = operation != StackHook::Observe;
    host.reset_watchdog();
    if (same_registry) {
        lua_rawgeti(payload.L, LUA_REGISTRYINDEX, ref);
        lua_pushvalue(payload.L, payload.value_index);
        if (lua_pcall(payload.L, 1, returns_value ? 1 : 0, 0) != LUA_OK) {
            const char* message = lua_tostring(payload.L, -1);
            host.log(ARK_LOG_ERROR, message ? message : "Lua hook failed");
            lua_pop(payload.L, 1);
            return false;
        }
        if (returns_value) {
            if (operation == StackHook::Replace || !lua_isnil(payload.L, -1)) lua_replace(payload.L, payload.value_index);
            else lua_pop(payload.L, 1);
        }
        return true;
    }

    std::string encoded;
    core::json::JsonVal value;
    if (!lua_bind::encode_json(payload.L, payload.value_index, encoded) ||
        !core::json::MiniJsonParser(encoded).parse(value) || !lua_checkstack(vm, 2)) return false;

    struct Call {
        const core::json::JsonVal& arg;
        int ref;
        StackHook operation;
    } call{value, ref, operation};
    lua_pushcfunction(vm, [](lua_State* state) {
        const auto& call = *static_cast<const Call*>(lua_touserdata(state, 1));
        luaL_checkstack(state, lua_bind::kJsonDecodeStackSlots, "hook payload nesting");
        lua_bind::push_json(state, call.arg, true);
        lua_rawgeti(state, LUA_REGISTRYINDEX, call.ref);
        lua_pushvalue(state, -2);
        const bool returns_value = call.operation != StackHook::Observe;
        lua_call(state, 1, returns_value ? 1 : 0);
        if (call.operation == StackHook::Modify && lua_isnil(state, -1)) lua_pop(state, 1);
        return returns_value ? 1 : 0;
    });
    lua_pushlightuserdata(vm, &call);
    if (lua_pcall(vm, 1, returns_value ? 1 : 0, 0) != LUA_OK) {
        const char* message = lua_tostring(vm, -1);
        host.log(ARK_LOG_ERROR, message ? message : "Lua hook failed");
        lua_pop(vm, 1);
        return false;
    }
    if (!returns_value) return true;
    encoded.clear();
    const bool converted = lua_bind::encode_json(vm, -1, encoded) && core::json::MiniJsonParser(encoded).parse(value);
    lua_pop(vm, 1);
    if (!converted || !lua_checkstack(payload.L, 2)) return false;
    // The caller has a separate Lua error stack. An allocation failure there
    // must return through the hook executor's scope before control goes back.
    lua_pushcfunction(payload.L, [](lua_State* state) {
        const auto* json = static_cast<const core::json::JsonVal*>(lua_touserdata(state, 1));
        luaL_checkstack(state, lua_bind::kJsonDecodeStackSlots, "hook result nesting");
        lua_bind::push_json(state, *json, true);
        return 1;
    });
    lua_pushlightuserdata(payload.L, &value);
    if (lua_pcall(payload.L, 1, 1, 0) != LUA_OK) {
        lua_pop(payload.L, 1);
        return false;
    }
    lua_replace(payload.L, payload.value_index);
    return true;
}

template <typename Fn>
auto run_in_hook_vm(LuaScriptHost* host, const std::shared_ptr<lua_bind::LuaRefGuard>& ref,
                    const std::string& mod_id, const char* phase, const HookPayload* payload, Fn&& fn) {
    using R = std::invoke_result_t<Fn, lua_State*, LuaScriptHost::ScopedModExecution&>;
    if (ref->vm_token.expired()) {
        if constexpr (!std::is_void_v<R>) return R{}; else return;
    }
    std::lock_guard lock(host->vm_mutex());
    LuaScriptHost::ScopedVm selected(*host, ref->vm_token.lock());
    if (!selected.state()) {
        if constexpr (!std::is_void_v<R>) return R{}; else return;
    }
    LuaScriptHost::ScopedModExecution exec(host, mod_id, phase, false);
    // A stack hook needs its original caller indices and protects both Lua
    // stacks in invoke_stack_hook. Typed adapters also allocate before calling.
    if (payload && payload->type_tag == "lua_stack" && payload->data) return fn(selected.state(), exec);
    bool result = false;
    std::string error;
    if (!lua_bind::protected_invoke(selected.state(), [&](lua_State* state) {
            if constexpr (std::is_void_v<R>) fn(state, exec);
            else result = fn(state, exec);
        }, &error)) {
        exec.mark_error();
        host->log(ARK_LOG_ERROR, std::string(phase) + ": " + error);
    }
    if constexpr (!std::is_void_v<R>) return result;
}

} // namespace

int lua_hooks_observe(lua_State* L) {
    auto* host = get_host(L);
    const char* point_id = luaL_checkstring(L, 1);
    luaL_checktype(L, 2, LUA_TFUNCTION);
    const int32_t prio = static_cast<int32_t>(luaL_optinteger(L, 3, 0));
    if (!host || !registry_hooks_ports(host).hook_arbitration) {
        lua_pushnil(L); lua_pushliteral(L, "HookArbitrationService unavailable"); return 2;
    }
    auto ref = retain_lua_ref(L, host, 2);
    const std::string mod_id = caller_mod_id(L);
    std::string err;
    const HookHandle handle = registry_hooks_ports(host).hook_arbitration->add_observer(
        point_id, mod_id, prio,
        [host, ref, mod_id](const HookPayload& payload) {
            run_in_hook_vm(host, ref, mod_id, "lua.hooks.observe", &payload, [&](lua_State* vm, auto& exec) {
                if (payload.type_tag == "lua_stack" && payload.data) {
                    if (!invoke_stack_hook(*host, vm, ref->ref, *static_cast<const LuaHookStackPayload*>(payload.data),
                                           StackHook::Observe)) exec.mark_error();
                    return;
                }
                lua_rawgeti(vm, LUA_REGISTRYINDEX, ref->ref);
                if (const auto adapter = host->find_hook_payload(payload.type_tag); payload.data && adapter && adapter->push)
                    adapter->push(vm, payload.data);
                else
                    lua_pushnil(vm);
                host->reset_watchdog();
                if (lua_pcall(vm, 1, 0, 0) != LUA_OK) {
                    exec.mark_error();
                    const char* emsg = lua_tostring(vm, -1);
                    host->log(ARK_LOG_ERROR, std::string("ark.hooks observer error: ") + (emsg ? emsg : ""));
                    lua_pop(vm, 1);
                }
            });
        },
        &err);
    if (handle == kInvalidHookHandle) { lua_pushnil(L); lua_pushlstring(L, err.data(), err.size()); return 2; }
    lua_pushinteger(L, static_cast<lua_Integer>(handle));
    return 1;
}

int lua_hooks_modify(lua_State* L) {
    auto* host = get_host(L);
    const char* point_id = luaL_checkstring(L, 1);
    luaL_checktype(L, 2, LUA_TFUNCTION);
    const int32_t prio = static_cast<int32_t>(luaL_optinteger(L, 3, 0));
    if (!host || !registry_hooks_ports(host).hook_arbitration) {
        lua_pushnil(L); lua_pushliteral(L, "HookArbitrationService unavailable"); return 2;
    }
    auto ref = retain_lua_ref(L, host, 2);
    const std::string mod_id = caller_mod_id(L);
    std::string err;
    const HookHandle handle = registry_hooks_ports(host).hook_arbitration->add_modifier(
        point_id, mod_id, prio,
        [host, ref, mod_id](HookPayload& payload) {
            run_in_hook_vm(host, ref, mod_id, "lua.hooks.modify", &payload, [&](lua_State* vm, auto& exec) {
                if (payload.type_tag == "lua_stack" && payload.data) {
                    if (!invoke_stack_hook(*host, vm, ref->ref, *static_cast<const LuaHookStackPayload*>(payload.data),
                                           StackHook::Modify)) exec.mark_error();
                } else if (const auto adapter = host->find_hook_payload(payload.type_tag);
                           payload.data && adapter && adapter->modify) {
                    adapter->modify(host, ref->ref, payload.data);
                }
            });
        },
        &err);
    if (handle == kInvalidHookHandle) { lua_pushnil(L); lua_pushlstring(L, err.data(), err.size()); return 2; }
    lua_pushinteger(L, static_cast<lua_Integer>(handle));
    return 1;
}

int lua_hooks_claim_replace(lua_State* L) {
    auto* host = get_host(L);
    const char* point_id = luaL_checkstring(L, 1);
    luaL_checktype(L, 2, LUA_TFUNCTION);

    ClaimOptions opts;
    std::shared_ptr<lua_bind::LuaRefGuard> release_ref;
    if (lua_istable(L, 3)) {
        opts.priority = lua_bind::int_field(L, 3, "priority", opts.priority);
        if (lua_bind::string_field(L, 3, "conflict") == "priority") opts.conflict_policy = HookConflictPolicy::Priority;
        opts.reason = lua_bind::string_field(L, 3, "reason");
        lua_getfield(L, 3, "on_release");
        if (lua_isfunction(L, -1) && host) {
            release_ref = std::make_shared<lua_bind::LuaRefGuard>(host->vm_token(), luaL_ref(L, LUA_REGISTRYINDEX));
        } else {
            lua_pop(L, 1);
        }
    }

    if (!host || !registry_hooks_ports(host).hook_arbitration) {
        lua_createtable(L, 0, 2);
        lua_pushboolean(L, 0); lua_setfield(L, -2, "ok");
        lua_pushliteral(L, "HookArbitrationService unavailable"); lua_setfield(L, -2, "reason");
        return 1;
    }

    auto fn_ref = retain_lua_ref(L, host, 2);
    const std::string mod_id = caller_mod_id(L);
    HookReleaseFn on_release_cb;
    if (release_ref) {
        on_release_cb = [host, release_ref, mod_id](std::string_view reason) {
            run_in_hook_vm(host, release_ref, mod_id, "lua.hooks.on_release", nullptr, [&](lua_State* vm, auto& exec) {
                lua_rawgeti(vm, LUA_REGISTRYINDEX, release_ref->ref);
                lua_pushlstring(vm, reason.data(), reason.size());
                host->reset_watchdog();
                if (lua_pcall(vm, 1, 0, 0) != LUA_OK) {
                    exec.mark_error();
                    const char* emsg = lua_tostring(vm, -1);
                    host->log(ARK_LOG_ERROR, std::string("ark.hooks on_release error: ") + (emsg ? emsg : ""));
                    lua_pop(vm, 1);
                }
            });
        };
    }

    const auto res = registry_hooks_ports(host).hook_arbitration->claim_replace(
        point_id, mod_id, std::move(opts),
        [host, fn_ref, mod_id](HookPayload& payload) -> bool {
            return run_in_hook_vm(host, fn_ref, mod_id, "lua.hooks.replace", &payload, [&](lua_State* vm, auto& exec) -> bool {
                if (payload.type_tag == "lua_stack" && payload.data) {
                    const bool invoked = invoke_stack_hook(*host, vm, fn_ref->ref,
                                                           *static_cast<const LuaHookStackPayload*>(payload.data),
                                                           StackHook::Replace);
                    if (!invoked) exec.mark_error();
                    return invoked;
                }
                const auto adapter = host->find_hook_payload(payload.type_tag);
                return payload.data && adapter && adapter->replace && adapter->replace(host, fn_ref->ref, payload.data);
            });
        },
        std::move(on_release_cb));

    lua_createtable(L, 0, 5);
    lua_pushboolean(L, res.ok ? 1 : 0); lua_setfield(L, -2, "ok");
    lua_pushinteger(L, static_cast<lua_Integer>(res.handle)); lua_setfield(L, -2, "handle");
    set_string_field(L, "active_owner", res.active_owner);
    set_string_field(L, "superseded_owner", res.superseded_owner);
    set_string_field(L, "reason", res.reason);
    return 1;
}

int lua_hooks_dispatch_observers(lua_State* L) {
    auto* host = get_host(L);
    const char* point_id = luaL_checkstring(L, 1);
    if (!host || !registry_hooks_ports(host).hook_arbitration) {
        lua_pushinteger(L, 0);
        return 1;
    }
    if (lua_gettop(L) < 2) lua_pushnil(L);
    LuaHookStackPayload lp{L, 2};
    HookPayload payload{"lua_stack", &lp};
    lua_pushinteger(L, static_cast<lua_Integer>(registry_hooks_ports(host).hook_arbitration->dispatch_observers(point_id, payload)));
    return 1;
}

int lua_hooks_run_modifiers(lua_State* L) {
    auto* host = get_host(L);
    const char* point_id = luaL_checkstring(L, 1);
    if (lua_gettop(L) < 2) lua_pushnil(L);
    size_t count = 0;
    if (host && registry_hooks_ports(host).hook_arbitration) {
        LuaHookStackPayload lp{L, 2};
        HookPayload payload{"lua_stack", &lp};
        count = registry_hooks_ports(host).hook_arbitration->run_modifiers(point_id, payload);
    }
    lua_pushvalue(L, 2);
    lua_pushinteger(L, static_cast<lua_Integer>(count));
    return 2;
}

int lua_hooks_invoke_replacement(lua_State* L) {
    auto* host = get_host(L);
    const char* point_id = luaL_checkstring(L, 1);
    if (lua_gettop(L) < 2) lua_pushnil(L);
    bool handled = false;
    if (host && registry_hooks_ports(host).hook_arbitration) {
        LuaHookStackPayload lp{L, 2};
        HookPayload payload{"lua_stack", &lp};
        handled = registry_hooks_ports(host).hook_arbitration->invoke_replacement(point_id, payload);
    }
    lua_pushboolean(L, handled ? 1 : 0);
    lua_pushvalue(L, 2);
    return 2;
}

int lua_registry_api_metadata(lua_State* L) {
    auto* host = get_host(L);
    const char* ns_filter = luaL_optstring(L, 1, "");
    const char* stab_filter_raw = luaL_optstring(L, 2, "");
    std::optional<LuaApiStability> stab_filter;
    if (stab_filter_raw && stab_filter_raw[0] != '\0') {
        stab_filter = parse_lua_api_stability(stab_filter_raw);
        if (!stab_filter) {
            lua_pushnil(L);
            lua_pushliteral(L, "invalid stability filter (expected 'stable', 'experimental', or 'deprecated')");
            return 2;
        }
    }
    lua_newtable(L);
    if (!host) return 1;
    const auto entries = host->list_bindings(ns_filter ? std::string_view(ns_filter) : std::string_view{});
    lua_Integer out_idx = 1;
    for (const auto& e : entries) {
        if (stab_filter && e.stability != *stab_filter) continue;
        lua_createtable(L, 0, 10);
        set_string_field(L, "namespace", e.namespace_path);
        set_string_field(L, "name", e.name);
        const std::string full = e.namespace_path.empty() ? ("ark." + e.name) : ("ark." + e.namespace_path + "." + e.name);
        set_string_field(L, "full_name", full);
        lua_pushinteger(L, static_cast<lua_Integer>(e.required_capability)); lua_setfield(L, -2, "capability");
        lua_pushstring(L, lua_access_tier_name(e.tier));       lua_setfield(L, -2, "tier");
        lua_pushstring(L, lua_thread_affinity_name(e.thread)); lua_setfield(L, -2, "thread");
        lua_pushstring(L, lua_api_stability_name(e.stability)); lua_setfield(L, -2, "stability");
        set_string_field(L, "signature", e.signature);
        set_string_field(L, "since", e.since);
        set_string_field(L, "doc", e.doc);
        lua_rawseti(L, -2, out_idx++);
    }
    return 1;
}

int lua_registry_resource_budget(lua_State* L) {
    using ark::core::BudgetBucket;
    using ark::core::BudgetCounterSnapshot;
    using ark::core::ExecutionPosture;

    static constexpr std::array<std::pair<BudgetBucket, const char*>, ark::core::kBudgetBucketCount> kBucketNames = {{
        {BudgetBucket::LuaVmBytes, "lua_vm_bytes"},
        {BudgetBucket::WasmVmBytes, "wasm_vm_bytes"},
        {BudgetBucket::UiNodes, "ui_nodes"},
        {BudgetBucket::UiOverlays, "ui_overlays"},
        {BudgetBucket::MountsAndSubscriptions, "mounts_and_subscriptions"},
        {BudgetBucket::TextureBytes, "texture_bytes"},
        {BudgetBucket::AudioWaveformBytes, "audio_waveform_bytes"},
        {BudgetBucket::AudioWaveformItems, "audio_waveform_items"},
        {BudgetBucket::AudioPreloadSfx, "audio_preload_sfx"},
        {BudgetBucket::MainQueueTasks, "main_queue_tasks"},
        {BudgetBucket::AsyncRequests, "async_requests"},
        {BudgetBucket::WebViewSessions, "webview_sessions"},
        {BudgetBucket::WebViewVirtualBytes, "webview_virtual_bytes"},
        {BudgetBucket::StorageBytes, "storage_bytes"},
        {BudgetBucket::StorageFiles, "storage_files"},
        {BudgetBucket::CallbackRefs, "callback_refs"},
        {BudgetBucket::PlatformWorkerTasks, "platform_worker_tasks"},
        {BudgetBucket::StoreWatches, "store_watches"},
    }};

    auto push_buckets = [&](const std::array<BudgetCounterSnapshot, ark::core::kBudgetBucketCount>& buckets) {
        lua_createtable(L, 0, static_cast<int>(kBucketNames.size()));
        for (const auto& [b, name] : kBucketNames) {
            const auto& c = buckets[static_cast<size_t>(b)];
            lua_createtable(L, 0, 4);
            lua_pushinteger(L, static_cast<lua_Integer>(c.current));
            lua_setfield(L, -2, "current");
            lua_pushinteger(L, static_cast<lua_Integer>(c.peak));
            lua_setfield(L, -2, "peak");
            lua_pushinteger(L, static_cast<lua_Integer>(c.limit));
            lua_setfield(L, -2, "limit");
            lua_pushinteger(L, static_cast<lua_Integer>(c.rejections));
            lua_setfield(L, -2, "rejections");
            lua_setfield(L, -2, name);
        }
    };

    auto posture_str = [](ExecutionPosture p) noexcept -> const char* {
        switch (p) {
            case ExecutionPosture::Active: return "active";
            case ExecutionPosture::Throttled: return "throttled";
            case ExecutionPosture::Paused: return "paused";
        }
        return "active";
    };

    lua_createtable(L, 0, 2);

    const auto& owner = ark::core::current_owner();
    const auto inst = owner ? owner->budget_snapshot() : ark::core::InstanceBudgetSnapshot{};
    lua_createtable(L, 0, 7);
    set_string_field(L, "mod_id", inst.mod_id);
    lua_pushinteger(L, static_cast<lua_Integer>(inst.instance_id));
    lua_setfield(L, -2, "instance_id");
    lua_pushstring(L, posture_str(inst.posture));
    lua_setfield(L, -2, "posture");
    lua_pushinteger(L, static_cast<lua_Integer>(inst.strikes));
    lua_setfield(L, -2, "strikes");
    lua_pushinteger(L, static_cast<lua_Integer>(inst.throttle_divisor));
    lua_setfield(L, -2, "throttle_divisor");
    set_string_field(L, "last_reject", ark::core::budget_reject_code_name(inst.last_reject));
    push_buckets(inst.buckets);
    lua_setfield(L, -2, "buckets");
    lua_setfield(L, -2, "instance");

    const auto glob = ark::core::GlobalResourceBudget::instance().snapshot();
    lua_createtable(L, 0, 5);
    lua_pushinteger(L, static_cast<lua_Integer>(glob.total_throttled_events));
    lua_setfield(L, -2, "total_throttled_events");
    lua_pushinteger(L, static_cast<lua_Integer>(glob.total_paused_events));
    lua_setfield(L, -2, "total_paused_events");
    lua_pushboolean(L, glob.native_heap_unbounded_caveat ? 1 : 0);
    lua_setfield(L, -2, "native_heap_unbounded_caveat");
    lua_pushliteral(L,
                    "Tiered budgets govern Script VM allocators, host-proxied mod resources, texture/audio caches, "
                    "and queues/files/callbacks. Arbitrary in-process native heap allocations (malloc/new/mmap) "
                    "by native C/C++ plugins are outside host budget enforcement.");
    lua_setfield(L, -2, "native_heap_boundary");
    push_buckets(glob.buckets);
    lua_setfield(L, -2, "buckets");
    lua_setfield(L, -2, "global");
    return 1;
}

int lua_registry_diagnostics_snapshot(lua_State* L) {
    auto* host = get_host(L);
    bool shareable_redacted = !core::is_manager();
    if (core::is_manager() && lua_istable(L, 1)) {
        lua_getfield(L, 1, "shareable");
        if (lua_isboolean(L, -1)) {
            shareable_redacted = lua_toboolean(L, -1) != 0;
        }
        lua_pop(L, 1);
    }
    auto* diag = host ? registry_hooks_ports(host).host_diagnostics : nullptr;
    if (!diag) {
        lua_createtable(L, 0, 4);
        lua_pushinteger(L, 1); lua_setfield(L, -2, "schema_version");
        lua_pushboolean(L, shareable_redacted ? 1 : 0); lua_setfield(L, -2, "shareable_redacted");
        lua_pushboolean(L, 0); lua_setfield(L, -2, "truncated");
        lua_pushinteger(L, static_cast<lua_Integer>(IHostDiagnosticsPort::kMaxJsonBytes));
        lua_setfield(L, -2, "max_json_bytes");
        return 1;
    }
    const auto snap = diag->collect_snapshot(shareable_redacted);
    luaL_checkstack(L, lua_bind::kJsonDecodeStackSlots, "diagnostics snapshot depth");
    lua_bind::push_json(L, snap, true);
    return 1;
}

#include "generated/idl_registry_hooks_lua_bind.generated.hpp"

namespace lua_bind {

void register_registry(ILuaBindingRegistrar& reg) {
    bind_registry_hooks_ports(reg);
    idl_register_registry(reg);
}

void register_hooks(ILuaBindingRegistrar& reg) {
    bind_registry_hooks_ports(reg);
    idl_register_hooks(reg);
}

} // namespace lua_bind

} // namespace ark::runtime
