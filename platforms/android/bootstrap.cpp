#include <android/log.h>
#include <fcntl.h>
#include <linux/fs.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <cerrno>
#include <filesystem>
#include <memory>
#include <mutex>

#include "android_entrypoint.hpp"
#include "android_hal.hpp"
#include "android_runtime_config.hpp"
#include "ark/core/loader.hpp"
#include "host/runtime_host.hpp"

namespace ark::android {
namespace {

std::once_flag g_init_once;
std::unique_ptr<runtime::RuntimeHost> g_host;

void stage_hascome_video(const core::VirtualFileSystem& vfs, const std::string& internal_files_dir) {
    if (internal_files_dir.empty()) return;

    // Android 7.3.1c opens this private path before verifying the video.
    namespace fs = std::filesystem;
    const auto directory = fs::path(internal_files_dir) / "dl";
    const auto target = directory / "hascome_video.mp4";
    std::error_code error;
    if (fs::exists(target, error) || error) return;

    const auto source = vfs.resolve("songs/hascome/video.mp4");
    if (!source || source->is_virtual_alias) return;

    fs::create_directories(directory, error);
    if (error) {
        __android_log_print(ANDROID_LOG_WARN, "ArkModLoader/Bootstrap",
                            "Could not create the video directory: %s", error.message().c_str());
        return;
    }

    const auto staged = directory / ("hascome_video.ark-" + std::to_string(getpid()) + ".tmp");
    if (fs::copy_file(source->host_path, staged, fs::copy_options::overwrite_existing, error)) {
        if (syscall(SYS_renameat2, AT_FDCWD, staged.c_str(), AT_FDCWD, target.c_str(), RENAME_NOREPLACE) == 0) {
            __android_log_write(ANDROID_LOG_INFO, "ArkModLoader/Bootstrap",
                                "Staged external hascome video for direct file access");
            return;
        }
        if (errno != EEXIST) error.assign(errno, std::generic_category());
    }
    if (error) {
        __android_log_print(ANDROID_LOG_WARN, "ArkModLoader/Bootstrap",
                            "Could not stage the external video: %s", error.message().c_str());
    }
    std::error_code cleanup_error;
    fs::remove(staged, cleanup_error);
}

} // namespace

void start_android_loader(const AndroidEntrypoint& entrypoint) {
    std::call_once(g_init_once, [&entrypoint]() {
        const auto [vm, base_files_dir, internal_files_dir] = entrypoint.resolve();
        if (base_files_dir.empty()) {
            __android_log_write(ANDROID_LOG_ERROR, "ArkModLoader/Bootstrap",
                                "Loader startup skipped: Android app storage directory is unavailable");
            return;
        }

        install_android_atrace_sink();
        g_host = std::make_unique<runtime::RuntimeHost>();
        const auto s = g_host->start(make_android_runtime_config(vm, base_files_dir, internal_files_dir));
        if (s.binding_profile_id == "android-arm64-bddf7389" && g_host->loader()) {
            stage_hascome_video(g_host->loader()->vfs(), internal_files_dir);
        }

        __android_log_print(
            (s.healthy && !s.safe_mode) ? ANDROID_LOG_INFO : ANDROID_LOG_WARN,
            "ArkModLoader/Bootstrap",
            "Ready v%s: dir=%s safe_mode=%d bridge=%d mods=%zu/%zu quarantined=%zu modules=%zu/%zu cov=%.0f%% degraded=%zu boot_ms=%.1f(early=%.1f p0=%.1f p1=%.1f lua=%.1f mods=%.1f) vfs=%d touch=%d dtick=%d scenes=%zu song_sel=%d telemetry=%d fmod=%d note_vt=%d set_hook=%d iso_sigs=%d iso_hook=%d anomalies=%zu launch=%d sandbox=%d",
            ARK_LOADER_VERSION,
            base_files_dir.c_str(),
            s.safe_mode ? 1 : 0,
            s.native_bridge ? 1 : 0,
            s.reload.loaded,
            s.reload.discovered,
            s.reload.quarantined,
            s.modules_hooked,
            s.modules_initialized,
            s.binding_coverage_ratio() * 100.0,
            s.capability_graph.degraded_modules.size(),
            static_cast<double>(s.boot_timings.total_boot_us) / 1000.0,
            static_cast<double>(s.boot_timings.early_init_us) / 1000.0,
            static_cast<double>(s.boot_timings.phase0_hooks_us) / 1000.0,
            static_cast<double>(s.boot_timings.phase1_hooks_us) / 1000.0,
            static_cast<double>(s.boot_timings.script_host_us) / 1000.0,
            static_cast<double>(s.boot_timings.initial_mods_us) / 1000.0,
            s.health("vfs") ? 1 : 0,
            s.health("touch") ? 1 : 0,
            s.health("director_tick") ? 1 : 0,
            s.counter("scene_hooks"),
            s.health("song_select") ? 1 : 0,
            s.health("telemetry") ? 1 : 0,
            s.health("fmod") ? 1 : 0,
            s.health("note_vt") ? 1 : 0,
            s.health("settings_inline") ? 1 : 0,
            s.health("iso_sigs") ? 1 : 0,
            s.health("iso_inline") ? 1 : 0,
            s.counter("anomaly_hooks"),
            s.health("launch") ? 1 : 0,
            static_cast<int>(s.reload.effective_sandbox));
    });
}

} // namespace ark::android

extern "C" {

__attribute__((visibility("default")))
const ArkHostAPI* ark_get_host_api(void) {
    auto* loader = ark::core::ArkLoader::active_instance();
    return loader ? &loader->host_api() : nullptr;
}

__attribute__((constructor))
static void ark_android_ctor(void) {
    __android_log_write(ANDROID_LOG_INFO, "ArkModLoader/Bootstrap", "libarkloader.so mapped (.init_array)");
}

} // extern "C"
