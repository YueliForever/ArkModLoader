#include "android_runtime_config.hpp"

#include <fcntl.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/system_properties.h>
#include <unistd.h>

#include <atomic>
#include <cstring>
#include <memory>

#include "android_hal.hpp"
#include "android_http.hpp"
#include "android_native_plugins.hpp"
#include "android_platform_bridge_jni.hpp"
#include "ark/core/crash_breadcrumb.hpp"
#include "extensions/first_party_extensions.hpp"
#include "host/runtime_host.hpp"
#include "ark/core/vfs.hpp"
#include "host/platform_adapters.hpp"
#include "platform_bridge/platform_bridge_service.hpp"

namespace ark::android {
namespace {

// Async-signal-safe crash marker state for POSIX signal handler (SIGSEGV/SIGABRT/SIGBUS/SIGFPE)
char g_crash_marker_path[512]{};
struct sigaction g_prev_sigsegv{};
struct sigaction g_prev_sigabrt{};
struct sigaction g_prev_sigbus{};
struct sigaction g_prev_sigfpe{};
uint8_t g_alt_stack[SIGSTKSZ]{};

void ark_crash_signal_handler(int sig, siginfo_t* info, void* uctx) {
    if (g_crash_marker_path[0] != '\0') {
        int fd = open(g_crash_marker_path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (fd >= 0) {
            char report[256]{};
            const size_t len = ark::core::CrashBreadcrumb::format_crash_report(sig, report, sizeof(report));
            if (len > 0) {
                (void)write(fd, report, len);
            }
            close(fd);
        }
    }

    const struct sigaction* prev = nullptr;
    if (sig == SIGSEGV) prev = &g_prev_sigsegv;
    else if (sig == SIGABRT) prev = &g_prev_sigabrt;
    else if (sig == SIGBUS) prev = &g_prev_sigbus;
    else if (sig == SIGFPE) prev = &g_prev_sigfpe;

    if (prev && (prev->sa_flags & SA_SIGINFO) && prev->sa_sigaction) {
        prev->sa_sigaction(sig, info, uctx);
    } else if (prev && prev->sa_handler != SIG_DFL && prev->sa_handler != SIG_IGN) {
        prev->sa_handler(sig);
    } else {
        signal(sig, SIG_DFL);
        raise(sig);
    }
}

void install_posix_crash_guard(const std::string& marker_path) {
    if (marker_path.size() >= sizeof(g_crash_marker_path)) return;
    std::memcpy(g_crash_marker_path, marker_path.c_str(), marker_path.size() + 1);

    stack_t ss{};
    ss.ss_sp = g_alt_stack;
    ss.ss_size = sizeof(g_alt_stack);
    ss.ss_flags = 0;
    sigaltstack(&ss, nullptr);

    struct sigaction sa{};
    sa.sa_sigaction = &ark_crash_signal_handler;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = SA_SIGINFO | SA_ONSTACK | SA_RESETHAND;
    sigaction(SIGSEGV, &sa, &g_prev_sigsegv);
    sigaction(SIGABRT, &sa, &g_prev_sigabrt);
    sigaction(SIGBUS, &sa, &g_prev_sigbus);
    sigaction(SIGFPE, &sa, &g_prev_sigfpe);
}

bool is_running_under_native_bridge() {
    char prop[PROP_VALUE_MAX]{};
    const int len = __system_property_get("ro.dalvik.vm.native.bridge", prop);
    return len > 0 && std::strcmp(prop, "0") != 0;
}

using InlineProbeFn = int (*)(int);
std::atomic<void*> g_inline_probe_slot{nullptr};
std::atomic<void*> g_inline_probe_orig{nullptr};

__attribute__((noinline, used))
int ark_inline_probe_target(int x) {
    volatile int a = x + 3;
    volatile int b = a * 2;
    volatile int c = b - x;
    return static_cast<int>(c);
}

int ark_inline_probe_detour(int x) {
    auto orig = reinterpret_cast<InlineProbeFn>(g_inline_probe_orig.load(std::memory_order_acquire));
    return orig ? (orig(x) + 100) : -1;
}

bool probe_inline_hooks_runtime(ark::core::IHookBackend& backend, ark::core::ILogger* logger) {
    auto* volatile target_ptr = &ark_inline_probe_target;
    const int baseline = target_ptr(20); // (20 + 3) * 2 - 20 = 26
    if (baseline != 26) return false;

    const auto h = backend.hook_inline_indirect(
        reinterpret_cast<void*>(&ark_inline_probe_target), &g_inline_probe_slot);
    if (!h.valid() || !h.original_fn) {
        if (logger) {
            logger->log(ARK_LOG_WARN, "Bootstrap", "Inline hook self-test: hook_inline_indirect failed");
        }
        return false;
    }

    g_inline_probe_orig.store(h.original_fn, std::memory_order_release);
    g_inline_probe_slot.store(reinterpret_cast<void*>(&ark_inline_probe_detour), std::memory_order_release);
    const int hooked = target_ptr(20);
    const bool unhooked_ok = backend.unhook(h);
    g_inline_probe_slot.store(nullptr, std::memory_order_release);
    g_inline_probe_orig.store(nullptr, std::memory_order_release);
    const int restored = target_ptr(20);

    const bool ok = (hooked == 126) && unhooked_ok && (restored == 26);
    if (logger) {
        logger->log(ok ? ARK_LOG_INFO : ARK_LOG_WARN, "Bootstrap",
                    "Inline ARM64 hook self-test: baseline=" + std::to_string(baseline) +
                        " hooked=" + std::to_string(hooked) +
                        " restored=" + std::to_string(restored) +
                        " ok=" + std::to_string(ok ? 1 : 0));
    }
    return ok;
}

void ensure_android_dir(const std::string& path) {
    // Pass 0777 (matching std::filesystem::create_directories) without calling chmod(),
    // so Android 11-15 FUSE preserves SGID (`drwxrws--- u0_aXXX ext_data_rw`) for ADB/MTP writes.
    mkdir(path.c_str(), 0777);
}

} // namespace

runtime::RuntimeHostConfig make_android_runtime_config(JavaVM* vm, const std::string& base_files_dir) {
    runtime::RuntimeHostConfig cfg;
    runtime::configure_first_party_extensions(cfg);
    cfg.platform = "android-arm64";
    cfg.arch = "arm64-v8a";
    cfg.base_files_dir = base_files_dir;
    cfg.native_bridge = is_running_under_native_bridge();
    cfg.image = create_elf_binary_image("libcocos2dcpp.so");
    cfg.hook_backend = create_android_hook_backend();
    cfg.logger = create_android_logger();
    cfg.storage = create_android_storage(base_files_dir);
    cfg.ensure_dir = &ensure_android_dir;
    cfg.install_crash_signal_handler = &install_posix_crash_guard;
    cfg.probe_inline_hooks = &probe_inline_hooks_runtime;
    cfg.http_transport = make_http_transport(vm);
    cfg.platform_adapters.set<runtime::PlatformBridgeBinder>(
        runtime::kPlatformBridgeBinderKey,
        [vm](runtime::PlatformBridgeService& bridge,
             const std::string& staging_root,
             core::ILogger* logger) {
            try_bind_platform_bridge_jni(vm, bridge, staging_root, logger);
        });
    cfg.platform_adapters.set<core::VfsApkAssetLister>(
        runtime::kApkAssetListerAdapterKey,
        make_android_apk_asset_lister(vm));
    cfg.on_gl_ready_platform = [vm]() {
        init_platform_bridge_activity(vm);
    };
    cfg.create_native_plugin_loader = [](core::ArkLoader& loader) {
        auto plugins = std::make_shared<AndroidNativePlugins>(loader);
        return [plugins](const core::ModManifest& mod, std::string& error) {
            return plugins->load(mod, error);
        };
    };
    cfg.open_first_party_extension = &open_first_party_extension;
    return cfg;
}

} // namespace ark::android
