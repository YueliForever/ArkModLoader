#if defined(__APPLE__) && defined(__MACH__)

#include <Foundation/Foundation.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <mach-o/dyld.h>
#include <mach-o/getsect.h>
#include <mach-o/loader.h>
#include <os/log.h>
#include <signal.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cstring>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>

#include "ark/core/crash_breadcrumb.hpp"
#include "ark/core/hal.hpp"
#include "ark/core/loader.hpp"
#include "extensions/first_party_extensions.hpp"
#include "host/runtime_host.hpp"

namespace ark::ios {

namespace {

std::string uuid_to_hex(const uint8_t uuid[16]) {
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out;
    out.reserve(32);
    for (int i = 0; i < 16; ++i) {
        out.push_back(kHex[(uuid[i] >> 4) & 0xF]);
        out.push_back(kHex[uuid[i] & 0xF]);
    }
    return out;
}

void ensure_ios_dir(const std::string& dir) {
    if (dir.empty()) return;
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
}

// Async-signal-safe crash attribution state (matches Android POSIX CrashBreadcrumb contract)
char g_ios_crash_marker_path[512]{};
struct sigaction g_ios_prev_sigsegv{};
struct sigaction g_ios_prev_sigabrt{};
struct sigaction g_ios_prev_sigbus{};
struct sigaction g_ios_prev_sigfpe{};
alignas(16) uint8_t g_ios_alt_stack[65536]{};

void ark_ios_crash_signal_handler(int sig, siginfo_t* info, void* uctx) {
    if (g_ios_crash_marker_path[0] != '\0') {
        const int fd = open(g_ios_crash_marker_path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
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
    if (sig == SIGSEGV) prev = &g_ios_prev_sigsegv;
    else if (sig == SIGABRT) prev = &g_ios_prev_sigabrt;
    else if (sig == SIGBUS) prev = &g_ios_prev_sigbus;
    else if (sig == SIGFPE) prev = &g_ios_prev_sigfpe;

    if (prev && (prev->sa_flags & SA_SIGINFO) && prev->sa_sigaction) {
        prev->sa_sigaction(sig, info, uctx);
    } else if (prev && prev->sa_handler != SIG_DFL && prev->sa_handler != SIG_IGN) {
        prev->sa_handler(sig);
    } else {
        signal(sig, SIG_DFL);
        raise(sig);
    }
}

void install_ios_crash_guard(const std::string& marker_path) {
    if (marker_path.size() >= sizeof(g_ios_crash_marker_path)) return;
    std::memcpy(g_ios_crash_marker_path, marker_path.c_str(), marker_path.size() + 1);

    stack_t ss{};
    ss.ss_sp = g_ios_alt_stack;
    ss.ss_size = sizeof(g_ios_alt_stack);
    ss.ss_flags = 0;
    sigaltstack(&ss, nullptr);

    struct sigaction sa{};
    sa.sa_sigaction = &ark_ios_crash_signal_handler;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = SA_SIGINFO | SA_ONSTACK | SA_RESETHAND;
    sigaction(SIGSEGV, &sa, &g_ios_prev_sigsegv);
    sigaction(SIGABRT, &sa, &g_ios_prev_sigabrt);
    sigaction(SIGBUS, &sa, &g_ios_prev_sigbus);
    sigaction(SIGFPE, &sa, &g_ios_prev_sigfpe);
}

class MachOBinaryImage final : public core::IBinaryImage {
public:
    MachOBinaryImage() { discover_main_executable(); }

    std::string image_name() const override { return image_name_; }
    std::string build_id() const override { return uuid_; }
    uintptr_t base_address() const override { return base_addr_; }

    std::optional<core::SectionView> text_section() const override {
        return text_.valid() ? std::optional<core::SectionView>(text_) : std::nullopt;
    }

    std::optional<core::SectionView> rodata_section() const override {
        return rodata_.valid() ? std::optional<core::SectionView>(rodata_) : std::nullopt;
    }

    std::optional<core::SectionView> relro_section() const override {
        return relro_.valid() ? std::optional<core::SectionView>(relro_) : std::nullopt;
    }

    void* find_exported_symbol(std::string_view symbol_name) const override {
        std::string sym(symbol_name);
        return dlsym(RTLD_DEFAULT, sym.c_str());
    }

    uintptr_t find_module_base(std::string_view module_name) const override {
        if (module_name.empty() || image_name_.find(module_name) != std::string::npos) {
            return base_addr_;
        }
        const uint32_t count = _dyld_image_count();
        for (uint32_t i = 0; i < count; ++i) {
            const char* name = _dyld_get_image_name(i);
            if (name && std::string_view(name).find(module_name) != std::string_view::npos) {
                return reinterpret_cast<uintptr_t>(_dyld_get_image_header(i));
            }
        }
        return 0;
    }

    void* find_module_symbol(std::string_view module_name,
                             std::string_view symbol_name) const override {
        if (module_name.empty()) {
            return find_exported_symbol(symbol_name);
        }
        return dlsym(RTLD_DEFAULT, std::string(symbol_name).c_str());
    }

    std::optional<uintptr_t> read_relro_pointer(uintptr_t slot_vaddr) const override {
        if (!relro_.contains_vaddr(slot_vaddr) ||
            (slot_vaddr + sizeof(uintptr_t)) > (relro_.vaddr + relro_.size)) {
            return std::nullopt;
        }
        uintptr_t val = 0;
        std::memcpy(&val, reinterpret_cast<const void*>(slot_vaddr), sizeof(val));
        return val;
    }

private:
    void discover_main_executable() {
        const auto* header = reinterpret_cast<const mach_header_64*>(_dyld_get_image_header(0));
        if (!header) return;
        const char* name = _dyld_get_image_name(0);
        image_name_ = name ? name : "main_macho";
        base_addr_ = reinterpret_cast<uintptr_t>(header);

        // Extract LC_UUID as build_id
        const uint8_t* cmd_ptr = reinterpret_cast<const uint8_t*>(header + 1);
        for (uint32_t i = 0; i < header->ncmds; ++i) {
            const auto* lc = reinterpret_cast<const load_command*>(cmd_ptr);
            if (lc->cmd == LC_UUID) {
                const auto* ucmd = reinterpret_cast<const uuid_command*>(cmd_ptr);
                uuid_ = uuid_to_hex(ucmd->uuid);
                break;
            }
            cmd_ptr += lc->cmdsize;
        }

        unsigned long sz = 0;
        if (uint8_t* p = getsectiondata(header, "__TEXT", "__text", &sz)) {
            text_ = core::SectionView{"__TEXT,__text", reinterpret_cast<uintptr_t>(p), p, sz};
        }
        if (uint8_t* p = getsectiondata(header, "__TEXT", "__const", &sz)) {
            rodata_ = core::SectionView{"__TEXT,__const", reinterpret_cast<uintptr_t>(p), p, sz};
        }
        if (uint8_t* p = getsectiondata(header, "__DATA_CONST", "__const", &sz)) {
            relro_ = core::SectionView{"__DATA_CONST,__const", reinterpret_cast<uintptr_t>(p), p, sz};
        }
    }

    std::string image_name_;
    std::string uuid_;
    uintptr_t base_addr_ = 0;
    core::SectionView text_;
    core::SectionView rodata_;
    core::SectionView relro_;
};

/**
 * Non-jailbreak iOS W^X-safe hook backend:
 * Prefers ShadowVTable (heap vptr swap) and fishhook GOT rebinding; explicitly disables
 * InlineCode patching when W^X code signing is enforced.
 */
class NonJailbreakHookBackend final : public core::IHookBackend {
public:
    bool supports_strategy(core::HookStrategy strategy) const noexcept override {
        return strategy == core::HookStrategy::ShadowVTable ||
               strategy == core::HookStrategy::GotPlt;
    }

    core::HookHandle hook_vtable_slot(void** /*slot*/, void* /*replacement*/) override {
        // Direct __DATA_CONST mutation is avoided on stock iOS; use ShadowVTable per-instance instead.
        return {};
    }

    bool unhook(const core::HookHandle& /*handle*/) override { return false; }
};

class IosLogger final : public core::ILogger {
public:
    void log(ArkLogLevel /*level*/, std::string_view tag, std::string_view msg) override {
        os_log(OS_LOG_DEFAULT, "[ArkModLoader/%{public}.*s] %{public}.*s",
               static_cast<int>(tag.size()), tag.data(),
               static_cast<int>(msg.size()), msg.data());
    }
};

class IosStorageProvider final : public core::IStorageProvider {
public:
    explicit IosStorageProvider(std::string base_dir) : base_dir_(std::move(base_dir)) {}

    std::string mods_root_dir() const override { return base_dir_ + "/mods"; }
    std::string cache_dir() const override { return base_dir_ + "/cache"; }
    std::string logs_dir() const override { return base_dir_ + "/logs"; }

    bool file_exists(std::string_view host_path) const override {
        std::string p(host_path);
        struct stat st{};
        return stat(p.c_str(), &st) == 0 && S_ISREG(st.st_mode);
    }

private:
    std::string base_dir_;
};

std::string resolve_ios_documents_dir() {
    @autoreleasepool {
        NSArray<NSString*>* paths =
            NSSearchPathForDirectoriesInDomains(NSDocumentDirectory, NSUserDomainMask, YES);
        NSString* docs = paths.firstObject ?: @"";
        const char* utf8 = docs.UTF8String;
        return std::string(utf8 ? utf8 : "") + "/ArkModLoader";
    }
}

std::once_flag g_ios_init_once;
std::unique_ptr<ark::runtime::RuntimeHost> g_ios_host;

} // namespace

__attribute__((constructor))
static void ark_ios_ctor() {
    std::call_once(g_ios_init_once, []() {
        const std::string base_dir = resolve_ios_documents_dir();

        ark::runtime::RuntimeHostConfig cfg;
        ark::runtime::configure_first_party_extensions(cfg);
        cfg.platform = "ios-arm64";
        cfg.arch = "arm64";
        cfg.base_files_dir = base_dir;
        cfg.native_bridge = false;
        cfg.image = std::make_unique<MachOBinaryImage>();
        cfg.hook_backend = std::make_unique<NonJailbreakHookBackend>();
        cfg.logger = std::make_unique<IosLogger>();
        cfg.storage = std::make_unique<IosStorageProvider>(base_dir);
        cfg.ensure_dir = &ensure_ios_dir;
        cfg.install_crash_signal_handler = &install_ios_crash_guard;

        g_ios_host = std::make_unique<ark::runtime::RuntimeHost>();
        const auto s = g_ios_host->start(std::move(cfg));
        os_log(OS_LOG_DEFAULT,
               "[ArkModLoader/iOS] Ready v%{public}s: modules=%zu/%zu safe_mode=%d",
               ARK_LOADER_VERSION, s.modules_hooked, s.modules_initialized, s.safe_mode ? 1 : 0);
    });
}

} // namespace ark::ios

extern "C" {

__attribute__((visibility("default")))
const ArkHostAPI* ark_get_host_api(void) {
    auto* loader = ark::core::ArkLoader::active_instance();
    return loader ? &loader->host_api() : nullptr;
}

} // extern "C"

#endif
