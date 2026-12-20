#pragma once

#include "ark/core/core_facets.hpp"
#include "ark/core/trampoline_slot_pool.hpp"
#include "host/main_thread_dispatcher.hpp"

#include <algorithm>
#include <cstring>

namespace ark::runtime {

// The table has static storage. Only the route is withdrawn at module stop.
// Resolving a context and entering its activation are required even for reads.
template<class Service, int Unavailable, int WrongThread, int Unauthorized, int Denied>
class OwnedDomainApi {
    using Slot = core::ServiceInstanceSlot<OwnedDomainApi>;
    Service* service_ = nullptr;
    core::IModBusFacet* facet_ = nullptr;
    MainThreadDispatcher* dispatcher_ = nullptr;
    typename Slot::Guard guard_;
    std::function<void()> withdraw_;

public:
    ~OwnedDomainApi() { reset(); }

    template<class Table, class Publish, class Withdraw>
    bool publish(Service* service, core::IModBusFacet* facet, MainThreadDispatcher* dispatcher,
                 const Table& table, Publish publish_fn, Withdraw withdraw_fn) {
        if (!service || !facet || !dispatcher || withdraw_) return false;
        if (!publish_fn(facet->mod_bus(), table)) return false;
        service_ = service;
        facet_ = facet;
        dispatcher_ = dispatcher;
        withdraw_ = [facet, &table, withdraw_fn] { withdraw_fn(facet->mod_bus(), table); };
        guard_.bind(this);
        return true;
    }

    void reset() {
        if (withdraw_) std::exchange(withdraw_, {})();
        guard_.reset();
    }

    template<class Fn>
    static int32_t call(const ArkModContext* ctx, Fn fn, uint32_t capability = 0) noexcept {
        auto* self = Slot::get();
        if (!self) return Unavailable;
        if (!self->dispatcher_->is_event_thread()) return WrongThread;
        auto owner = ctx ? self->facet_->authenticate_context(ctx) : core::OwnerToken{};
        if (!owner || !owner->active()) return Unauthorized;
        if (capability && !owner->permits(capability)) return Denied;
        core::OwnerScope scope(owner);
        if (!scope.entered()) return Unauthorized;
        try {
            return fn(*self->service_);
        } catch (...) {
            return Unavailable;
        }
    }
};

template<size_t N>
void copy_api_string(char (&out)[N], std::string_view value) {
    const size_t n = std::min(value.size(), N - 1);
    if (n) std::memcpy(out, value.data(), n);
    out[n] = 0;
}

} // namespace ark::runtime
