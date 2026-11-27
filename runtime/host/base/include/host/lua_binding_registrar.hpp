#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "ark_api.h"
#include "host/node_handle.hpp"
#include "host/service_locator.hpp"

struct lua_State;

namespace ark::runtime {

class LuaScriptHost;

/**
 * Access classification for declarative Lua SDK API metadata.
 */
enum class LuaAccessTier : uint8_t {
    Standard = 0,     /* Safe in official / standard mode */
    OfflineOnly = 1,  /* Requires ARK_SANDBOX_OFFLINE (or community policy) */
    Privileged = 2,   /* Requires an explicit manifest capability */
};

/**
 * Thread affinity contract for declarative Lua SDK API metadata.
 */
enum class LuaThreadAffinity : uint8_t {
    Any = 0,
    MainGl = 1,
};

/**
 * Lua API stability tier contract (ADR-003).
 *
 *  - Stable:       Guaranteed backward-compatible across the current loader_api major (1.x).
 *  - Experimental: May change or be removed in minor releases; requires `"experimental_apis": true`
 *                  for Manifest v2 mods targeting frozen 1.x loader_api ranges.
 *  - Deprecated:   Retained for 1.x compatibility; logs a one-time deprecation warning per mod
 *                  and emits `---@deprecated` in generated LuaLS stubs.
 */
enum class LuaApiStability : uint8_t {
    Stable = 0,
    Experimental = 1,
    Deprecated = 2,
};

/**
 * Single declarative Lua function descriptor.
 *
 * Drives runtime registration, optional automatic capability/stability enforcement, runtime
 * introspection (`ark.registry.api_metadata`), LuaLS `---@meta` stub generation, and
 * Markdown API documentation from one authoritative source of truth.
 */
struct LuaFunctionSpec {
    const char* name = nullptr;
    int (*fn)(lua_State*) = nullptr;
    uint32_t required_capability = ARK_CAP_NONE;
    LuaAccessTier tier = LuaAccessTier::Standard;
    LuaThreadAffinity thread = LuaThreadAffinity::MainGl;
    const char* signature = nullptr;
    const char* since = "0.1";
    const char* doc = nullptr;
    bool auto_gate_capability = false;
    LuaApiStability stability = LuaApiStability::Stable;
};

/**
 * Declarative Lua namespace table descriptor (e.g. "vfs", "ui.tree", "" for root `ark`).
 */
struct LuaNamespaceSpec {
    const char* path = nullptr;
    const LuaFunctionSpec* functions = nullptr;
    size_t function_count = 0;
    const char* since = "0.1";
    const char* doc = nullptr;
    LuaApiStability default_stability = LuaApiStability::Stable;
};

/**
 * Owned snapshot returned by runtime introspection APIs.
 */
struct LuaBindingMetaEntry {
    std::string namespace_path;
    std::string name;
    uint32_t required_capability = ARK_CAP_NONE;
    LuaAccessTier tier = LuaAccessTier::Standard;
    LuaThreadAffinity thread = LuaThreadAffinity::MainGl;
    LuaApiStability stability = LuaApiStability::Stable;
    std::string signature;
    std::string since;
    std::string doc;
};

/* Optional scene state contributed by a runtime module before any mods are loaded. */
struct LuaSceneRoleSpec {
    std::function<std::optional<ArkNodeHandle>()> active_root;
    /* Returns zero for an unknown property, or pushes one result. */
    std::function<int(lua_State*, std::string_view member, std::string_view key)> read;
    std::function<bool(bool)> set_native_ui_hidden;
    bool requires_active = false;
};

/* Converts extension hook payloads without introducing domain types into the Lua host. */
struct LuaHookPayloadSpec {
    std::function<void(lua_State*, const void*)> push;
    std::function<void(LuaScriptHost*, int callback_ref, void*)> modify;
    std::function<bool(LuaScriptHost*, int callback_ref, void*)> replace;
};

/**
 * Platform-neutral registration interface passed to `IRuntimeModule::register_lua`.
 *
 * Shares the unified `ServiceLocator` owned by `ModuleRegistry` (eliminating dual service
 * locators and domain-specific registrar fields).
 */
class ILuaBindingRegistrar {
public:
    virtual ~ILuaBindingRegistrar() = default;

    virtual void register_namespace(const LuaNamespaceSpec& spec) = 0;

    using CustomNamespaceHook = std::function<void(lua_State* L, int ark_template_idx)>;
    virtual void register_custom_namespace_hook(std::string_view key, CustomNamespaceHook hook) = 0;

    using PerModAttachHook = std::function<void(lua_State* L, int mod_ark_cache_idx, int identity_ud_idx)>;
    virtual void set_per_mod_scenes_hook(PerModAttachHook hook) = 0;
    virtual void register_scene_role(std::string_view role, LuaSceneRoleSpec spec) = 0;
    virtual void register_hook_payload(std::string_view type_tag, LuaHookPayloadSpec spec) = 0;

    [[nodiscard]] virtual ServiceLocator& services() noexcept = 0;
    [[nodiscard]] virtual const ServiceLocator& services() const noexcept = 0;

    template <typename T>
    void provide_service(T* instance) {
        services().provide(instance);
    }

    template <typename T>
    [[nodiscard]] T* service() const noexcept {
        return services().get<T>();
    }

    void set_flag(std::string_view key, bool value) {
        services().set_flag(key, value);
    }

    [[nodiscard]] bool flag(std::string_view key) const noexcept {
        return services().flag(key);
    }

    [[nodiscard]] virtual std::vector<LuaBindingMetaEntry> list_bindings(
        std::string_view ns_filter = {}) const = 0;
};

inline const char* lua_access_tier_name(LuaAccessTier tier) noexcept {
    switch (tier) {
        case LuaAccessTier::Standard:    return "standard";
        case LuaAccessTier::OfflineOnly: return "offline";
        case LuaAccessTier::Privileged:  return "privileged";
    }
    return "standard";
}

inline const char* lua_thread_affinity_name(LuaThreadAffinity aff) noexcept {
    switch (aff) {
        case LuaThreadAffinity::Any:    return "any";
        case LuaThreadAffinity::MainGl: return "main_gl";
    }
    return "main_gl";
}

inline const char* lua_api_stability_name(LuaApiStability stability) noexcept {
    switch (stability) {
        case LuaApiStability::Stable:       return "stable";
        case LuaApiStability::Experimental: return "experimental";
        case LuaApiStability::Deprecated:   return "deprecated";
    }
    return "stable";
}

inline std::optional<LuaApiStability> parse_lua_api_stability(std::string_view text) noexcept {
    if (text == "stable") return LuaApiStability::Stable;
    if (text == "experimental") return LuaApiStability::Experimental;
    if (text == "deprecated") return LuaApiStability::Deprecated;
    return std::nullopt;
}

} // namespace ark::runtime
