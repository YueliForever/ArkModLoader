#include "lifecycle/director_tick_service.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <mutex>

#include "game/targets.hpp"
#include "game/views.hpp"

namespace ark::runtime {

namespace {

constexpr std::string_view kHookOwner = "ark:director_tick";
using MainLoopFn = void (*)(void* director);

struct DirectorTickState {
    std::atomic<void* const*> next_main_loop{nullptr};
    std::mutex mutex;
    DirectorFrameCallback callback;
    bool has_last_tp = false;
    std::chrono::steady_clock::time_point last_tp{};
};

DirectorTickState& director_tick_state() {
    static DirectorTickState s;
    return s;
}

void hooked_director_main_loop(void* director) {
    auto& st = director_tick_state();
    float dt = 1.0f / 60.0f;
    DirectorFrameCallback cb;
    {
        std::lock_guard lock(st.mutex);
        const auto now = std::chrono::steady_clock::now();
        if (st.has_last_tp) {
            const float raw = std::chrono::duration<float>(now - st.last_tp).count();
            dt = std::clamp(raw, 0.0005f, 0.05f);
        }
        st.last_tp = now;
        st.has_last_tp = true;
        cb = st.callback;
    }

    if (cb) {
        cb(dt);
    }

    if (auto next = core::load_chained_next<MainLoopFn>(st.next_main_loop)) {
        next(director);
    }
}

} // namespace

DirectorTickService::DirectorTickService(const core::RttiResolver& resolver,
                                         core::NativeHookRegistry& hook_registry,
                                         core::ILogger* logger)
    : resolver_(resolver), hook_registry_(hook_registry), logger_(logger) {}

DirectorTickService::~DirectorTickService() {
    uninstall();
}

bool DirectorTickService::install(DirectorFrameCallback on_frame) {
    if (installed_) return true;
    const auto* cls = resolver_.find_class(bindings::CoreTargetNames::kCocosDirector);
    if (!cls) {
        if (logger_) logger_->log(ARK_LOG_WARN, "DirectorTick", "DisplayLinkDirector RTTI not found");
        return false;
    }
    return install_on_vtable(reinterpret_cast<void**>(cls->vtable_vaddr), cls->vfunc_count(), std::move(on_frame));
}

bool DirectorTickService::install_on_vtable(void** director_vtable,
                                            size_t slot_count,
                                            DirectorFrameCallback on_frame) {
    if (installed_) return true;
    const auto resolved = bindings::ResolvedBindings::from_image(resolver_.image());
    const auto& dir = resolved->director;
    if (!director_vtable || slot_count < dir.expected_slot_count || dir.main_loop_slot >= slot_count) {
        return false;
    }
    if (!hook_registry_.is_vtable_hooking_available()) {
        return false;
    }

    auto& st = director_tick_state();
    {
        std::lock_guard lock(st.mutex);
        st.callback = std::move(on_frame);
        st.has_last_tp = false;
    }

    ArkHookResult res{};
    if (!hook_registry_.hook_vtable_slot(
            kHookOwner,
            &director_vtable[dir.main_loop_slot],
            reinterpret_cast<void*>(&hooked_director_main_loop),
            0,
            &res)) {
        std::lock_guard lock(st.mutex);
        st.callback = nullptr;
        return false;
    }

    main_loop_handle_ = res.handle;
    st.next_main_loop.store(res.next_fn_slot, std::memory_order_release);
    installed_ = true;
    if (logger_) {
        logger_->log(ARK_LOG_INFO, "DirectorTick",
                     "Hooked DisplayLinkDirector::mainLoop (slot[7]) via NativeHookRegistry");
    }
    return true;
}

void DirectorTickService::uninstall() {
    if (!installed_) return;
    if (main_loop_handle_ != 0) {
        hook_registry_.unhook(main_loop_handle_, kHookOwner);
        main_loop_handle_ = 0;
    }
    auto& st = director_tick_state();
    st.next_main_loop.store(nullptr, std::memory_order_release);
    {
        std::lock_guard lock(st.mutex);
        st.callback = nullptr;
        st.has_last_tp = false;
    }
    installed_ = false;
}

} // namespace ark::runtime
