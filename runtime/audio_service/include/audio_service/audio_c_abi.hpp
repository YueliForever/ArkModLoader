#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>

#include "ark/core/activation.hpp"
#include "ark/core/mod_bus.hpp"
#include "ark/core/trampoline_slot_pool.hpp"
#include "ark_audio_api.h"

namespace ark::runtime {

class FmodAudioService;
class ISandboxIsolationPort;

struct AudioCAbiBridgeConfig {
    FmodAudioService* audio = nullptr;
    ISandboxIsolationPort* isolation = nullptr;
    std::function<core::OwnerToken(const ArkModContext*)> authenticate_context;
    std::function<std::optional<std::string>(std::string_view)> vfs_resolver;
    std::function<bool(int32_t)> play_ui_sfx;
    std::function<bool()> is_main_thread;
};

/**
 * Independent C-ABI exporter for `ArkAudioAPI` (`"ark"`, `"audio"`, v1.0).
 * Owned and exported directly by `AudioModule`, keeping `c_abi_bridge` domain-free.
 */
class AudioCAbiBridge final {
public:
    explicit AudioCAbiBridge(AudioCAbiBridgeConfig cfg);
    ~AudioCAbiBridge();

    AudioCAbiBridge(const AudioCAbiBridge&) = delete;
    AudioCAbiBridge& operator=(const AudioCAbiBridge&) = delete;

    bool export_to_mod_bus(core::ModBus& bus);
    void unexport();
    [[nodiscard]] bool exported() const noexcept { return exported_; }
    void set_play_ui_sfx(std::function<bool(int32_t)> fn) {
        std::lock_guard lock(mutex_);
        cfg_.play_ui_sfx = std::move(fn);
    }

    static AudioCAbiBridge* active_instance() noexcept;

private:
    core::OwnerToken resolve_caller(const ArkModContext* ctx, int32_t& out_err) const noexcept;
    bool check_main_thread() const noexcept;

    AudioCAbiBridgeConfig cfg_;
    ArkAudioAPI api_{};
    core::ModBus* bus_ = nullptr;
    bool exported_ = false;
    core::ServiceInstanceSlot<AudioCAbiBridge>::Guard active_guard_;
    mutable std::mutex mutex_;
    std::unordered_map<uint64_t, std::shared_ptr<std::atomic<bool>>> c_state_subs_;
    std::unordered_map<uint64_t, std::shared_ptr<std::atomic<bool>>> c_resolvers_;
};

} // namespace ark::runtime
