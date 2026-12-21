#pragma once

#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "ark_api.h"
#include "host/typed_event_bus.hpp"

namespace ark::core {
class ArkLoader;
class IBinaryImage;
class ILogger;
class ModBus;
struct ModManifest;
}

namespace ark::runtime {

class CrashGuard;
class HotReloadManager;
class I18nThemeService;
class IHostDiagnosticsPort;
class IModStoragePort;
class IReflectHostPort;
class IRuntimeServicesRegistryPort;
class ISandboxIsolationPort;
class ISettingsPort;
class IUiBridgePort;
class IUiTreePort;
class IVfsCachePort;
class IpcBridgeService;
class LayoutEngine;
class LuaScriptHost;
class MainThreadDispatcher;
class NativeMenuService;
class PlatformBridgeService;
class ServiceLocator;
class SettingsUiInjector;
class WasmHostService;
struct HotReloadConfig;
enum class EscapeHatchAction : uint8_t;
struct EscapeHatchResult;
struct WasmImportServices;

// Stable-address registrations live in RuntimeHost. Each borrows only its own
// providers and detaches before their module shutdown.
class PlatformUiRegistration {
public:
    PlatformUiRegistration(PlatformBridgeService* platform, IUiBridgePort* ui, LayoutEngine* layout,
                           SettingsUiInjector* settings, I18nThemeService* locale,
                           NativeMenuService* menu, IUiTreePort* tree);
    ~PlatformUiRegistration();
    PlatformUiRegistration(const PlatformUiRegistration&) = delete;
    PlatformUiRegistration& operator=(const PlatformUiRegistration&) = delete;

private:
    PlatformBridgeService* platform_;
    IUiBridgePort* ui_;
    LayoutEngine* layout_;
    SettingsUiInjector* settings_;
    NativeMenuService* menu_;
    bool visible_size_;
    bool locale_;
    bool text_;
    bool picker_;
};

class DeveloperToolsRegistration {
public:
    DeveloperToolsRegistration(IpcBridgeService& ipc, MainThreadDispatcher& main_thread, core::ModBus& bus,
                               std::weak_ptr<HotReloadManager> manager, IUiTreePort* tree, IUiBridgePort* ui,
                               const IHostDiagnosticsPort* diagnostics = nullptr);
    ~DeveloperToolsRegistration();
    DeveloperToolsRegistration(const DeveloperToolsRegistration&) = delete;
    DeveloperToolsRegistration& operator=(const DeveloperToolsRegistration&) = delete;

private:
    IpcBridgeService& ipc_;
    MainThreadDispatcher& main_thread_;
    IUiBridgePort* ui_;
    std::shared_ptr<uint64_t> outline_;
};

class ManagerCommands {
public:
    ManagerCommands(ServiceLocator& services, IRuntimeServicesRegistryPort* facade, HotReloadConfig config);
    ~ManagerCommands();
    ManagerCommands(const ManagerCommands&) = delete;
    ManagerCommands& operator=(const ManagerCommands&) = delete;

    [[nodiscard]] HotReloadManager* get() const noexcept { return manager_.get(); }
    [[nodiscard]] std::weak_ptr<HotReloadManager> weak_manager() const noexcept { return manager_; }
    void archive_dropped(std::string path);

private:
    ServiceLocator& services_;
    IRuntimeServicesRegistryPort* facade_;
    CrashGuard* crash_guard_;
    MainThreadDispatcher* main_thread_;
    core::ILogger* logger_;
    std::shared_ptr<HotReloadManager> manager_;
};

EscapeHatchResult execute_manager_recovery(EscapeHatchAction action, std::string_view destination,
                                           CrashGuard* crash_guard, HotReloadManager* manager, core::ILogger* logger);

void configure_manager_callbacks(HotReloadConfig& config, LuaScriptHost& lua, bool provision_builtin,
                                 core::ArkLoader& loader, core::IBinaryImage& image, IVfsCachePort* cache,
                                 IUiBridgePort* ui, ISettingsPort* settings, IModStoragePort* storage,
                                 const std::vector<core::ModManifest>& extensions);

class ScriptEnvironment {
public:
    ScriptEnvironment(ServiceLocator& services, core::ArkLoader& loader, core::IBinaryImage& image,
                      core::ILogger* logger, MainThreadDispatcher& main_thread, IUiTreePort* ui);
    ~ScriptEnvironment();
    ScriptEnvironment(const ScriptEnvironment&) = delete;
    ScriptEnvironment& operator=(const ScriptEnvironment&) = delete;

    [[nodiscard]] LuaScriptHost* get() const noexcept { return lua_host_.get(); }
    void bind_events(TypedEventBus& events, WasmHostService& wasm, CrashGuard& guard,
                     std::weak_ptr<HotReloadManager> manager, std::function<void(ArkSandboxMode)> sandbox_changed);
    // Keep the VM and native callback bridge alive until native shutdown completes.
    void stop_dispatch();
    void detach_native_bridge();

private:
    ServiceLocator& services_;
    core::ArkLoader& loader_;
    IUiTreePort* ui_;
    MainThreadDispatcher& main_thread_;
    std::unique_ptr<IReflectHostPort> reflect_;
    std::unique_ptr<LuaScriptHost> lua_host_;
    WasmHostService* wasm_ = nullptr;
    HotReloadManager* manager_ = nullptr;
    EventSubscriptionScope subscriptions_;
};

class WasmEnvironment {
public:
    WasmEnvironment(ServiceLocator& services, WasmImportServices imports, MainThreadDispatcher& main_thread,
                    ISandboxIsolationPort* isolation, core::IBinaryImage& image, CrashGuard& guard);
    ~WasmEnvironment();
    WasmEnvironment(const WasmEnvironment&) = delete;
    WasmEnvironment& operator=(const WasmEnvironment&) = delete;

    [[nodiscard]] WasmHostService* get() const noexcept { return wasm_.get(); }
    // Trap delivery is enabled only once the reload manager owns a working backend.
    void bind_trap_recovery(std::weak_ptr<HotReloadManager> manager) { manager_ = std::move(manager); }

private:
    ServiceLocator& services_;
    std::weak_ptr<HotReloadManager> manager_;
    std::unique_ptr<WasmHostService> wasm_;
};

class ShadowVTableRegistration {
public:
    ShadowVTableRegistration(core::ArkLoader& loader, core::IBinaryImage& image, MainThreadDispatcher& main_thread,
                             IUiTreePort* tree, IUiBridgePort* bridge, ISandboxIsolationPort* isolation);
    ~ShadowVTableRegistration();
    ShadowVTableRegistration(const ShadowVTableRegistration&) = delete;
    ShadowVTableRegistration& operator=(const ShadowVTableRegistration&) = delete;

    void detach();
    uint64_t register_hook(const ArkModContext* ctx, uint64_t node, const char* class_name,
                          const char* slot_name, int32_t priority, ArkVCallCallback callback,
                          void* user_data, bool whole_class, ArkVCallAroundCallback around = nullptr);

private:
    bool can_modify_virtual_calls() const;
    core::ArkLoader& loader_;
    core::IBinaryImage& image_;
    MainThreadDispatcher& main_thread_;
    IUiTreePort* tree_;
    IUiBridgePort* bridge_;
    ISandboxIsolationPort* isolation_;
};

} // namespace ark::runtime
