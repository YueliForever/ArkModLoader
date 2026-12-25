#if defined(__APPLE__) && defined(__MACH__)

#import <Foundation/Foundation.h>
#include <os/log.h>

#include <memory>
#include <mutex>
#include <string>

#include "ark/core/loader.hpp"
#include "host/runtime_host.hpp"
#include "ios_platform_bridge.hpp"
#include "ios_runtime_config.hpp"
#include "mod_discovery/hot_reload_manager.hpp"

namespace ark::ios {
namespace {

std::string resolve_ios_documents_dir() {
    @autoreleasepool {
        NSArray<NSString*>* paths =
            NSSearchPathForDirectoriesInDomains(NSDocumentDirectory, NSUserDomainMask, YES);
        NSString* docs = paths.firstObject;
        if (!docs || !docs.UTF8String || docs.UTF8String[0] == '\0') {
            return {};
        }
        return std::string(docs.UTF8String) + "/ArkModLoader";
    }
}

std::once_flag g_ios_init_once;
runtime::ProcessHost g_ios_host;

} // namespace
} // namespace ark::ios

extern "C" {

__attribute__((visibility("default")))
const ArkHostAPI* ark_get_host_api(void) {
    auto* loader = ark::core::ArkLoader::active_instance();
    return loader ? &loader->host_api() : nullptr;
}

__attribute__((constructor))
static void ark_ios_dylib_init(void) {
    std::call_once(ark::ios::g_ios_init_once, []() {
        const std::string base_dir = ark::ios::resolve_ios_documents_dir();
        if (base_dir.empty()) {
            os_log_error(OS_LOG_DEFAULT, "[ArkModLoader/iOS] Documents directory unavailable; skipping boot");
            return;
        }
        // Arm native UIKit 3s startup escape hatch & Open-In file handoff BEFORE RuntimeHost::start()
        // so users can recover even if a faulty mod stalls Cocos2d-x or Lua during boot.
        ark::ios::install_ios_startup_escape_hatch_and_handoff(base_dir);
        ark::ios::g_ios_host.reset(new ark::runtime::RuntimeHost());
        const auto s = ark::ios::g_ios_host->start(ark::ios::make_ios_runtime_config(base_dir));
        const auto sec = ark::ios::g_ios_host->hot_reload()
                             ? ark::ios::g_ios_host->hot_reload()->platform_security_status()
                             : ark::runtime::PlatformSecurityStatus{};
        os_log(OS_LOG_DEFAULT,
               "[ArkModLoader/iOS] Ready v%{public}s: dir=%{public}s safe_mode=%d "
               "mode=%{public}s cs_debugged=%d cs_flags=0x%x aot=%d "
               "mods=%zu/%zu quarantined=%zu modules=%zu/%zu cov=%.0f%% degraded=%zu boot_ms=%.1f "
               "vfs=%d touch=%d dtick=%d scenes=%zu song_sel=%d telemetry=%d",
               ARK_LOADER_VERSION,
               base_dir.c_str(),
               s.safe_mode ? 1 : 0,
               sec.ios_execution_mode.c_str(),
               sec.ios_cs_debugged ? 1 : 0,
               sec.ios_cs_flags,
               sec.aot_static_bridge ? 1 : 0,
               s.reload.loaded,
               s.reload.discovered,
               s.reload.quarantined,
               s.modules_hooked,
               s.modules_initialized,
               s.binding_coverage_ratio() * 100.0,
               s.capability_graph.degraded_modules.size(),
               static_cast<double>(s.boot_timings.total_boot_us) / 1000.0,
               s.health("vfs") ? 1 : 0,
               s.health("touch") ? 1 : 0,
               s.health("director_tick") ? 1 : 0,
               s.counter("scene_hooks"),
               s.health("song_select") ? 1 : 0,
               s.health("telemetry") ? 1 : 0);
    });
}

} // extern "C"

#endif // __APPLE__ && __MACH__
