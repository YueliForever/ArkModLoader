#pragma once

#include <functional>

#include "ark/core/native_hook_registry.hpp"
#include "ark/core/rtti_resolver.hpp"

namespace ark::runtime {

using DirectorFrameCallback = std::function<void(float dt)>;

/**
 * Universal All-Scene Frame Driver (`DirectorTickService`).
 *
 * Hooks `cocos2d::DisplayLinkDirector::mainLoop()` (VTable slot[7], verified 0xFA19B4).
 * Because this is a pure VTable hook on the Cocos Director, it drives `TweenEngine`
 * animations and per-frame UI/mod updates across EVERY scene (MainMenuScene,
 * SongSelectScene, GameScene, NormalGameResultScene, SettingsLayerV2) safely on
 * Android, non-jailbreak iOS, and x86_64 emulators.
 */
class DirectorTickService {
public:
    DirectorTickService(const core::RttiResolver& resolver,
                        core::NativeHookRegistry& hook_registry,
                        core::ILogger* logger = nullptr);
    ~DirectorTickService();

    DirectorTickService(const DirectorTickService&) = delete;
    DirectorTickService& operator=(const DirectorTickService&) = delete;

    bool install(DirectorFrameCallback on_frame);
    bool install_on_vtable(void** director_vtable, size_t slot_count, DirectorFrameCallback on_frame);
    void uninstall();

    [[nodiscard]] bool installed() const noexcept { return installed_; }

private:
    const core::RttiResolver& resolver_;
    core::NativeHookRegistry& hook_registry_;
    core::ILogger* logger_ = nullptr;
    uint64_t main_loop_handle_ = 0;
    bool installed_ = false;
};

} // namespace ark::runtime
