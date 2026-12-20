#pragma once

#include <cstdint>
#include <functional>
#include <mutex>
#include <string_view>
#include <vector>

#include "ark/core/activation.hpp"
#include "ark/core/core_facets.hpp"
#include "ark/core/mod_bus.hpp"
#include "ark/core/trampoline_slot_pool.hpp"
#include "ark_gameplay_api.h"
#include "ark_geometry_api.h"
#include "host/main_thread_dispatcher.hpp"

namespace ark::runtime {

class CapabilitySnapshot;
class IGameplayLaunchSourcePort;
class IGameplayPort;
class IGameplayTimingPort;
class INotePipelinePort;
class ISandboxIsolationPort;
class ITelemetryPort;
class IUiBridgePort;

struct GameplayCAbiBridgeConfig {
    IGameplayPort* gameplay = nullptr;
    IGameplayTimingPort* timing = nullptr;
    ITelemetryPort* telemetry = nullptr;
    INotePipelinePort* note_pipeline = nullptr;
    IUiBridgePort* cocos_bridge = nullptr;
    ISandboxIsolationPort* isolator = nullptr;
    const CapabilitySnapshot* capabilities = nullptr;
    core::IModBusFacet* mod_bus_facet = nullptr;
    MainThreadDispatcher* dispatcher = nullptr;

    /* Optional overrides (used by lightweight unit tests; default delegates to bound ports) */
    std::function<bool(ArkGameplaySnapshot*)> custom_get_snapshot;
    std::function<bool(int32_t)> custom_play_sfx;
    std::function<bool(std::string_view, int32_t, int32_t)> custom_launch_song;
    std::function<bool(int32_t, bool, bool)> custom_seek_to_ms;
};

/**
 * Gameplay & Geometry ModBus C-ABI Exporter.
 *
 * Owned directly by the `gameplay` kernel module so `ark:gameplay` (`ArkGameplayAPI`) and
 * `ark:geometry` (`ArkGeometryAPI`) are exported by their domain owner without a central hub.
 */
class GameplayCAbiBridge {
public:
    explicit GameplayCAbiBridge(GameplayCAbiBridgeConfig config);
    ~GameplayCAbiBridge();

    GameplayCAbiBridge(const GameplayCAbiBridge&) = delete;
    GameplayCAbiBridge& operator=(const GameplayCAbiBridge&) = delete;

    bool export_to_mod_bus(core::ModBus& bus);
    void unexport();

    void dispatch_note_judged(const ArkNoteJudgedInfo& info);
    bool export_geometry(bool with_touch_reader);
    [[nodiscard]] const ArkGameplayAPI& gameplay_api() const noexcept { return gameplay_api_; }
    [[nodiscard]] const ArkGeometryAPI& geometry_api() const noexcept { return geometry_api_; }
    [[nodiscard]] bool geometry_exported() const noexcept { return geometry_exported_; }

    static GameplayCAbiBridge* active_instance() noexcept;

private:
    struct NoteSubscription {
        uint64_t handle = 0;
        ArkNoteJudgedCallback cb = nullptr;
        void* user_data = nullptr;
        core::OwnerToken owner;
        std::shared_ptr<std::atomic<bool>> subscribed = std::make_shared<std::atomic<bool>>(true);
    };

    void init_tables();
    [[nodiscard]] IGameplayLaunchSourcePort* launch_source() const noexcept;

    GameplayCAbiBridgeConfig cfg_;
    core::ModBus* bus_ = nullptr;
    bool gameplay_exported_ = false;
    bool geometry_exported_ = false;
    ArkGameplayAPI gameplay_api_{};
    ArkGeometryAPI geometry_api_{};

    core::ResourceDomain ownership_;
    std::mutex sub_mutex_;
    uint64_t next_sub_handle_ = 1;
    std::vector<NoteSubscription> note_subs_;
    core::ServiceInstanceSlot<GameplayCAbiBridge>::Guard active_guard_;
};

} // namespace ark::runtime
