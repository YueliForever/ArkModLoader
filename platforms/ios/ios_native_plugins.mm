#if defined(__APPLE__) && defined(__MACH__)

#include "ios_native_plugins.hpp"

#import <Foundation/Foundation.h>
#include <dlfcn.h>

#include <algorithm>
#include <filesystem>
#include <string>
#include <string_view>

#include "host/native_extension_lifecycle.hpp"

namespace ark::ios {
namespace {

bool is_dylib_name(std::string_view name) {
    if (!name.starts_with("lib") || !name.ends_with(".dylib") || name.size() <= 9) return false;
    for (char ch : name) {
        if (!((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
              (ch >= '0' && ch <= '9') || ch == '.' || ch == '-' || ch == '_')) {
            return false;
        }
    }
    return true;
}

std::string normalize_dylib_name(std::string_view entry_script) {
    std::string name = std::filesystem::path(entry_script).filename().string();
    if (name.empty()) return {};
    if (name.ends_with(".so")) {
        name.replace(name.size() - 3, 3, ".dylib");
    } else if (!name.ends_with(".dylib")) {
        name += ".dylib";
    }
    if (!name.starts_with("lib")) {
        name = "lib" + name;
    }
    return name;
}

std::string resolve_bundled_frameworks_path(const std::string& dylib_name) {
    @autoreleasepool {
        NSString* frameworks = NSBundle.mainBundle.privateFrameworksPath;
        if (frameworks && frameworks.UTF8String) {
            std::filesystem::path candidate = std::filesystem::path(frameworks.UTF8String) / dylib_name;
            std::error_code ec;
            if (std::filesystem::is_regular_file(candidate, ec) && !ec) {
                return candidate.string();
            }
        }
        NSString* bundle = NSBundle.mainBundle.bundlePath;
        if (bundle && bundle.UTF8String) {
            std::filesystem::path candidate = std::filesystem::path(bundle.UTF8String) / "Frameworks" / dylib_name;
            std::error_code ec;
            if (std::filesystem::is_regular_file(candidate, ec) && !ec) {
                return candidate.string();
            }
        }
    }
    return {};
}

bool open_packaged_dylib_exports(const std::string& dylib_name,
                                 void*& out_lib,
                                 ArkModApiVersionFn& out_version,
                                 ArkModInitFn& out_init,
                                 ArkModShutdownFn& out_shutdown,
                                 std::string& error, int extra_flags = 0) {
    out_lib = nullptr;
    out_version = nullptr;
    out_init = nullptr;
    out_shutdown = nullptr;

    if (!is_dylib_name(dylib_name)) {
        error = "Native extension entry must name a packaged lib*.dylib: " + dylib_name;
        return false;
    }

    // Stock iOS code-signing requires native .dylib images to live inside the signed app bundle's
    // Frameworks/ directory (resolved via @rpath/ or privateFrameworksPath).
    void* lib = nullptr;
    const std::string rpath_spec = "@rpath/" + dylib_name;
    lib = dlopen(rpath_spec.c_str(), RTLD_NOW | RTLD_LOCAL | extra_flags);
    if (!lib) {
        const std::string bundled = resolve_bundled_frameworks_path(dylib_name);
        if (!bundled.empty()) {
            lib = dlopen(bundled.c_str(), RTLD_NOW | RTLD_LOCAL | extra_flags);
        }
    }
    if (!lib) {
        const char* detail = dlerror();
        error = "Cannot open packaged iOS native extension " + dylib_name +
                (detail ? ": " + std::string(detail) : "");
        return false;
    }

    void* version = dlsym(lib, "ark_mod_min_api_version");
    void* init = dlsym(lib, "ark_mod_init");
    void* shutdown = dlsym(lib, "ark_mod_shutdown");
    Dl_info version_info{}, init_info{}, shutdown_info{};
    if (!version || !init || !shutdown ||
        !dladdr(version, &version_info) ||
        !dladdr(init, &init_info) ||
        !dladdr(shutdown, &shutdown_info) ||
        !version_info.dli_fname ||
        std::filesystem::path(version_info.dli_fname).filename() != dylib_name ||
        version_info.dli_fbase != init_info.dli_fbase ||
        version_info.dli_fbase != shutdown_info.dli_fbase) {
        error = "Packaged extension " + dylib_name +
                " must export ark_mod_min_api_version, ark_mod_init, and ark_mod_shutdown";
        dlclose(lib);
        return false;
    }

    out_lib = lib;
    out_version = reinterpret_cast<ArkModApiVersionFn>(version);
    out_init = reinterpret_cast<ArkModInitFn>(init);
    out_shutdown = reinterpret_cast<ArkModShutdownFn>(shutdown);
    return true;
}

} // namespace

bool open_first_party_extension_ios(const core::ModManifest& manifest,
                                    runtime::LoadedFirstPartyExtension& out,
                                    std::string& error) {
    out = {};
    const std::string entry = manifest.effective_native_entry();
    const std::string dylib_name = normalize_dylib_name(entry.empty() ? manifest.entry_script : entry);
    void* lib = nullptr;
    // Native call sites can already have read a detour address when it is removed.
    if (!open_packaged_dylib_exports(dylib_name, lib, out.min_api_version, out.init, out.shutdown, error,
                                     RTLD_NODELETE)) {
        return false;
    }
    out.close_library = [lib]() { dlclose(lib); };
    return true;
}

// RuntimeHost owns shutdown. User libraries stay mapped for the process lifetime.
IosNativePlugins::~IosNativePlugins() = default;

bool IosNativePlugins::load(const core::ModManifest& manifest, std::string& error) {
    const std::string raw_entry = manifest.effective_native_entry();
    const std::string dylib_name = normalize_dylib_name(raw_entry.empty() ? manifest.entry_script : raw_entry);
    void* lib = nullptr;
    ArkModApiVersionFn version_fn = nullptr;
    ArkModInitFn init_fn = nullptr;
    ArkModShutdownFn shutdown_fn = nullptr;
    if (!open_packaged_dylib_exports(dylib_name, lib, version_fn, init_fn, shutdown_fn, error)) {
        if (!raw_entry.empty() && std::filesystem::exists(raw_entry)) {
            error += " (iOS code-signing forbids dlopen from writable Documents/; package " +
                     dylib_name + " inside Payload/Arc-mobile.app/Frameworks/)";
        }
        return false;
    }
    if (std::find(libraries_.begin(), libraries_.end(), lib) != libraries_.end()) {
        error = "Packaged native plugin already attempted startup: " + dylib_name;
        dlclose(lib);
        return false;
    }

    const uint32_t required = version_fn();
    const uint32_t provided = loader_.host_api().api_version;
    if (!runtime::verify_loaded_extension_abi(manifest, required, provided, error)) {
        dlclose(lib);
        return false;
    }

    libraries_.push_back(lib);
    return loader_.initialize_native_mod(manifest, init_fn, shutdown_fn, error);
}

} // namespace ark::ios

#endif // __APPLE__ && __MACH__
