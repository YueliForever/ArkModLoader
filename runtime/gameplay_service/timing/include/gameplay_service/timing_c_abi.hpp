#pragma once

#include <cstdint>
#include <functional>

#include "ark/core/activation.hpp"
#include "ark/core/mod_bus.hpp"
#include "ark/core/trampoline_slot_pool.hpp"
#include "ark_timing_api.h"

namespace ark::runtime {

class GameplayTimingService;

struct TimingCAbiBridgeConfig {
    GameplayTimingService* timing = nullptr;
    std::function<core::OwnerToken(const ArkModContext*)> authenticate_context;
    std::function<bool()> is_main_thread;
};

/**
 * Independent C-ABI exporter for `ArkTimingAPI` (`"ark"`, `"timing"`, v1.0).
 * Owned and exported directly by `TimingModule`, keeping `c_abi_bridge` domain-free.
 */
class TimingCAbiBridge final {
public:
    explicit TimingCAbiBridge(TimingCAbiBridgeConfig cfg);
    ~TimingCAbiBridge();

    TimingCAbiBridge(const TimingCAbiBridge&) = delete;
    TimingCAbiBridge& operator=(const TimingCAbiBridge&) = delete;

    bool export_to_mod_bus(core::ModBus& bus);
    void unexport();
    [[nodiscard]] bool exported() const noexcept { return exported_; }

    static TimingCAbiBridge* active_instance() noexcept;

private:
    core::OwnerToken resolve_caller(const ArkModContext* ctx, int32_t& out_err) const noexcept;
    bool check_main_thread() const noexcept;

    TimingCAbiBridgeConfig cfg_;
    ArkTimingAPI api_{};
    core::ModBus* bus_ = nullptr;
    bool exported_ = false;
    core::ServiceInstanceSlot<TimingCAbiBridge>::Guard active_guard_;
};

} // namespace ark::runtime
