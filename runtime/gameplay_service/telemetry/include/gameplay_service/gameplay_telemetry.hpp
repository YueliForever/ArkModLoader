#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string_view>
#include <vector>

#include "ark/core/native_hook_registry.hpp"
#include "ark/core/rtti_resolver.hpp"
#include "game/views/gameplay_views.hpp"
#include "gameplay_service/telemetry_port.hpp"

namespace ark::runtime {

using NoteJudgedListener = std::function<void(int judge_type, int early_late, const GameplayTelemetry&)>;
using NoteJudgedDetailListener = std::function<void(const NoteJudgedEvent&, const GameplayTelemetry&)>;
using FrameTickListener = std::function<void(float dt)>;
using GameFinishListener = std::function<void(void* game_scene, bool is_early_or_lost)>;

// GameScene frame, pause and note judgement telemetry, with native pause/finish controls.
class GameplayTelemetryService : public ITelemetryPort {
public:
    GameplayTelemetryService(const core::RttiResolver& resolver,
                             core::NativeHookRegistry& hook_registry,
                             core::ILogger* logger = nullptr);
    ~GameplayTelemetryService() override;

    GameplayTelemetryService(const GameplayTelemetryService&) = delete;
    GameplayTelemetryService& operator=(const GameplayTelemetryService&) = delete;

    void set_bindings(std::shared_ptr<const bindings::ResolvedBindings> bindings);
    bool install(ArkSandboxMode sandbox_mode, const core::IBinaryImage* image = nullptr);
    bool install_on_vtable(void** vtable_base, size_t slot_count, ArkSandboxMode sandbox_mode,
                           void** model_delegate_vtable = nullptr);
    void uninstall();

    void set_note_vtables(uintptr_t tap_vt,
                          uintptr_t hold_vt,
                          uintptr_t arc_vt,
                          uintptr_t arctap_vt,
                          uintptr_t flick_vt = 0) noexcept;

    void set_sandbox_mode(ArkSandboxMode mode) noexcept;

    void begin_run(void* scene, uint64_t run) override;
    void reset_telemetry(bool paused = false) override;
    void clear_active_scene(void* scene = nullptr) noexcept override;
    [[nodiscard]] GameplayTelemetry telemetry() const override;

    bool request_pause(bool paused, bool show_overlay = true) override;
    bool request_pause_for_scene(void* scene, bool paused, bool show_overlay) override;

    bool set_finish_suppressed(void* scene, bool suppressed) noexcept override;
    [[nodiscard]] bool is_finish_suppressed(const void* scene) const noexcept override;

    uint64_t add_note_judged_listener(NoteJudgedListener listener);
    uint64_t add_note_judged_detail_listener(NoteJudgedDetailListener listener);
    void remove_note_judged_listener(uint64_t id);
    void set_frame_tick_listener(FrameTickListener listener);
    void set_finish_listener(GameFinishListener listener) override;

    [[nodiscard]] bool installed() const noexcept { return installed_; }

private:
    const core::RttiResolver& resolver_;
    core::NativeHookRegistry& hook_registry_;
    core::ILogger* logger_ = nullptr;
    bindings::BindingsHolder bindings_{};

    uint64_t update_handle_ = 0;
    uint64_t pause_handle_ = 0;
    uint64_t judge_handle_ = 0;
    uint64_t delegate_judge_handle_ = 0;
    uint64_t delegate_miss_handle_ = 0;
    uint64_t finish_handle_ = 0;
    bool installed_ = false;
};

} // namespace ark::runtime
