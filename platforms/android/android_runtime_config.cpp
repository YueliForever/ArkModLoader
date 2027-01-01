#include "android_runtime_config.hpp"

#include <dlfcn.h>
#include <fcntl.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/system_properties.h>
#include <ucontext.h>
#include <unistd.h>

#include <atomic>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

#include "android_hal.hpp"
#include "android_http.hpp"
#include "android_native_plugins.hpp"
#include "android_platform_bridge_jni.hpp"
#include "android_webview_jni.hpp"
#include "ark/core/crash_breadcrumb.hpp"
#include "data/zip_archive.hpp"
#include "extensions/first_party_extensions.hpp"
#include "host/runtime_host.hpp"
#include "ark/core/vfs.hpp"
#include "host/platform_adapters.hpp"
#include "platform_bridge/platform_bridge_service.hpp"
#include "webview_service/webview_service.hpp"

namespace ark::android {
namespace {

// Async-signal-safe crash marker state for POSIX signal handler (SIGSEGV/SIGABRT/SIGBUS/SIGFPE)
char g_crash_marker_path[512]{};
struct sigaction g_prev_sigsegv{};
struct sigaction g_prev_sigabrt{};
struct sigaction g_prev_sigbus{};
struct sigaction g_prev_sigfpe{};
uint8_t g_alt_stack[SIGSTKSZ]{};
std::atomic<bool> g_crash_handler_active{false};
std::atomic<bool> g_crash_marker_written{false};

struct ArkSigchainAction {
    bool (*sc_sigaction)(int, siginfo_t*, void*);
    sigset_t sc_mask;
    uint64_t sc_flags;
};
using SigactionFn = int (*)(int, const struct sigaction*, struct sigaction*);
using EnsureFrontOfChainFn = void (*)(int);
using AddSpecialSignalHandlerFn = void (*)(int, ArkSigchainAction*);

#if defined(__aarch64__)
void write_crash_registers(int fd, const siginfo_t* info, const void* context) noexcept {
    if (!context) return;
    const auto& regs = static_cast<const ucontext_t*>(context)->uc_mcontext;
    char report[128];
    char* next = report;
    auto append_hex = [&](const char* key, uintptr_t value) {
        while (*key) *next++ = *key++;
        for (int shift = 60; shift >= 0; shift -= 4) {
            *next++ = "0123456789abcdef"[(value >> shift) & 0xf];
        }
        *next++ = '\n';
    };
    if (info && info->si_code > 0) append_hex("address=0x", reinterpret_cast<uintptr_t>(info->si_addr));
    append_hex("pc=0x", regs.pc);
    append_hex("lr=0x", regs.regs[30]);
    append_hex("sp=0x", regs.sp);
    (void)write(fd, report, static_cast<size_t>(next - report));
}
#endif

void write_crash_marker_once(int sig, const siginfo_t* info, const void* uctx) noexcept {
    if (g_crash_marker_path[0] == '\0') return;
    if (g_crash_marker_written.exchange(true, std::memory_order_acq_rel)) return;
    int fd = open(g_crash_marker_path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd >= 0) {
        char report[256]{};
        const size_t len = ark::core::CrashBreadcrumb::format_crash_report(sig, report, sizeof(report));
        if (len > 0) {
            (void)write(fd, report, len);
        }
#if defined(__aarch64__)
        write_crash_registers(fd, info, uctx);
#else
        (void)info;
        (void)uctx;
#endif
        close(fd);
    }
}

bool ark_sigchain_special_segv_handler(int sig, siginfo_t* info, void* uctx) {
    // Invoked after ART's own special SIGSEGV handler has declined to handle the fault.
    write_crash_marker_once(sig, info, uctx);
    return false;
}

void ark_crash_signal_handler(int sig, siginfo_t* info, void* uctx) {
    if (g_crash_handler_active.exchange(true, std::memory_order_acq_rel)) {
        struct sigaction dfl{};
        dfl.sa_handler = SIG_DFL;
        sigemptyset(&dfl.sa_mask);
        sigaction(sig, &dfl, nullptr);
        raise(sig);
        return;
    }

    write_crash_marker_once(sig, info, uctx);

    const struct sigaction* prev = nullptr;
    if (sig == SIGSEGV) prev = &g_prev_sigsegv;
    else if (sig == SIGABRT) prev = &g_prev_sigabrt;
    else if (sig == SIGBUS) prev = &g_prev_sigbus;
    else if (sig == SIGFPE) prev = &g_prev_sigfpe;

    if (prev && (prev->sa_flags & SA_SIGINFO) && prev->sa_sigaction) {
        prev->sa_sigaction(sig, info, uctx);
        g_crash_handler_active.store(false, std::memory_order_release);
    } else if (prev && prev->sa_handler != SIG_DFL && prev->sa_handler != SIG_IGN) {
        prev->sa_handler(sig);
        g_crash_handler_active.store(false, std::memory_order_release);
    } else {
        struct sigaction dfl{};
        dfl.sa_handler = SIG_DFL;
        sigemptyset(&dfl.sa_mask);
        sigaction(sig, &dfl, nullptr);
        g_crash_handler_active.store(false, std::memory_order_release);
        raise(sig);
    }
}

void install_posix_crash_guard(const std::string& marker_path) {
    if (marker_path.size() >= sizeof(g_crash_marker_path)) return;
    std::memcpy(g_crash_marker_path, marker_path.c_str(), marker_path.size() + 1);
    g_crash_marker_written.store(false, std::memory_order_release);
    g_crash_handler_active.store(false, std::memory_order_release);

    // Do not clobber ART's existing alternate signal stack if already configured on this thread.
    bool have_alt_stack = false;
    stack_t existing{};
    if (sigaltstack(nullptr, &existing) == 0 && (existing.ss_flags & SS_DISABLE) == 0 &&
        existing.ss_sp != nullptr && existing.ss_size >= MINSIGSTKSZ) {
        have_alt_stack = true;
    } else {
        stack_t ss{};
        ss.ss_sp = g_alt_stack;
        ss.ss_size = sizeof(g_alt_stack);
        ss.ss_flags = 0;
        have_alt_stack = (sigaltstack(&ss, nullptr) == 0);
    }

    const int onstack_flag = have_alt_stack ? SA_ONSTACK : 0;

    // For SIGSEGV: never set SA_RESETHAND (ART relies on SIGSEGV for benign NPE/suspend/GC checks).
    // Route through libsigchain.so when loaded so ART's special handler filters benign faults first,
    // and our crash handler only executes on genuine non-ART fatal crashes.
    struct sigaction sa_segv{};
    sa_segv.sa_sigaction = &ark_crash_signal_handler;
    sigemptyset(&sa_segv.sa_mask);
    sa_segv.sa_flags = SA_SIGINFO | onstack_flag;

    bool segv_installed = false;
    if (void* sigchain = dlopen("libsigchain.so", RTLD_NOLOAD | RTLD_NOW)) {
        auto sigchain_sigaction = reinterpret_cast<SigactionFn>(dlsym(sigchain, "sigaction"));
        auto ensure_front = reinterpret_cast<EnsureFrontOfChainFn>(dlsym(sigchain, "EnsureFrontOfChain"));
        if (sigchain_sigaction) {
            if (sigchain_sigaction(SIGSEGV, &sa_segv, &g_prev_sigsegv) == 0) {
                segv_installed = true;
                if (ensure_front) ensure_front(SIGSEGV);
            }
        } else if (auto add_special = reinterpret_cast<AddSpecialSignalHandlerFn>(
                       dlsym(sigchain, "AddSpecialSignalHandlerFn"))) {
            ArkSigchainAction sc{};
            sc.sc_sigaction = &ark_sigchain_special_segv_handler;
            sigemptyset(&sc.sc_mask);
            sc.sc_flags = static_cast<uint64_t>(SA_SIGINFO | onstack_flag);
            add_special(SIGSEGV, &sc);
            segv_installed = true;
        }
        dlclose(sigchain);
    }
    if (!segv_installed) {
        sigaction(SIGSEGV, &sa_segv, &g_prev_sigsegv);
    }

    struct sigaction sa_fatal{};
    sa_fatal.sa_sigaction = &ark_crash_signal_handler;
    sigemptyset(&sa_fatal.sa_mask);
    sa_fatal.sa_flags = SA_SIGINFO | onstack_flag | SA_RESETHAND;
    sigaction(SIGABRT, &sa_fatal, &g_prev_sigabrt);
    sigaction(SIGBUS, &sa_fatal, &g_prev_sigbus);
    sigaction(SIGFPE, &sa_fatal, &g_prev_sigfpe);
}

bool is_running_under_native_bridge() {
    char prop[PROP_VALUE_MAX]{};
    const int len = __system_property_get("ro.dalvik.vm.native.bridge", prop);
    return len > 0 && std::strcmp(prop, "0") != 0;
}

#if defined(ARK_DEBUG_ALLOW_DYNAMIC_TEXT_PATCH)
using InlineProbeFn = int (*)(int);
std::atomic<void*> g_inline_probe_slot{nullptr};
std::atomic<void*> g_inline_probe_orig{nullptr};

__attribute__((noinline, used, section(".text.ark_inline_probe"), aligned(16384)))
int ark_inline_probe_target(int x) {
    volatile int a = x + 3;
    volatile int b = a * 2;
    volatile int c = b - x;
    return static_cast<int>(c);
}

// Reserve the remainder of the 16KB page so W^X code patching of ark_inline_probe_target
// can never revoke PROT_EXEC on any neighboring loader function.
__attribute__((noinline, used, section(".text.ark_inline_probe"), aligned(16384)))
void ark_inline_probe_page_guard() noexcept {}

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
#endif

void ensure_android_dir(const std::string& path) {
    // Pass 0777 (matching std::filesystem::create_directories) without calling chmod(),
    // so Android 11-15 FUSE preserves SGID (`drwxrws--- u0_aXXX ext_data_rw`) for ADB/MTP writes.
    mkdir(path.c_str(), 0777);
}

std::vector<std::pair<std::string, std::string>> read_android_apk_bundled_profiles() {
    std::vector<std::pair<std::string, std::string>> out;
    std::unique_ptr<std::FILE, decltype(&std::fclose)> maps(std::fopen("/proc/self/maps", "r"), &std::fclose);
    if (!maps) return out;

    std::unordered_set<std::string> seen_apks;
    char line[8192];
    while (std::fgets(line, sizeof(line), maps.get())) {
        const char* slash = std::strchr(line, '/');
        if (!slash) continue;
        std::string_view path(slash);
        while (!path.empty() && (path.back() == '\n' || path.back() == '\r')) path.remove_suffix(1);
        const size_t bang = path.find("!/");
        if (bang != std::string_view::npos) path = path.substr(0, bang);
        if (!path.ends_with(".apk")) continue;
        std::string apk(path);
        if (!seen_apks.insert(apk).second) continue;

        auto entries = runtime::SecureZipExtractor::read_matching_entries(
            apk, "assets/ark_profiles/", ".profile.json", 4u * 1024u * 1024u, 32u);
        for (auto& [name, content] : entries) {
            out.emplace_back(apk + "!/" + name, std::move(content));
        }
        if (!out.empty()) break;
    }
    return out;
}

} // namespace

runtime::RuntimeHostConfig make_android_runtime_config(
    JavaVM* vm,
    const std::string& base_files_dir,
    const std::string& internal_files_dir) {
    runtime::RuntimeHostConfig cfg;
    runtime::configure_first_party_extensions(cfg);
    cfg.platform = "android-arm64";
    cfg.arch = "arm64-v8a";
    cfg.base_files_dir = base_files_dir;
    cfg.private_files_dir = internal_files_dir;
    cfg.supports_private_native_dcl = !internal_files_dir.empty();
    cfg.read_bundled_profiles = &read_android_apk_bundled_profiles;
    cfg.native_bridge = is_running_under_native_bridge();
    auto dynamic_inline_gate = std::make_shared<std::atomic<bool>>(false);
    cfg.image = create_elf_binary_image("libcocos2dcpp.so");
    const auto* image_ptr = cfg.image.get();
    cfg.hook_backend = create_android_hook_backend(image_ptr, dynamic_inline_gate);
    cfg.logger = create_android_logger();
    cfg.storage = create_android_storage(base_files_dir);
    cfg.ensure_dir = &ensure_android_dir;
    cfg.install_crash_signal_handler = &install_posix_crash_guard;
    cfg.probe_inline_hooks = [image_ptr, dynamic_inline_gate](ark::core::IHookBackend& backend,
                                                              ark::core::ILogger* logger) {
        bool dynamic_ok = false;
#if defined(ARK_DEBUG_ALLOW_DYNAMIC_TEXT_PATCH)
        dynamic_inline_gate->store(true, std::memory_order_release);
        dynamic_ok = probe_inline_hooks_runtime(backend, logger);
#else
        (void)backend;
#endif
        dynamic_inline_gate->store(dynamic_ok, std::memory_order_release);
        if (image_ptr && image_ptr->aot_bridge() != nullptr) {
            if (logger) {
                logger->log(ARK_LOG_INFO, "Bootstrap",
                            std::string("AOT static bridge active on libcocos2dcpp.so (dynamic_mprotect=") +
                                (dynamic_ok ? "1" : "0") + "); inline hooks enabled");
            }
            return true;
        }
        return dynamic_ok;
    };
    cfg.http_transport = make_http_transport(vm);
    cfg.platform_adapters.set<runtime::NetCredentialStore>(
        runtime::kNetCredentialStoreKey, make_android_credential_store(vm));
    cfg.platform_adapters.set<runtime::PlatformBridgeBinder>(
        runtime::kPlatformBridgeBinderKey,
        [vm](runtime::PlatformBridgeService& bridge,
             const std::string& staging_root,
             core::ILogger* logger) {
            try_bind_platform_bridge_jni(vm, bridge, staging_root, logger);
        });
    cfg.platform_adapters.set<runtime::WebViewBinder>(
        runtime::kWebViewBinderKey,
        [vm](runtime::WebViewService& webview, core::ILogger* logger) {
            try_bind_webview_jni(vm, webview, logger);
        });
    cfg.platform_adapters.set<core::VfsApkAssetLister>(
        runtime::kApkAssetListerAdapterKey,
        make_android_apk_asset_lister(vm));
    cfg.platform_adapters.set<runtime::GlProcLoaderFn>(
        runtime::kGraphicsGlProcLoaderKey,
        [](const char* proc_name) -> void* {
            if (!proc_name) return nullptr;
#if defined(__ANDROID__)
            auto open_sys_lib = [](const char* soname) -> void* {
                void* h = dlopen(soname, RTLD_NOW | RTLD_NOLOAD);
                if (!h) h = dlopen(soname, RTLD_NOW | RTLD_LOCAL);
                return h;
            };
            static void* gles_handle = open_sys_lib("libGLESv2.so");
            static void* egl_handle = open_sys_lib("libEGL.so");
            if (gles_handle) {
                if (void* p = dlsym(gles_handle, proc_name)) return p;
            }
            using EglGetProcFn = void* (*)(const char*);
            static EglGetProcFn egl_get_proc = []() -> EglGetProcFn {
                if (egl_handle) {
                    if (void* p = dlsym(egl_handle, "eglGetProcAddress")) {
                        return reinterpret_cast<EglGetProcFn>(p);
                    }
                }
                return reinterpret_cast<EglGetProcFn>(dlsym(RTLD_DEFAULT, "eglGetProcAddress"));
            }();
            if (egl_get_proc) {
                if (void* p = egl_get_proc(proc_name)) return p;
            }
            return dlsym(RTLD_DEFAULT, proc_name);
#else
            return nullptr;
#endif
        });
    cfg.on_gl_ready_platform = [vm]() {
        init_platform_bridge_activity(vm);
    };
    auto shared_plugins = std::make_shared<std::shared_ptr<AndroidNativePlugins>>();
    cfg.create_native_plugin_loader = [shared_plugins, internal_files_dir](core::ArkLoader& loader) {
        if (!*shared_plugins) {
            *shared_plugins = std::make_shared<AndroidNativePlugins>(loader, internal_files_dir);
        }
        auto plugins = *shared_plugins;
        return [plugins](const core::ModManifest& mod, std::string& error) {
            return plugins->load(mod, error);
        };
    };
    if (!internal_files_dir.empty()) {
        cfg.create_private_dcl_loader = [shared_plugins, internal_files_dir](core::ArkLoader& loader) {
            if (!*shared_plugins) {
                *shared_plugins = std::make_shared<AndroidNativePlugins>(loader, internal_files_dir);
            }
            auto plugins = *shared_plugins;
            return [plugins](const core::ModManifest& mod,
                             std::string_view staged_dcl_path,
                             std::string_view sha256_hex,
                             std::string& error) {
                return plugins->load_private_dcl(mod, staged_dcl_path, sha256_hex, error);
            };
        };
    }
    if (!cfg.open_first_party_extension) {
        cfg.open_first_party_extension = &open_first_party_extension;
    }
    return cfg;
}

} // namespace ark::android
