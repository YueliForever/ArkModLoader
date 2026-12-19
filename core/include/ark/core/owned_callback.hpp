#pragma once

#include "ark/core/activation.hpp"

#include <functional>
#include <type_traits>
#include <utility>

namespace ark::core {

// Callback snapshots can outlive their subscription. Bind the original executor
// here, even when a host queue or a different mod drives dispatch.
template <typename R, typename... Args>
std::function<R(Args...)> owned_callback(std::function<R(Args...)> callback) {
    if (!callback) return callback;
    return [owner = current_owner(), callback = std::move(callback)](Args... args) -> R {
        if (owner && !owner->active()) {
            if constexpr (std::is_void_v<R>) return;
            else return R{};
        }
        OwnerScope scope(owner);
        return callback(std::forward<Args>(args)...);
    };
}

} // namespace ark::core
