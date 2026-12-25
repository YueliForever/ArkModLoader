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
    struct CallbackHolder {
        DirectorFrameCallback fn;
    };
    std::atomic<void* const*> next_main_loop{nullptr};
    std::atomic<const CallbackHolder*> active_cb{nullptr};
    std::atomic<uint32_t> in_flight{0};
    std::atomic<int64_t> last_tp_ns{0};
    std::mutex mutex;
    std::vector<std::unique_ptr<const CallbackHolder>> retired_cbs;

    void reclaim_retired_locked() {
        if (!retired_cbs.empty() && in_flight.load(std::memory_order_seq_cst) == 0u) {
            retired_cbs.clear();
        }
    }
};

DirectorTickState& director_tick_state() {
    static DirectorTickState s;
    return s;
}

void hooked_director_main_loop(void* director) {
    auto& st = director_tick_state();
    // Lock-free 120Hz frame tick: compute dt via atomic monotonic timestamp & read immutable callback pointer.
    float dt = 1.0f / 60.0f;
    const int64_t now_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
                               std::chrono::steady_clock::now().time_since_epoch())
                               .count();
    const int64_t prev_ns = st.last_tp_ns.exchange(now_ns, std::memory_order_relaxed);
    if (prev_ns > 0 && now_ns > prev_ns) {
        const float raw = static_cast<float>(now_ns - prev_ns) * 1e-9f;
        dt = std::clamp(raw, 0.0005f, 0.05f);
    }

    st.in_flight.fetch_add(1, std::memory_order_seq_cst);
    const auto* holder = st.active_cb.load(std::memory_order_acquire);
    if (holder && holder->fn) {
        holder->fn(dt);
    }
    st.in_flight.fetch_sub(1, std::memory_order_release);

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
        auto next_holder = std::make_unique<DirectorTickState::CallbackHolder>(
            DirectorTickState::CallbackHolder{std::move(on_frame)});
        if (const auto* old = st.active_cb.exchange(next_holder.release(), std::memory_order_seq_cst)) {
            st.retired_cbs.emplace_back(old);
        }
        st.last_tp_ns.store(0, std::memory_order_relaxed);
        st.reclaim_retired_locked();
    }

    ArkHookResult res{};
    if (!hook_registry_.hook_vtable_slot(
            kHookOwner,
            &director_vtable[dir.main_loop_slot],
            reinterpret_cast<void*>(&hooked_director_main_loop),
            0,
            &res,
            &st.next_main_loop)) {
        std::lock_guard lock(st.mutex);
        if (const auto* old = st.active_cb.exchange(nullptr, std::memory_order_seq_cst)) {
            st.retired_cbs.emplace_back(old);
        }
        st.reclaim_retired_locked();
        return false;
    }

    main_loop_handle_ = res.handle;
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
        if (const auto* old = st.active_cb.exchange(nullptr, std::memory_order_seq_cst)) {
            st.retired_cbs.emplace_back(old);
        }
        st.last_tp_ns.store(0, std::memory_order_relaxed);
        st.reclaim_retired_locked();
    }
    installed_ = false;
}

} // namespace ark::runtime
