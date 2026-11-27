#include "lifecycle/lifecycle_hook_service.hpp"

#include "ark/core/trampoline_slot_pool.hpp"
#include "game/targets.hpp"
#include "game/views.hpp"

namespace ark::runtime {

namespace {
constexpr std::string_view kHookOwner = "ark:lifecycle_hooks";
using DidFinishLaunchingFn = bool (*)(void* app_delegate);
} // namespace

struct LifecycleHookService::DetourSlots {
    struct LaunchTag {
        using Service = LifecycleHookService;
        static bool invoke(LifecycleHookService* svc, DidFinishLaunchingFn next, void* app_delegate) {
            return svc ? svc->invoke_did_finish_launching(next, app_delegate)
                       : (next ? next(app_delegate) : true);
        }
    };
    using LaunchPool = core::TrampolineSlotPool<LaunchTag, bool(void*), 8>;
    LaunchPool::Lease launch_lease;
};

LifecycleHookService::LifecycleHookService(const core::RttiResolver& resolver,
                                           core::NativeHookRegistry& hook_registry,
                                           core::ILogger* logger)
    : resolver_(resolver), hook_registry_(hook_registry), logger_(logger),
      slots_(std::make_unique<DetourSlots>()) {}

LifecycleHookService::~LifecycleHookService() {
    uninstall();
}

bool LifecycleHookService::invoke_did_finish_launching(DidFinishLaunchingFn next, void* app_delegate) {
    const bool result = next ? next(app_delegate) : true;
    LaunchCallback cb;
    {
        std::lock_guard lock(cb_mutex_);
        cb = launch_cb_;
    }
    if (cb) {
        cb();
    }
    return result;
}

bool LifecycleHookService::install(LaunchCallback on_did_finish_launching) {
    if (installed_) return true;
    if (!hook_registry_.is_vtable_hooking_available()) {
        return false;
    }

    const auto resolved = bindings::ResolvedBindings::from_image(resolver_.image());
    const auto& ad = resolved->app_delegate;

    const core::ResolvedClass* app = resolver_.find_class(bindings::CoreTargetNames::kAppDelegate);
    if (!app || app->vfunc_count() < ad.expected_slot_count ||
        ad.did_finish_launching_slot >= app->vfunc_count()) {
        if (logger_) {
            logger_->log(ARK_LOG_WARN, "LifecycleHook", "AppDelegate vtable unavailable or slot count changed");
        }
        return false;
    }

    auto lease = DetourSlots::LaunchPool::acquire(this);
    if (!lease) {
        if (logger_) {
            logger_->log(ARK_LOG_ERROR, "LifecycleHook", "Exhausted W^X TrampolineSlotPool for AppDelegate");
        }
        return false;
    }

    {
        std::lock_guard lock(cb_mutex_);
        launch_cb_ = std::move(on_did_finish_launching);
    }

    auto** vtable = reinterpret_cast<void**>(app->vtable_vaddr);
    ArkHookResult res{};
    if (!hook_registry_.hook_vtable_slot(
            kHookOwner,
            &vtable[ad.did_finish_launching_slot],
            lease.fn_ptr(),
            0,
            &res)) {
        {
            std::lock_guard lock(cb_mutex_);
            launch_cb_ = nullptr;
        }
        if (logger_) {
            logger_->log(ARK_LOG_ERROR, "LifecycleHook", "Failed to hook AppDelegate::applicationDidFinishLaunching");
        }
        return false;
    }

    lease.bind_next(res.next_fn_slot);
    slots_->launch_lease = std::move(lease);
    app_launch_handle_ = res.handle;

    installed_ = true;
    if (logger_) {
        logger_->log(ARK_LOG_INFO, "LifecycleHook",
                     "Hooked AppDelegate::applicationDidFinishLaunching (slot[2]) via W^X TrampolineSlotPool");
    }
    return true;
}

void LifecycleHookService::uninstall() {
    if (!installed_) return;
    if (app_launch_handle_ != 0) {
        hook_registry_.unhook(app_launch_handle_, kHookOwner);
        app_launch_handle_ = 0;
    }
    if (slots_) slots_->launch_lease.release();
    {
        std::lock_guard lock(cb_mutex_);
        launch_cb_ = nullptr;
    }
    installed_ = false;
}

} // namespace ark::runtime
