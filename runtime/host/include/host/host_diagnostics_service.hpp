#pragma once

#include <memory>
#include <string>

#include "host/host_diagnostics_port.hpp"

namespace ark::core {
class ArkLoader;
}

namespace ark::runtime {

class CrashGuard;
class HotReloadManager;
class IRuntimeServicesRegistryPort;
class MainThreadDispatcher;
class ModuleRegistry;
class ServiceLocator;
struct RuntimeHostSummary;

/**
 * A15 Unified Global Read-Only Diagnostic Aggregator (`HostDiagnosticsService`).
 *
 * Reads directly from authoritative live services (zero shadow state), caps every
 * collection and serialized byte size (`<= 64 KiB`), and strips credentials, tokens,
 * URL query/userinfo, trust keys, and host paths. In `shareable_redacted = true` mode,
 * also anonymizes user mod IDs (`mod#N`) and redacts user-controlled script error strings.
 */
class HostDiagnosticsService final : public IHostDiagnosticsPort {
public:
    HostDiagnosticsService(ServiceLocator& services,
                           IRuntimeServicesRegistryPort* facade,
                           const RuntimeHostSummary& summary,
                           const core::ArkLoader* loader,
                           const ModuleRegistry& modules,
                           const MainThreadDispatcher* main_thread,
                           const CrashGuard* crash_guard,
                           std::weak_ptr<HotReloadManager> manager);
    ~HostDiagnosticsService() override;

    HostDiagnosticsService(const HostDiagnosticsService&) = delete;
    HostDiagnosticsService& operator=(const HostDiagnosticsService&) = delete;

    [[nodiscard]] core::json::JsonVal collect_snapshot(bool shareable_redacted = false) const override;
    [[nodiscard]] std::string collect_snapshot_json(bool shareable_redacted = false) const override;


private:
    ServiceLocator& services_;
    IRuntimeServicesRegistryPort* facade_ = nullptr;
    const RuntimeHostSummary& summary_;
    const core::ArkLoader* loader_ = nullptr;
    const ModuleRegistry& modules_;
    const MainThreadDispatcher* main_thread_ = nullptr;
    const CrashGuard* crash_guard_ = nullptr;
    std::weak_ptr<HotReloadManager> manager_;
};

} // namespace ark::runtime
