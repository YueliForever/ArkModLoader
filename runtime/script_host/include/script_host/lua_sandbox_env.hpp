#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "host/lua_binding_registrar.hpp"

struct lua_State;

namespace ark::runtime {

class LuaScriptHost;

/**
 * Cohesive per-mod Lua sandbox & binding environment:
 *  - Owns per-mod isolated `_ENV` tables, lazy read-only `ark` proxy caches,
 *    C-closure upvalue identity records, and the shared `ark` template registry ref.
 *  - Owns declarative `LuaNamespaceSpec` storage, custom namespace hooks,
 *    capability/stability gates, and hook payload codecs.
 */
class LuaSandboxEnv {
public:
    using CustomNamespaceHook = ILuaBindingRegistrar::CustomNamespaceHook;

    static constexpr const char* kGatedFnMarkerMetaName = "ark.gated_fn_marker";

    static int lua_mod_identity_gc(lua_State* L);
    static int lua_capability_gate_trampoline(lua_State* L);

    /* Template lifecycle (caller holds VM mutex) */
    void init_template_locked(lua_State* L, bool system, const std::function<void()>& replay_native_namespaces);
    void reset_for_vm_close_locked();
    void forget_vm_locked(lua_State* L);
    void materialize_top_key_locked(lua_State* L, std::string_view top_key);
    void materialize_all_namespaces_locked(lua_State* L);

    /* Per-mod environment & isolation (caller holds VM mutex) */
    int ensure_mod_env_locked(lua_State* L,
                              LuaScriptHost* host,
                              const std::string& mod_id,
                              int32_t priority);
    void remove_mod_locked(lua_State* L, std::string_view mod_id);
    void invalidate_mod_ark_cache_locked(lua_State* L, std::string_view top_key);
    [[nodiscard]] size_t mod_env_count_locked() const noexcept { return mod_envs_.size(); }
    [[nodiscard]] int ark_template_ref(lua_State* L) const noexcept;

    /* Declarative namespaces & hooks (caller holds VM mutex) */
    void register_namespace_locked(lua_State* L, const LuaNamespaceSpec& spec);
    void register_custom_namespace_hook_locked(lua_State* L,
                                               std::string_view key,
                                               CustomNamespaceHook hook);
    [[nodiscard]] bool has_builtin_namespace_locked(std::string_view path) const;
    void append_builtin_bindings_locked(std::string_view ns_filter,
                                        std::vector<LuaBindingMetaEntry>& out) const;

    /* Hook payload codecs (caller holds VM mutex) */
    void register_hook_payload_locked(std::string_view type_tag, LuaHookPayloadSpec spec);
    void unregister_hook_payload_locked(std::string_view type_tag);
    [[nodiscard]] const LuaHookPayloadSpec* find_hook_payload_locked(std::string_view type_tag) const;

    [[nodiscard]] bool record_deprecated_warning_locked(std::string_view mod_id,
                                                        std::string_view full_api_name);
    [[nodiscard]] size_t deprecated_warning_count_locked() const noexcept { return deprecated_warned_.size(); }

private:
    struct OwnedFunctionSpec {
        std::string namespace_path;
        std::string name;
        std::string full_name;
        std::string signature;
        std::string since;
        std::string doc;
        LuaFunctionSpec spec{};
    };

    struct OwnedNamespaceRecord {
        std::string path;
        std::string since;
        std::string doc;
        std::vector<const OwnedFunctionSpec*> functions;
    };

    struct ModEnvRecord {
        lua_State* state = nullptr;
        int env_ref = -2; /* LUA_NOREF */
        int ark_cache_ref = -2; /* LUA_NOREF: per-mod lazy `ark` proxy cache */
        std::shared_ptr<void> identity_handle; /* owns lua_bind::ModIdentity */
        int32_t* priority_slot = nullptr;      /* points into identity_handle->priority */
    };

    void apply_namespace_to_template_locked(lua_State* L, const OwnedNamespaceRecord& ns);
    [[nodiscard]] bool has_top_level_namespace_locked(std::string_view key) const;
    void run_custom_hooks_for_key_locked(lua_State* L, std::string_view key);

    lua_State* system_vm_ = nullptr;
    std::unordered_map<lua_State*, int> ark_templates_;
    std::unordered_map<lua_State*, std::unordered_set<std::string>> materialized_top_keys_;
    std::unordered_set<lua_State*> all_materialized_;
    std::deque<OwnedFunctionSpec> owned_fn_specs_;
    std::vector<OwnedNamespaceRecord> registered_namespaces_;
    std::vector<std::pair<std::string, CustomNamespaceHook>> custom_namespace_hooks_;
    std::vector<std::pair<std::string, LuaHookPayloadSpec>> hook_payloads_;
    std::unordered_map<std::string, ModEnvRecord> mod_envs_;
    std::unordered_set<std::string> deprecated_warned_;
};

} // namespace ark::runtime
