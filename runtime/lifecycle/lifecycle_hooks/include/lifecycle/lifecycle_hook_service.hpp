#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>

#include "ark/core/native_hook_registry.hpp"
#include "ark/core/rtti_resolver.hpp"

namespace ark::runtime {

/**
 * Manages verified engine & gameplay lifecycle hooks:
 *  - AppDelegate::applicationDidFinishLaunching (slot[2]) -> triggers GL/Cocos ready callback
 *  - GameScene::slot[163] (SpecialSceneModifier lifecycle seam at GameScene+0x308)
 */
class LifecycleHookService {
public:
    using LaunchCallback = std::function<void()>;

    LifecycleHookService(const core::RttiResolver& resolver,
                         core::NativeHookRegistry& hook_registry,
                         core::ILogger* logger = nullptr);
    ~LifecycleHookService();

    LifecycleHookService(const LifecycleHookService&) = delete;
    LifecycleHookService& operator=(const LifecycleHookService&) = delete;

    bool install(LaunchCallback on_did_finish_launching);
    void uninstall();

    [[nodiscard]] bool app_launch_hooked() const noexcept { return app_launch_handle_ != 0; }

private:
    struct DetourSlots;
    bool invoke_did_finish_launching(bool (*next)(void*), void* app_delegate);

    const core::RttiResolver& resolver_;
    core::NativeHookRegistry& hook_registry_;
    core::ILogger* logger_ = nullptr;
    uint64_t app_launch_handle_ = 0;
    bool installed_ = false;
    std::mutex cb_mutex_;
    LaunchCallback launch_cb_;
    std::unique_ptr<DetourSlots> slots_;
};

} // namespace ark::runtime
