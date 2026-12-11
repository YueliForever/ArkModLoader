#include "android_native_plugins.hpp"

#include <dlfcn.h>
#include <algorithm>
#include <filesystem>
#include <string_view>

#include "data/private_native_dcl.hpp"
#include "host/native_extension_lifecycle.hpp"

namespace ark::android {
namespace {

bool is_library_name(std::string_view name) {
    if (!name.starts_with("lib") || !name.ends_with(".so") || name.size() <= 6) return false;
    for (auto ch : name) {
        if (!((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
              (ch >= '0' && ch <= '9') || ch == '.' || ch == '-' || ch == '_')) return false;
    }
    return true;
}

std::string normalize_soname(std::string_view entry_script) {
    std::string soname = std::filesystem::path(entry_script).filename().string();
    if (!soname.empty() && !soname.starts_with("lib")) {
        soname = "lib" + soname;
    }
    if (!soname.empty() && !soname.ends_with(".so")) {
        soname += ".so";
    }
    return soname;
}

bool open_packaged_library_exports(const std::string& soname,
                                   void*& out_lib,
                                   ArkModApiVersionFn& out_version,
                                   ArkModInitFn& out_init,
                                   ArkModShutdownFn& out_shutdown,
                                   std::string& error, int extra_flags = 0) {
    out_lib = nullptr;
    out_version = nullptr;
    out_init = nullptr;
    out_shutdown = nullptr;

    if (!is_library_name(soname)) {
        error = "Native extension entry must name a packaged lib*.so: " + soname;
        return false;
    }

    // The APK's linker namespace resolves packaged DSOs by soname.
    void* lib = dlopen(soname.c_str(), RTLD_NOW | RTLD_LOCAL | extra_flags);
    if (!lib) {
        const char* detail = dlerror();
        error = "Cannot open packaged native extension " + soname + (detail ? ": " + std::string(detail) : "");
        return false;
    }

    auto* version = dlsym(lib, "ark_mod_min_api_version");
    auto* init = dlsym(lib, "ark_mod_init");
    auto* shutdown = dlsym(lib, "ark_mod_shutdown");
    Dl_info version_info{}, init_info{}, shutdown_info{};
    if (!version || !init || !shutdown || !dladdr(version, &version_info) ||
        !dladdr(init, &init_info) || !dladdr(shutdown, &shutdown_info) ||
        !version_info.dli_fname || std::filesystem::path(version_info.dli_fname).filename() != soname ||
        version_info.dli_fbase != init_info.dli_fbase || version_info.dli_fbase != shutdown_info.dli_fbase) {
        error = "Packaged extension " + soname +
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

bool open_first_party_extension(const core::ModManifest& manifest,
                                runtime::LoadedFirstPartyExtension& out,
                                std::string& error) {
    out = {};
    const std::string entry = manifest.effective_native_entry();
    const std::string soname = normalize_soname(entry.empty() ? manifest.entry_script : entry);
    void* lib = nullptr;
    // Native call sites can already have read a detour address when it is removed.
    if (!open_packaged_library_exports(soname, lib, out.min_api_version, out.init, out.shutdown, error,
                                       RTLD_NODELETE)) {
        return false;
    }
    out.close_library = [lib]() { dlclose(lib); };
    return true;
}

AndroidNativePlugins::~AndroidNativePlugins() {
    loader_.shutdown_native_mods();
    // The process owns these mappings after init, even if a render snapshot
    // still holds a callback during teardown.
}

bool AndroidNativePlugins::load(const core::ModManifest& manifest, std::string& error) {
    const std::string raw_entry = manifest.effective_native_entry();
    const std::string name = std::filesystem::path(raw_entry.empty() ? manifest.entry_script : raw_entry).filename().string();
    void* lib = nullptr;
    ArkModApiVersionFn version_fn = nullptr;
    ArkModInitFn init_fn = nullptr;
    ArkModShutdownFn shutdown_fn = nullptr;
    if (!open_packaged_library_exports(name, lib, version_fn, init_fn, shutdown_fn, error)) {
        if (!raw_entry.empty() && std::filesystem::exists(raw_entry)) {
            error += " (Android API 29+ SELinux W^X restricts dlopen from writable app/external storage; package " +
                     name + " inside APK lib/arm64-v8a/)";
        }
        return false;
    }
    if (std::find(libraries_.begin(), libraries_.end(), lib) != libraries_.end()) {
        error = "Packaged native plugin already attempted startup: " + name;
        dlclose(lib);
        return false;
    }

    const uint32_t required = version_fn();
    const uint32_t provided = loader_.host_api().api_version;
    if (!runtime::verify_loaded_extension_abi(manifest, required, provided, error)) {
        dlclose(lib);
        return false;
    }

    // Keep the DSO mapped after init, including a rejected init, until process teardown.
    libraries_.push_back(lib);
    return loader_.initialize_native_mod(manifest, init_fn, shutdown_fn, error);
}

bool AndroidNativePlugins::load_private_dcl(const core::ModManifest& manifest,
                                            std::string_view staged_dcl_path,
                                            std::string_view expected_sha256,
                                            std::string& error) {
    if (private_files_dir_.empty() || staged_dcl_path.empty()) {
        error = "App-private internal storage is unavailable for Android 0400 read-only DCL";
        return false;
    }

    const std::filesystem::path dcl_path(staged_dcl_path);
    const std::filesystem::path cache_dir =
        runtime::data::PrivateNativeDclStore::native_cache_dir(private_files_dir_);

    // Defense-in-depth before dlopen: verify 0400 read-only mode, non-symlink containment
    // inside `/data/user/0/<pkg>/files/native_cache/`, and exact SHA-256 match.
    if (!runtime::data::PrivateNativeDclStore::verify_readonly_dcl_file(
            dcl_path, cache_dir, expected_sha256, &error)) {
        return false;
    }

    const std::string path_str = dcl_path.string();
    void* lib = dlopen(path_str.c_str(), RTLD_NOW | RTLD_LOCAL);
    if (!lib) {
        const char* detail = dlerror();
        error = "dlopen failed for read-only private DCL " + dcl_path.filename().string() +
                (detail ? ": " + std::string(detail) : "");
        return false;
    }

    auto* version = dlsym(lib, "ark_mod_min_api_version");
    auto* init = dlsym(lib, "ark_mod_init");
    auto* shutdown = dlsym(lib, "ark_mod_shutdown");
    Dl_info version_info{}, init_info{}, shutdown_info{};
    const std::string expected_fname = dcl_path.filename().string();
    if (!version || !init || !shutdown ||
        !dladdr(version, &version_info) ||
        !dladdr(init, &init_info) ||
        !dladdr(shutdown, &shutdown_info) ||
        !version_info.dli_fname ||
        std::filesystem::path(version_info.dli_fname).filename() != expected_fname ||
        version_info.dli_fbase != init_info.dli_fbase ||
        version_info.dli_fbase != shutdown_info.dli_fbase) {
        error = "Private DCL extension " + expected_fname +
                " must export ark_mod_min_api_version, ark_mod_init, and ark_mod_shutdown";
        dlclose(lib);
        return false;
    }

    if (std::find(libraries_.begin(), libraries_.end(), lib) != libraries_.end()) {
        error = "Private DCL native plugin already attempted startup: " + expected_fname;
        dlclose(lib);
        return false;
    }

    auto version_fn = reinterpret_cast<ArkModApiVersionFn>(version);
    auto init_fn = reinterpret_cast<ArkModInitFn>(init);
    auto shutdown_fn = reinterpret_cast<ArkModShutdownFn>(shutdown);
    const uint32_t required = version_fn();
    const uint32_t provided = loader_.host_api().api_version;
    if (!runtime::verify_loaded_extension_abi(manifest, required, provided, error)) {
        dlclose(lib);
        return false;
    }

    // Keep the DSO mapped after init until process teardown.
    libraries_.push_back(lib);
    return loader_.initialize_native_mod(manifest, init_fn, shutdown_fn, error);
}

} // namespace ark::android
