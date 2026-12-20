#pragma once

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>

#include "platform_bridge/platform_bridge_service.hpp"

namespace ark::runtime {

namespace platform_internal {

inline uint64_t next_platform_bridge_seq() noexcept {
    static std::atomic<uint64_t> seq{1};
    return seq.fetch_add(1, std::memory_order_relaxed);
}

inline void copy_cstr(std::string_view src, char* dst, size_t cap) noexcept {
    if (!dst || cap == 0) return;
    const size_t n = src.size() < cap - 1 ? src.size() : cap - 1;
    if (n > 0) std::memcpy(dst, src.data(), n);
    dst[n] = '\0';
}

inline bool path_is_inside_root(const std::filesystem::path& candidate,
                                const std::filesystem::path& canonical_root) {
    std::error_code ec;
    const std::filesystem::path norm = std::filesystem::weakly_canonical(candidate, ec);
    if (ec) return false;
    auto rit = canonical_root.begin();
    auto cit = norm.begin();
    for (; rit != canonical_root.end(); ++rit, ++cit) {
        if (cit == norm.end() || *rit != *cit) return false;
    }
    return true;
}

} // namespace platform_internal

template<class Callback>
AsyncRequest PlatformBridgeService::begin_request_locked(std::string_view owner, Callback& callback,
                                                         uint32_t required, bool submit) {
    if (!alive_->load(std::memory_order_acquire)) return {};
    if (const auto& token = core::current_owner(); token && (!token->permits(required) || token->mod_id != owner)) return {};
    if (!ownership_.track(owner, [this](std::string_view id) { unregister_mod(id); }, 700, core::ResourceThread::MainGl)) return {};
    constexpr auto domain = std::is_same_v<Callback, PickerCallback> ? "platform.picker" :
                            std::is_same_v<Callback, DialogCallback> ? "platform.dialog" :
                            std::is_same_v<Callback, ImageCallback> ? "platform.image" :
                            std::is_same_v<Callback, UpdateCallbacks> ? "platform.update" : "platform.import";
    auto request = active_dispatcher()->accept_request(owner, domain, std::chrono::minutes(10));
    if (!request) return {};
    if (!request.subscribe([this, alive = alive_](const RequestReceipt& result) {
            if (alive->load(std::memory_order_acquire)) deliver_result(result);
        }) || (submit && !request.commit())) {
        request.retire();
        return {};
    }
    // The native UI owns its dialog once submitted. Revocation detaches the
    // adapter and cannot promise to dismiss it or roll back an export.
    if (submit) request.await_confirmation();
    pending_.emplace(request.id(), Pending{std::string(owner), request, std::move(callback)});
    return request;
}

template<class Callback>
AsyncRequest PlatformBridgeService::pending_request(uint64_t id) {
    std::lock_guard lock(mutex_);
    const auto it = pending_.find(id);
    if (it == pending_.end() || !std::holds_alternative<Callback>(it->second.callback)) return {};
    return it->second.request;
}

} // namespace ark::runtime
