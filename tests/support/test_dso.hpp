#pragma once

#include <memory>
#include <string>

#include "host/runtime_host.hpp"

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#ifdef far
#undef far
#endif
#ifdef near
#undef near
#endif
#else
#include <dlfcn.h>
#endif

namespace ark::tests {

class ScopedDynamicLibrary {
public:
    ScopedDynamicLibrary() = default;
    ~ScopedDynamicLibrary() { close(); }

    ScopedDynamicLibrary(const ScopedDynamicLibrary&) = delete;
    ScopedDynamicLibrary& operator=(const ScopedDynamicLibrary&) = delete;

    bool open(const std::string& path, std::string* out_error = nullptr) {
        close();
#if defined(_WIN32)
        // CMake emits UTF-8 plugin paths, independent of the Windows ANSI code page.
        const int size = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path.c_str(), -1, nullptr, 0);
        std::wstring wide(size, L'\0');
        if (size && MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path.c_str(), -1, wide.data(), size)) {
            handle_ = LoadLibraryW(wide.c_str());
        }
        if (!handle_ && out_error) {
            *out_error = "LoadLibraryW failed for " + path + " (err=" + std::to_string(GetLastError()) + ")";
        }
#else
        handle_ = dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
        if (!handle_ && out_error) {
            const char* err = dlerror();
            *out_error = "dlopen failed for " + path + (err ? (": " + std::string(err)) : "");
        }
#endif
        return handle_ != nullptr;
    }

    template <typename Fn>
    Fn symbol(const char* name) const noexcept {
        if (!handle_ || !name) return nullptr;
#if defined(_WIN32)
        return reinterpret_cast<Fn>(GetProcAddress(static_cast<HMODULE>(handle_), name));
#else
        return reinterpret_cast<Fn>(dlsym(handle_, name));
#endif
    }

    void close() noexcept {
        if (!handle_) return;
#if defined(_WIN32)
        FreeLibrary(static_cast<HMODULE>(handle_));
#else
        dlclose(handle_);
#endif
        handle_ = nullptr;
    }

    [[nodiscard]] bool is_open() const noexcept { return handle_ != nullptr; }

private:
    void* handle_ = nullptr;
};

inline const char* resolve_test_first_party_plugin_path(const core::ModManifest& manifest) noexcept {
    const std::string_view entry = manifest.entry_script;
    const std::string_view id = manifest.id;
#ifdef ARK_EXT_LIVE_ART_PLUGIN_PATH
    if (id == "ark.live_art" || entry.find("ark_live_art_ext") != std::string_view::npos) return ARK_EXT_LIVE_ART_PLUGIN_PATH;
#endif
#ifdef ARK_EXT_WORLD_PLUGIN_PATH
    if (id == "ark.world" || entry.find("ark_world_ext") != std::string_view::npos) return ARK_EXT_WORLD_PLUGIN_PATH;
#endif
#ifdef ARK_EXT_PARTNERS_PLUGIN_PATH
    if (id == "ark.partners" || entry.find("ark_partners_ext") != std::string_view::npos) return ARK_EXT_PARTNERS_PLUGIN_PATH;
#endif
#ifdef ARK_EXT_STORY_PLUGIN_PATH
    if (id == "ark.story" || entry.find("ark_story_ext") != std::string_view::npos) return ARK_EXT_STORY_PLUGIN_PATH;
#endif
#ifdef ARK_EXT_SCENECONTROL_PLUGIN_PATH
    if (id == "ark.scenecontrol" || entry.find("ark_scenecontrol_ext") != std::string_view::npos) return ARK_EXT_SCENECONTROL_PLUGIN_PATH;
#endif
#ifdef ARK_EXT_MODES_PLUGIN_PATH
    if (id == "ark.modes" || entry.find("ark_modes_ext") != std::string_view::npos) return ARK_EXT_MODES_PLUGIN_PATH;
#endif
#ifdef ARK_EXT_REPLAY_PLUGIN_PATH
    if (id == "ark.replay" || entry.find("ark_replay_ext") != std::string_view::npos) return ARK_EXT_REPLAY_PLUGIN_PATH;
#endif
#ifdef ARK_EXT_DIAGNOSTICS_PLUGIN_PATH
    if (id == "ark.diagnostics" || entry.find("ark_diagnostics_ext") != std::string_view::npos) return ARK_EXT_DIAGNOSTICS_PLUGIN_PATH;
#endif
#ifdef ARK_EXT_UPDATER_PLUGIN_PATH
    if (id == "ark.updater" || entry.find("ark_updater_ext") != std::string_view::npos) return ARK_EXT_UPDATER_PLUGIN_PATH;
#endif
    return nullptr;
}

inline std::function<bool(const core::ModManifest&,
                          runtime::LoadedFirstPartyExtension&,
                          std::string&)>
make_test_first_party_dso_opener() {
    return [](const core::ModManifest& manifest,
              runtime::LoadedFirstPartyExtension& out,
              std::string& error) -> bool {
        out = {};
        const char* plugin_path = resolve_test_first_party_plugin_path(manifest);
        if (!plugin_path) {
            error = "unknown test first-party extension: " + manifest.id;
            return false;
        }
        auto lib = std::make_shared<ScopedDynamicLibrary>();
        if (!lib->open(plugin_path, &error)) {
            return false;
        }
        out.min_api_version = lib->symbol<ArkModApiVersionFn>("ark_mod_min_api_version");
        out.init = lib->symbol<ArkModInitFn>("ark_mod_init");
        out.shutdown = lib->symbol<ArkModShutdownFn>("ark_mod_shutdown");
        if (!out.min_api_version || !out.init || !out.shutdown) {
            error = "missing C-ABI plugin exports in " + std::string(plugin_path);
            lib->close();
            return false;
        }
        out.close_library = [lib]() mutable { lib->close(); };
        return true;
    };
}

} // namespace ark::tests
