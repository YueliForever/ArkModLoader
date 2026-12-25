#include "script_host/lua_script_host.hpp"
#include "script_host/bindings/lua_bind_common.hpp"

#include "ark/core/fs_utf8.hpp"

#include <algorithm>
#include <array>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <utility>

#include "lauxlib.h"
#include "lua.h"

namespace ark::runtime {
namespace {
constexpr size_t kMib = 1024u * 1024u;
constexpr size_t kSystemMemory = 16 * kMib;
constexpr std::string_view kManagerId = "ark.mod_manager";
}

void LuaScriptHost::set_embedded_manager_reader(EmbeddedScriptReader reader) {
    std::lock_guard lock(vm_mutex());
    embedded_manager_reader_ = reader;
}

LuaScriptHost::EmbeddedScriptReader LuaScriptHost::embedded_manager_reader() const {
    std::lock_guard lock(vm_mutex());
    if (!core::is_manager() || !system_vm_->token() ||
        system_vm_->token()->owner != core::current_owner()) return nullptr;
    return embedded_manager_reader_;
}

LuaScriptHost::LuaScriptHost(ScriptHostConfig config)
    : config_(std::move(config)),
      user_budget_(std::make_shared<LuaVmCore::MemoryBudget>()),
      system_vm_(std::make_shared<LuaVmCore>(kSystemMemory)) {
    std::lock_guard lock(vm_mutex());
    set_memory_limit_bytes(config_.max_vm_memory_bytes);
    init_vm_locked(*system_vm_);
}

LuaScriptHost::~LuaScriptHost() {
    std::lock_guard lock(vm_mutex());
    error_cb_ = {};
    revoke_all_locked();
    revoke_projections();
    sandbox_.reset_for_vm_close_locked();
    native_bridge_.clear_callbacks_on_vm_reset_locked();
    events_.clear_all_locked();
    debug_.reset_runtime_state_locked();
    user_vms_.clear();
    system_vm_->close_vm_locked();
}

bool LuaScriptHost::calls_drained() const {
    // A recursive try_lock also succeeds from inside the current Lua call.
    std::unique_lock lock(vm_mutex(), std::try_to_lock);
    return lock.owns_lock() && !selected_vm_ &&
           std::all_of(activations_.begin(), activations_.end(),
                       [](const auto& entry) { return entry.second.owner->drained(); });
}

bool LuaScriptHost::init_vm_locked(LuaVmCore& core) {
    static constexpr std::array<const char*, 2> kLockedMetas = {
        LuaSandboxEnv::kGatedFnMarkerMetaName,
        NativeLuaBridgeAdapter::kNativeLuaFnMarkerMetaName,
    };
    lua_State* L = core.open_vm_locked(
        this, kLockedMetas.data(), kLockedMetas.size(), &LuaSandboxEnv::lua_mod_identity_gc);
    if (!L) return false;

    auto* previous = std::exchange(selected_vm_, &core);
    lua_pushcfunction(L, [](lua_State* state) {
        auto* host = static_cast<LuaScriptHost*>(lua_touserdata(state, 1));
        host->sandbox_.init_template_locked(state, host->selected_vm_ == host->system_vm_.get(), [host, state]() {
            host->native_bridge_.replay_namespaces_to_template_locked(state, host->sandbox_.ark_template_ref(state));
        });
        return 0;
    });
    lua_pushlightuserdata(L, this);
    const int status = lua_pcall(L, 1, 0, 0);
    selected_vm_ = previous;
    if (status == LUA_OK) return true;
    sandbox_.forget_vm_locked(L);
    core.close_vm_locked();
    return false;
}

LuaScriptHost::Activation* LuaScriptHost::configure_locked(std::string_view mod_id) {
    if (mod_id.empty()) return nullptr;
    auto issuer = core::current_owner();
    if (issuer && (!issuer->active() || issuer->backend != core::Backend::Lua ||
                   issuer->mod_id != mod_id || issuer->memory_limit_mib == 0 ||
                   (mod_id == kManagerId) != core::is_manager())) return nullptr;
    const std::string key(mod_id);
    if (const auto it = activations_.find(key); it != activations_.end()) {
        if (!it->second.owner->active() || (issuer && issuer != it->second.owner)) return nullptr;
        return &it->second;
    }
    // While revoking, the activation index is detached before individual
    // callbacks complete. A reentrant load must not reuse a retiring VM.
    if (user_vms_.contains(key) || (mod_id == kManagerId && system_vm_->token() && system_vm_->token()->owner)) {
        return nullptr;
    }
    // Standalone embeds can start scripts without a package manager. A fresh
    // registry still needs a new identity and starts without permissions.
    if (!issuer) {
        core::ModManifest manifest;
        manifest.id = key;
        manifest.manifest_version = 2;
        // Only trusted provisioning can create the system VM activation. A
        // standalone script name cannot mint a manager token.
        if (mod_id == kManagerId) return nullptr;
        issuer = core::issue_owner(manifest, core::Backend::Lua);
        if (!issuer) return nullptr;
    }
    Activation activation{issuer, {}, issuer->capability_ids,
                          issuer->experimental_apis, issuer->memory_limit_mib};
    return &activations_.emplace(key, std::move(activation)).first->second;
}

const LuaScriptHost::Activation* LuaScriptHost::grant_locked(std::string_view mod_id) const {
    const auto it = activations_.find(mod_id);
    if (it == activations_.end() || !it->second.owner->active()) return nullptr;
    if (core::current_owner() && !core::same_owner(it->second.owner)) return nullptr;
    return &it->second;
}

std::shared_ptr<LuaVmCore> LuaScriptHost::find_vm_locked(std::string_view mod_id, bool create) {
    const auto* activation = create ? configure_locked(mod_id) : nullptr;
    if (create && !activation) return {};
    if (mod_id == kManagerId) {
        if (activation && system_vm_->token() && !system_vm_->token()->owner) {
            system_vm_->token()->owner = activation->owner;
            system_vm_->bind_budget_ledger(activation->owner->budget_shared());
        }
        return system_vm_;
    }
    if (const auto it = user_vms_.find(mod_id); it != user_vms_.end()) return it->second;
    if (!activation) return {};
    auto vm = std::make_shared<LuaVmCore>(activation->memory_mib * kMib, user_budget_);
    if (!init_vm_locked(*vm)) return {};
    vm->token()->owner = activation->owner;
    vm->bind_budget_ledger(activation->owner->budget_shared());
    user_vms_.emplace(std::string(mod_id), vm);
    return vm;
}

std::shared_ptr<LuaVmCore> LuaScriptHost::find_vm_locked(const std::shared_ptr<LuaVmToken>& token) {
    if (!token || !token->owner || !token->owner->active()) return {};
    auto vm = find_vm_locked(token->owner->mod_id, false);
    return vm && vm->token() == token ? vm : nullptr;
}

LuaScriptHost::ScopedVm::ScopedVm(LuaScriptHost& host, std::string_view mod_id, bool create)
    : ScopedVm(host, create || host.grant_locked(mod_id)
                        ? host.find_vm_locked(mod_id, create)
                        : std::shared_ptr<LuaVmCore>{}) {}

LuaScriptHost::ScopedVm::ScopedVm(LuaScriptHost& host, const std::shared_ptr<LuaVmToken>& token)
    : ScopedVm(host, host.find_vm_locked(token)) {}

LuaScriptHost::ScopedVm::ScopedVm(LuaScriptHost& host, std::shared_ptr<LuaVmCore> vm)
    : host_(host), previous_(host.selected_vm_), current_(std::move(vm)),
      scope_(current_ && current_->token() ? current_->token()->owner : core::current_owner()) {
    if (!current_ || !current_->token() || !current_->token()->owner || !scope_.entered()) {
        current_.reset();
        return;
    }
    host_.selected_vm_ = current_.get();
    ++current_->token()->selections;
    if (auto* L = current_->state()) current_->token()->drain_locked(L);
}

LuaScriptHost::ScopedVm::~ScopedVm() {
    if (!current_) return;
    auto& token = *current_->token();
    if (--token.selections == 0 && token.remove_on_return) {
        // The host may already have bound a replacement to this name.
        // Release only the registry still pinned by this invocation.
        token.owner->revoke();
        host_.native_bridge_.prune_callbacks_for_caller_locked(current_->state(), current_->token());
    }
    host_.selected_vm_ = previous_;
}

void LuaScriptHost::for_each_vm_state_locked(const std::function<void(lua_State*)>& visit) {
    if (auto* L = system_vm_->state()) visit(L);
    for (const auto& [_, vm] : user_vms_) {
        if (auto* L = vm->state()) visit(L);
    }
}

void LuaScriptHost::log(ArkLogLevel level, std::string_view msg) const {
    if (config_.logger) {
        config_.logger->log(level, "LuaHost", msg);
    }
}

/* --------------------------------------------------------------------------
 * ILuaBindingRegistrar
 * -------------------------------------------------------------------------- */

void LuaScriptHost::register_namespace(const LuaNamespaceSpec& spec) {
    std::lock_guard lock(vm_mutex());
    sandbox_.register_namespace_locked(vm().state(), spec);
}

void LuaScriptHost::register_custom_namespace_hook(std::string_view key, CustomNamespaceHook hook) {
    std::lock_guard lock(vm_mutex());
    sandbox_.register_custom_namespace_hook_locked(vm().state(), key, std::move(hook));
}

void LuaScriptHost::register_hook_payload(std::string_view type_tag, LuaHookPayloadSpec spec) {
    std::lock_guard lock(vm_mutex());
    sandbox_.register_hook_payload_locked(type_tag, std::move(spec));
}

std::optional<LuaHookPayloadSpec> LuaScriptHost::find_hook_payload(std::string_view type_tag) const {
    std::lock_guard lock(vm_mutex());
    const auto* payload = sandbox_.find_hook_payload_locked(type_tag);
    if (!payload) return std::nullopt;
    return *payload;
}

ServiceLocator& LuaScriptHost::services() noexcept {
    return config_.services ? *config_.services : owned_services_;
}

const ServiceLocator& LuaScriptHost::services() const noexcept {
    return config_.services ? *config_.services : owned_services_;
}

std::vector<LuaBindingMetaEntry> LuaScriptHost::list_bindings(std::string_view ns_filter) const {
    std::lock_guard lock(vm_mutex());
    std::vector<LuaBindingMetaEntry> out;
    sandbox_.append_builtin_bindings_locked(ns_filter, out);
    native_bridge_.append_native_bindings_locked(ns_filter, out);
    return out;
}

/* --------------------------------------------------------------------------
 * core::INativeLuaBridge (delegated to NativeLuaBridgeAdapter)
 * -------------------------------------------------------------------------- */

bool LuaScriptHost::register_native_lua_namespace(const core::OwnerToken& owner,
                                                  bool allow_first_party_ark_namespace,
                                                  const ArkNativeLuaNamespaceSpec& spec) {
    return native_bridge_.register_namespace(*this, owner, allow_first_party_ark_namespace, spec);
}

bool LuaScriptHost::unregister_native_lua_namespace(const core::OwnerToken& owner,
                                                    std::string_view namespace_path) {
    return native_bridge_.unregister_namespace(*this, owner, namespace_path);
}

ArkLuaTableHandle LuaScriptHost::lua_create_table(ArkLuaCallContext* call,
                                                  size_t array_hint,
                                                  size_t hash_hint) {
    return native_bridge_.create_table(*this, call, array_hint, hash_hint);
}

bool LuaScriptHost::lua_table_get_field(ArkLuaCallContext* call,
                                        ArkLuaTableHandle table,
                                        const char* key,
                                        ArkValue* out_val) {
    return native_bridge_.table_get_field(*this, call, table, key, out_val);
}

bool LuaScriptHost::lua_table_set_field(ArkLuaCallContext* call,
                                        ArkLuaTableHandle table,
                                        const char* key,
                                        const ArkValue* val) {
    return native_bridge_.table_set_field(*this, call, table, key, val);
}

bool LuaScriptHost::lua_table_get_index(ArkLuaCallContext* call,
                                        ArkLuaTableHandle table,
                                        int64_t index,
                                        ArkValue* out_val) {
    return native_bridge_.table_get_index(*this, call, table, index, out_val);
}

bool LuaScriptHost::lua_table_set_index(ArkLuaCallContext* call,
                                        ArkLuaTableHandle table,
                                        int64_t index,
                                        const ArkValue* val) {
    return native_bridge_.table_set_index(*this, call, table, index, val);
}

size_t LuaScriptHost::lua_table_length(ArkLuaCallContext* call, ArkLuaTableHandle table) {
    return native_bridge_.table_length(*this, call, table);
}

bool LuaScriptHost::lua_push_result(ArkLuaCallContext* call, const ArkValue* val) {
    return native_bridge_.push_result(*this, call, val);
}

void LuaScriptHost::lua_set_error(ArkLuaCallContext* call, const char* message) {
    native_bridge_.set_error(*this, call, message);
}

ArkLuaCallbackRef LuaScriptHost::lua_retain_callback(const core::OwnerToken& owner,
                                                     ArkLuaCallContext* call,
                                                     ArkLuaCallbackRef transient_ref) {
    return native_bridge_.retain_callback(*this, owner, call, transient_ref);
}

bool LuaScriptHost::lua_invoke_callback(const core::OwnerToken& owner,
                                        ArkLuaCallbackRef cb_ref,
                                        ArkLuaInvokeSetupFn setup_args,
                                        void* setup_user_data) {
    return native_bridge_.invoke_callback_ex(
        *this, owner, cb_ref, setup_args, setup_user_data, nullptr, nullptr);
}

void LuaScriptHost::lua_release_callback(const core::OwnerToken& owner,
                                         ArkLuaCallbackRef cb_ref) {
    native_bridge_.release_callback(*this, owner, cb_ref);
}

bool LuaScriptHost::lua_table_foreach(ArkLuaCallContext* call,
                                      ArkLuaTableHandle table,
                                      ArkLuaTableEntryFn visitor,
                                      void* user_data) {
    return native_bridge_.table_foreach(*this, call, table, visitor, user_data);
}

bool LuaScriptHost::lua_invoke_callback_ex(const core::OwnerToken& owner,
                                           ArkLuaCallbackRef cb_ref,
                                           ArkLuaInvokeSetupFn setup_args,
                                           void* setup_user_data,
                                           ArkLuaInvokeResultFn handle_results,
                                           void* result_user_data) {
    return native_bridge_.invoke_callback_ex(
        *this, owner, cb_ref, setup_args, setup_user_data, handle_results, result_user_data);
}

bool LuaScriptHost::register_native_lua_scene_role(const core::OwnerToken& owner,
                                                   bool allow_first_party_ark_namespace,
                                                   const ArkNativeLuaSceneRoleSpec& spec) {
    return native_bridge_.register_scene_role(*this, owner, allow_first_party_ark_namespace, spec);
}

bool LuaScriptHost::unregister_native_lua_scene_role(const core::OwnerToken& owner,
                                                     std::string_view role_name) {
    return native_bridge_.unregister_scene_role(*this, owner, role_name);
}

bool LuaScriptHost::register_native_lua_hook_payload(const core::OwnerToken& owner,
                                                     bool allow_first_party_ark_namespace,
                                                     const ArkNativeLuaHookPayloadSpec& spec) {
    return native_bridge_.register_hook_payload(*this, owner, allow_first_party_ark_namespace, spec);
}

bool LuaScriptHost::unregister_native_lua_hook_payload(const core::OwnerToken& owner,
                                                       std::string_view type_tag) {
    return native_bridge_.unregister_hook_payload(*this, owner, type_tag);
}

/* --------------------------------------------------------------------------
 * Integration Hooks & Scene Helpers
 * -------------------------------------------------------------------------- */

void LuaScriptHost::set_scene_hooks(SceneApiNameResolver name_resolver,
                                    CustomSceneProxyPusher proxy_pusher,
                                    CustomSceneCloser closer,
                                    CustomSceneAliveChecker alive_checker) {
    std::lock_guard lock(vm_mutex());
    scenes_.set_hooks(std::move(name_resolver), std::move(proxy_pusher),
                      std::move(closer), std::move(alive_checker));
}

void LuaScriptHost::release_custom_scene_type_refs(CustomSceneTypeSpec& spec) {
    ScopedVm selected(*this, spec.vm);
    LuaSceneRegistry::release_type_refs(selected.state(), spec);
}

void LuaScriptHost::push_custom_scene_proxy(lua_State* L, std::string_view type_id, ArkNodeHandle root) {
    scenes_.push_custom_proxy(this, L, type_id, root);
}

bool LuaScriptHost::close_custom_scene(ArkNodeHandle root) {
    return scenes_.close_custom_scene(this, root);
}

bool LuaScriptHost::is_scene_handle_alive(std::string_view role, ArkNodeHandle bound_root) const {
    return scenes_.is_scene_handle_alive(this, role, bound_root);
}

/* --------------------------------------------------------------------------
 * Watchdog, DAP Debugger & Sandboxed REPL
 * -------------------------------------------------------------------------- */

void LuaScriptHost::reset_watchdog(int instruction_budget) {
    vm().arm_watchdog_locked(debug_.has_active_hooks_locked(), instruction_budget);
}

void LuaScriptHost::handle_debug_line_hook(lua_State* L, void* lua_debug_ptr) {
    debug_.handle_line_hook_locked(L, lua_debug_ptr, vm().current_exec_mod_id_locked());
}

LuaScriptHost::LuaEvalResult LuaScriptHost::eval_repl(std::string_view mod_id,
                                                      std::string_view code,
                                                      bool try_expression) {
    return debug_.eval_repl(*this, mod_id, code, try_expression);
}

std::vector<int> LuaScriptHost::set_debug_breakpoints(std::string_view source,
                                                      const std::vector<int>& lines) {
    std::lock_guard lock(vm_mutex());
    return debug_.set_breakpoints_locked(source, lines);
}

void LuaScriptHost::clear_debug_breakpoints(std::string_view source) {
    std::lock_guard lock(vm_mutex());
    debug_.clear_breakpoints_locked(source);
}

std::unordered_map<std::string, std::vector<int>> LuaScriptHost::list_debug_breakpoints() const {
    std::lock_guard lock(vm_mutex());
    return debug_.list_breakpoints_locked();
}

void LuaScriptHost::request_debug_step(bool enable) {
    std::lock_guard lock(vm_mutex());
    debug_.request_step_locked(enable);
}

void LuaScriptHost::set_debug_stop_callback(DebugStopCallback cb) {
    std::lock_guard lock(vm_mutex());
    debug_.set_stop_callback_locked(std::move(cb));
}

std::optional<LuaScriptHost::LuaDebugStopEvent> LuaScriptHost::last_debug_stop() const {
    std::lock_guard lock(vm_mutex());
    return debug_.last_stop_locked();
}

void LuaScriptHost::clear_debug_stop() {
    std::lock_guard lock(vm_mutex());
    debug_.clear_stop_locked();
}

/* --------------------------------------------------------------------------
 * Sandbox Policy, Lifecycle & Resource Accounting
 * -------------------------------------------------------------------------- */

void LuaScriptHost::set_sandbox_mode(ArkSandboxMode mode) {
    std::lock_guard lock(vm_mutex());
    config_.sandbox_mode = mode;
}

void LuaScriptHost::revoke_projections() {
    std::lock_guard lock(vm_mutex());
    projections_.clear();
}

void LuaScriptHost::set_mod_script_root(std::string_view mod_id, std::string_view root_dir) {
    std::lock_guard lock(vm_mutex());
    if (auto* activation = configure_locked(mod_id)) activation->script_root = root_dir;
}

std::string LuaScriptHost::mod_script_root(std::string_view mod_id) const {
    std::lock_guard lock(vm_mutex());
    const auto* activation = grant_locked(mod_id);
    return activation ? activation->script_root : std::string{};
}

void LuaScriptHost::set_mod_capabilities(std::string_view mod_id, uint32_t capabilities) {
    std::lock_guard lock(vm_mutex());
    if (auto* activation = configure_locked(mod_id)) {
        if (core::current_owner()) activation->owner->capabilities.fetch_and(capabilities);
        else activation->owner->capabilities.store(capabilities);
    }
}

void LuaScriptHost::set_mod_capability_ids(std::string_view mod_id, const std::vector<std::string>& capability_ids) {
    std::lock_guard lock(vm_mutex());
    auto* activation = configure_locked(mod_id);
    if (!activation) return;
    std::vector<std::string> ids;
    for (const auto& raw : capability_ids) {
        const auto flag = core::ModManifest::parse_capability_id_to_flag(raw);
        if (flag != ARK_CAP_NONE) {
            if (!core::current_owner()) activation->owner->capabilities.fetch_or(flag);
            continue;
        }
        auto id = core::ModManifest::normalize_capability_id(raw);
        if (id.empty()) continue;
        if (core::current_owner() && std::find(activation->capability_ids.begin(), activation->capability_ids.end(),
                                               id) == activation->capability_ids.end()) continue;
        ids.push_back(std::move(id));
    }
    activation->capability_ids = std::move(ids);
}

void LuaScriptHost::set_mod_experimental_apis(std::string_view mod_id, bool allowed) {
    std::lock_guard lock(vm_mutex());
    if (auto* activation = configure_locked(mod_id)) {
        activation->experimental = allowed && (!core::current_owner() || activation->owner->experimental_apis);
    }
}

uint32_t LuaScriptHost::mod_capabilities(std::string_view mod_id) const {
    std::lock_guard lock(vm_mutex());
    const auto* activation = grant_locked(mod_id);
    return activation ? activation->owner->capabilities.load() : 0;
}

bool LuaScriptHost::has_capability(std::string_view mod_id, uint32_t cap) const {
    std::lock_guard lock(vm_mutex());
    const auto* activation = grant_locked(mod_id);
    return activation && activation->owner->permits(cap);
}

bool LuaScriptHost::has_capability_id(std::string_view mod_id, std::string_view capability_id) const {
    std::lock_guard lock(vm_mutex());
    const auto* activation = grant_locked(mod_id);
    if (!activation || capability_id.empty()) return false;
    const auto flag = core::ModManifest::parse_capability_id_to_flag(capability_id);
    if (flag != ARK_CAP_NONE) return activation->owner->permits(flag);
    const auto& ids = activation->capability_ids;
    return std::find(ids.begin(), ids.end(), core::ModManifest::normalize_capability_id(capability_id)) != ids.end();
}

bool LuaScriptHost::allows_experimental_apis(std::string_view mod_id) const {
    std::lock_guard lock(vm_mutex());
    const auto* activation = grant_locked(mod_id);
    return activation && activation->experimental;
}

void LuaScriptHost::warn_deprecated_api_once(std::string_view mod_id, std::string_view full_api_name) {
    std::lock_guard lock(vm_mutex());
    if (sandbox_.record_deprecated_warning_locked(mod_id, full_api_name)) {
        log(ARK_LOG_WARN,
            "Mod '" + std::string(mod_id) + "' invoked deprecated Lua API '" +
                std::string(full_api_name) + "' (see ADR-003)");
    }
}

size_t LuaScriptHost::deprecated_warning_count() const {
    std::lock_guard lock(vm_mutex());
    return sandbox_.deprecated_warning_count_locked();
}

void LuaScriptHost::set_mod_error_callback(ModErrorCallback cb) {
    std::lock_guard lock(vm_mutex());
    error_cb_ = std::move(cb);
}

LuaScriptHost::ModErrorCallback LuaScriptHost::error_callback() const {
    std::lock_guard lock(vm_mutex());
    return error_cb_;
}

void LuaScriptHost::reset_vm() {
    std::lock_guard lock(vm_mutex());
    revoke_all_locked();
    scenes_.close_all_and_reset(this, nullptr);
    events_.clear_all_locked();
    sandbox_.reset_for_vm_close_locked();
    native_bridge_.clear_callbacks_on_vm_reset_locked();
    debug_.reset_runtime_state_locked();
    user_vms_.clear();
    system_vm_ = std::make_shared<LuaVmCore>(kSystemMemory);
    user_budget_->peak.store(user_budget_->used.load());
    init_vm_locked(*system_vm_);
}

void LuaScriptHost::set_mod_memory_limit(std::string_view mod_id, uint32_t mib) {
    std::lock_guard lock(vm_mutex());
    if (mod_id == kManagerId) return;
    auto* activation = configure_locked(mod_id);
    if (!activation) return;
    const uint32_t requested = std::clamp<uint32_t>(mib == 0 ? 16u : mib, 1u, 32u);
    activation->memory_mib = core::current_owner()
        ? std::min(requested, activation->owner->memory_limit_mib) : requested;
    if (auto vm = find_vm_locked(mod_id, false)) vm->set_memory_limit_bytes(activation->memory_mib * kMib);
}

void LuaScriptHost::revoke_all_locked() {
    // Detach the index first. A callback cannot inherit a previous VM's grants.
    decltype(activations_) retired;
    retired.swap(activations_);
    for (const auto& [_, activation] : retired) activation.owner->invalidate();
    for (const auto& [_, activation] : retired) activation.owner->revoke();
}

void LuaScriptHost::remove_callbacks_for_mod(std::string_view mod_id) {
    std::lock_guard lock(vm_mutex());
    const std::string key(mod_id);
    const auto found = activations_.find(key);
    if (found == activations_.end()) return;
    const auto owner = found->second.owner;
    if (core::current_owner() && core::current_owner() != owner) return;
    const auto vm = find_vm_locked(key, false);
    // A standalone embedding host can replace a script from inside a
    // dispatch. Detach the name now. ScopedVm pins the original stack.
    owner->invalidate();
    activations_.erase(found);
    const bool deferred = vm && vm->token() && vm->token()->selections;
    if (deferred) {
        vm->token()->remove_on_return = true;
        owner->disconnect();
    } else if (owner->resource_count()) {
        owner->revoke();
    }
    lua_State* L = vm ? vm->state() : nullptr;
    sandbox_.remove_mod_locked(L, key);
    if (vm && !deferred) native_bridge_.prune_callbacks_for_caller_locked(L, vm->token());
    sandbox_.forget_vm_locked(L);
    if (key == kManagerId) {
        system_vm_ = std::make_shared<LuaVmCore>(kSystemMemory);
        init_vm_locked(*system_vm_);
    } else {
        user_vms_.erase(key);
    }
}

bool LuaScriptHost::track_custom_scene(std::string_view mod_id) {
    return ownership_.track(mod_id, [this, weak = std::weak_ptr(find_vm_locked(mod_id, false))](std::string_view) {
        std::lock_guard lock(vm_mutex());
        const auto vm = weak.lock();
        if (vm && vm->token()->owner == core::current_owner()) {
            scenes_.prune_owner(this, vm->state());
        }
    }, 850);
}

LuaScriptHost::ScopedModExecution::ScopedModExecution(LuaScriptHost* host,
                                                      std::string_view mod_id,
                                                      std::string_view phase,
                                                      bool is_frame) noexcept
    : host_(host), breadcrumb_(mod_id, phase), trace_(phase, mod_id) {
    if (host_ && !mod_id.empty()) {
        host_->vm().begin_mod_execution_locked(mod_id, phase, is_frame);
        active_ = true;
    }
}

LuaScriptHost::ScopedModExecution::~ScopedModExecution() noexcept {
    if (active_ && host_) {
        host_->vm().end_mod_execution_locked(had_error_);
        active_ = false;
    }
}

std::vector<ModResourceMetrics> LuaScriptHost::list_mod_metrics() const {
    std::lock_guard lock(vm_mutex());
    auto metrics = system_vm_->list_mod_metrics();
    for (const auto& [_, vm] : user_vms_) {
        auto own = vm->list_mod_metrics();
        metrics.insert(metrics.end(), std::make_move_iterator(own.begin()), std::make_move_iterator(own.end()));
    }
    std::sort(metrics.begin(), metrics.end(), [](const auto& a, const auto& b) { return a.mod_id < b.mod_id; });
    return metrics;
}

std::optional<ModResourceMetrics> LuaScriptHost::mod_metrics(std::string_view mod_id) const {
    std::lock_guard lock(vm_mutex());
    if (mod_id == kManagerId) return system_vm_->mod_metrics(mod_id);
    const auto it = user_vms_.find(mod_id);
    return it == user_vms_.end() ? std::nullopt : it->second->mod_metrics(mod_id);
}

bool LuaScriptHost::reset_mod_metrics(std::string_view mod_id) {
    std::lock_guard lock(vm_mutex());
    if (!mod_id.empty()) {
        if (auto core = find_vm_locked(mod_id, false)) return core->reset_mod_metrics(mod_id);
        return false;
    }
    bool reset = system_vm_->reset_mod_metrics();
    for (const auto& [_, vm] : user_vms_) reset |= vm->reset_mod_metrics();
    return reset;
}

int LuaScriptHost::ensure_mod_env_locked(std::string_view mod_id, int32_t priority) {
    auto* L = vm_state();
    if (!L || !lua_checkstack(L, 2)) return LUA_NOREF;
    struct Init {
        LuaScriptHost* host;
        std::string id;
        int32_t priority;
        int ref = LUA_NOREF;
    } init{this, std::string(mod_id), priority};
    lua_pushcfunction(L, [](lua_State* state) {
        auto& init = *static_cast<Init*>(lua_touserdata(state, 1));
        init.ref = init.host->sandbox_.ensure_mod_env_locked(state, init.host, init.id, init.priority);
        return 0;
    });
    lua_pushlightuserdata(L, &init);
    if (lua_pcall(L, 1, 0, 0) != LUA_OK) lua_pop(L, 1);
    return init.ref;
}

bool LuaScriptHost::execute_script(std::string_view mod_id,
                                   int32_t priority,
                                   std::string_view script_source,
                                   std::string* out_error) {
    std::lock_guard lock(vm_mutex());
    const bool host_call = !core::current_owner();
    ScopedVm selected(*this, mod_id, true);
    lua_State* L = selected.state();
    if (!L) {
        if (out_error) *out_error = "Lua VM allocation or initialization failed";
        return false;
    }

    const std::string mod_id_str(mod_id);
    const int env_ref = ensure_mod_env_locked(mod_id_str, priority);
    if (env_ref == LUA_NOREF) {
        if (out_error) *out_error = "Lua environment allocation failed";
        return false;
    }
    const std::string chunk_name = "@" + mod_id_str;

    ScopedModExecution exec(this, mod_id_str, "lua.load", false);

    if (luaL_loadbufferx(L, script_source.data(), script_source.size(), chunk_name.c_str(), "t") != LUA_OK) {
        exec.mark_error();
        std::string err = lua_tostring(L, -1) ? lua_tostring(L, -1) : "Lua syntax error";
        lua_pop(L, 1);
        log(ARK_LOG_ERROR, "Script load failed (" + mod_id_str + "): " + err);
        if (out_error) *out_error = std::move(err);
        return false;
    }

    lua_rawgeti(L, LUA_REGISTRYINDEX, env_ref);
    if (!lua_setupvalue(L, -2, 1)) {
        lua_pop(L, 1);
    }

    reset_watchdog_interactive();
    if (lua_pcall(L, 0, 0, 0) != LUA_OK) {
        exec.mark_error();
        std::string err = lua_tostring(L, -1) ? lua_tostring(L, -1) : "Lua runtime error";
        lua_pop(L, 1);
        log(ARK_LOG_ERROR, "Script execution failed (" + mod_id_str + "): " + err);
        if (out_error) *out_error = std::move(err);
        return false;
    }

    // A completed synchronous host call may itself have replaced the
    // script. Activations still require the exact grant used at entry.
    if (!vm_token()->owner->active() && !(host_call && vm_token()->remove_on_return)) {
        if (out_error) *out_error = "Lua activation stopped during execution";
        return false;
    }
    return true;
}

bool LuaScriptHost::execute_file(std::string_view mod_id,
                                 int32_t priority,
                                 std::string_view file_path,
                                 std::string* out_error) {
    const std::filesystem::path script_path = core::path_from_utf8(file_path);
    std::ifstream ifs(script_path, std::ios::binary);
    if (!ifs) {
        std::string err = "Failed to open Lua script: " + std::string(file_path);
        if (out_error) *out_error = err;
        return false;
    }
    const std::filesystem::path parent_dir = script_path.parent_path();
    if (!parent_dir.empty()) {
        set_mod_script_root(mod_id, core::path_to_utf8(parent_dir));
    }
    std::ostringstream ss;
    ss << ifs.rdbuf();
    return execute_script(mod_id, priority, ss.str(), out_error);
}

/* --------------------------------------------------------------------------
 * Unified IDL Event Dispatch
 * -------------------------------------------------------------------------- */

void LuaScriptHost::subscribe_lua_event(idl::LuaEventSlot slot, int ref, std::string owner_mod_id,
                                        int32_t priority, core::EventFilter filter, bool intercept) {
    std::lock_guard lock(vm_mutex());
    if (!vm_token() || !vm_token()->owner || !core::same_owner(vm_token()->owner) ||
        static_cast<size_t>(slot) >= idl::kLuaEventSlotCount ||
        !ownership_.track(owner_mod_id, [this, weak = std::weak_ptr(find_vm_locked(owner_mod_id, false))](std::string_view) {
            std::lock_guard cleanup_lock(vm_mutex());
            const auto vm = weak.lock();
            if (vm && vm->token()->owner == core::current_owner()) {
                events_.prune_vm_locked(vm->state(), vm->token());
            }
        }, 950)) {
        if (vm_state()) luaL_unref(vm_state(), LUA_REGISTRYINDEX, ref);
        return;
    }
    events_.subscribe_locked(slot, ref, vm_token(), priority, std::move(filter), intercept);
}

size_t LuaScriptHost::lua_event_subscriber_count(idl::LuaEventSlot slot) const {
    std::lock_guard lock(vm_mutex());
    return events_.subscriber_count_locked(slot);
}

void LuaScriptHost::set_event_payload_pusher(idl::LuaEventSlot slot, LuaEventPayloadPusher pusher) {
    std::lock_guard lock(vm_mutex());
    events_.set_payload_pusher_locked(slot, std::move(pusher));
}

bool LuaScriptHost::dispatch_event_payload(idl::LuaEventSlot slot, const void* payload,
                                           const core::EventKeys& keys) {
    return events_.dispatch_payload(*this, slot, payload, keys);
}

void LuaScriptHost::dispatch_gl_ready() {
    (void)events_.dispatch_slot(*this, idl::LuaEventSlot::GlReady, nullptr, nullptr);
}

namespace {

struct SceneEventArguments {
    std::string_view name;
    ArkNodeHandle root;
};

void push_scene_event_arguments(lua_State* L, void* raw) {
    const auto& args = *static_cast<const SceneEventArguments*>(raw);
    lua_pushlstring(L, args.name.data(), args.name.size());
    lua_pushinteger(L, static_cast<lua_Integer>(args.root));
}

} // namespace

void LuaScriptHost::dispatch_scene_init(std::string_view scene_name, ArkNodeHandle root_handle,
                                        std::string_view node_id) {
    SceneEventArguments args{scene_name, root_handle};
    (void)events_.dispatch_slot(*this, idl::LuaEventSlot::SceneInit, &push_scene_event_arguments,
                                &args, {.scene_name = scene_name, .node_id = node_id});
}

void LuaScriptHost::dispatch_scene_enter(std::string_view scene_name, ArkNodeHandle root_handle,
                                         std::string_view node_id) {
    {
        std::lock_guard lock(vm_mutex());
        scenes_.record_scene_enter(scene_name, root_handle);
    }
    SceneEventArguments args{scene_name, root_handle};
    (void)events_.dispatch_slot(*this, idl::LuaEventSlot::SceneEnter, &push_scene_event_arguments,
                                &args, {.scene_name = scene_name, .node_id = node_id});
}

void LuaScriptHost::dispatch_scene_exit(std::string_view scene_name, ArkNodeHandle root_handle,
                                        std::string_view node_id) {
    bool retire_custom = false;
    {
        std::lock_guard lock(vm_mutex());
        if (root_handle != kInvalidNodeHandle && scenes_.is_active_custom(root_handle)) {
            retire_custom = true;
        } else {
            scenes_.record_scene_exit(scene_name, root_handle);
        }
    }
    if (retire_custom) {
        // Externally replaced custom scene (e.g. Director::replaceScene(GameLoadingScene)):
        // invoke its registered on_exit callback and let close_custom_scene emit SceneExit once.
        std::lock_guard lock(vm_mutex());
        (void)scenes_.close_custom_scene(this, root_handle);
        return;
    }
    SceneEventArguments args{scene_name, root_handle};
    (void)events_.dispatch_slot(*this, idl::LuaEventSlot::SceneExit, &push_scene_event_arguments,
                                &args, {.scene_name = scene_name, .node_id = node_id});
}

void LuaScriptHost::dispatch_frame(float dt) {
    core::ScopedTraceSection frame_trace("ark.lua.frame");
    (void)events_.dispatch_payload(*this, idl::LuaEventSlot::FrameTick, &dt);

    if (!scenes_.has_active_custom_scenes()) return;

    std::vector<std::pair<core::OwnerToken, std::string>> errors;
    ModErrorCallback err_cb;
    {
        std::lock_guard lock(vm_mutex());
        const auto custom_roots = scenes_.active_custom_roots();
        if (custom_roots.empty()) return;
        err_cb = error_cb_;
        for (const auto root : custom_roots) {
            const auto target = scenes_.resolve_update_target(root);
            if (!target) continue;
            ScopedVm selected(*this, target->vm);
            lua_State* L = selected.state();
            if (!L) continue;
            ScopedModExecution exec(this, target->owner_mod_id, "lua.custom_scene.on_update", true);
            std::string emsg;
            reset_watchdog();
            if (!lua_bind::protected_invoke(L, [&](lua_State* state) {
                    lua_rawgeti(state, LUA_REGISTRYINDEX, target->on_update_ref);
                    push_custom_scene_proxy(state, target->type_id, root);
                    lua_pushnumber(state, static_cast<lua_Number>(dt));
                    if (target->vm->owner->active()) lua_call(state, 2, 0);
                }, &emsg)) {
                exec.mark_error();
                log(ARK_LOG_ERROR, "custom scene on_update error (" + target->type_id + "): " + emsg);
                errors.emplace_back(target->vm->owner, std::move(emsg));
            }
        }
    }
    if (err_cb) {
        for (const auto& [owner, emsg] : errors) {
            if (!owner->active()) continue;
            core::OwnerScope scope(owner);
            if (scope.entered()) err_cb(owner->mod_id, emsg, false);
        }
    }
}

bool LuaScriptHost::dispatch_anomaly_event(std::string_view class_name, size_t slot_index, float dt) {
    struct Args {
        std::string_view cls;
        size_t slot;
        float dt;
    } args{class_name, slot_index, dt};
    return events_.dispatch_slot(
        *this,
        idl::LuaEventSlot::AnomalyEvent,
        [](lua_State* L, void* raw) {
            const auto* a = static_cast<const Args*>(raw);
            lua_pushlstring(L, a->cls.data(), a->cls.size());
            lua_pushinteger(L, static_cast<lua_Integer>(a->slot));
            lua_pushnumber(L, static_cast<lua_Number>(a->dt));
        },
        &args);
}

/* --------------------------------------------------------------------------
 * Memory & Status Queries
 * -------------------------------------------------------------------------- */

void LuaScriptHost::collect_garbage() {
    std::lock_guard lock(vm_mutex());
    auto collect_one = [this](const std::shared_ptr<LuaVmCore>& vm) {
        if (!vm || !vm->state()) return;
        if (vm->token() && vm->token()->owner && vm->token()->owner->active()) {
            ScopedVm selected(*this, vm->token());
            if (selected.state()) {
                reset_watchdog();
                vm->collect_garbage();
            }
        } else {
            vm->arm_watchdog_locked(debug_.has_active_hooks_locked(), LuaVmCore::kFrameWatchdogBudget);
            vm->collect_garbage();
        }
    };
    collect_one(system_vm_);
    for (const auto& [_, vm] : user_vms_) collect_one(vm);
}

size_t LuaScriptHost::vm_memory_bytes() const {
    return system_vm_->memory_bytes() + user_budget_->used.load(std::memory_order_relaxed);
}

size_t LuaScriptHost::vm_peak_memory_bytes() const {
    return system_vm_->peak_memory_bytes() + user_budget_->peak.load(std::memory_order_relaxed);
}

size_t LuaScriptHost::mod_env_count() const {
    std::lock_guard lock(vm_mutex());
    return sandbox_.mod_env_count_locked();
}

void LuaScriptHost::set_memory_limit_bytes(size_t max_bytes) {
    // Monotonic user-VM pool budget:
    // - Values <= 2 * kSystemMemory cap user_budget_ directly up to kSystemMemory.
    // - Values > 2 * kSystemMemory reserve kSystemMemory for system_vm_ and allocate the remainder.
    const size_t user_limit = (max_bytes > 2 * kSystemMemory)
                                  ? (max_bytes - kSystemMemory)
                                  : std::min(max_bytes, kSystemMemory);
    user_budget_->limit.store(user_limit, std::memory_order_relaxed);
}

} // namespace ark::runtime
