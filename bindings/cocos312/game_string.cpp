#include "cocos312/game_string.hpp"

#include <atomic>
#include <cstring>

namespace ark::bindings {

namespace {
std::atomic<GameStdStringBridge::AssignFn> g_assign_fn{nullptr};
std::atomic<GameStdStringBridge::DeleteFn> g_delete_fn{nullptr};
} // namespace

void GameStdStringBridge::bind_assign_fn(AssignFn fn) noexcept {
    g_assign_fn.store(fn, std::memory_order_release);
}

GameStdStringBridge::AssignFn GameStdStringBridge::bound_assign_fn() noexcept {
    return g_assign_fn.load(std::memory_order_acquire);
}

void GameStdStringBridge::bind_delete_fn(DeleteFn fn) noexcept {
    g_delete_fn.store(fn, std::memory_order_release);
}

GameStdStringBridge::DeleteFn GameStdStringBridge::bound_delete_fn() noexcept {
    return g_delete_fn.load(std::memory_order_acquire);
}

void GameStdStringBridge::destroy(GameStdString* str) noexcept {
    if (!str) return;
    if (str->is_long() && str->l.ptr) {
        if (DeleteFn del = g_delete_fn.load(std::memory_order_acquire)) {
            del(str->l.ptr);
        }
    }
    std::memset(str, 0, sizeof(GameStdString));
}

bool GameStdStringBridge::init_from_view(GameStdString* uninit_dst, std::string_view value) noexcept {
    if (!uninit_dst) return false;

    // Always start as a valid empty SSO string (all zeros -> size=0, null-terminated, is_long=false)
    std::memset(uninit_dst, 0, sizeof(GameStdString));

    if (value.empty()) {
        return true;
    }

    if (value.size() <= GameStdString::kMaxShortLen) {
        std::memcpy(uninit_dst->s.chars, value.data(), value.size());
        uninit_dst->s.chars[value.size()] = '\0';
#if defined(__APPLE__) && defined(__MACH__)
        uninit_dst->s.size_and_flag = static_cast<uint8_t>(value.size());
#else
        uninit_dst->s.size_shifted = static_cast<uint8_t>(value.size() << 1);
#endif
        return true;
    }

    AssignFn fn = g_assign_fn.load(std::memory_order_acquire);
    if (!fn) {
        return false;
    }
    fn(uninit_dst, value.data(), value.size());
    return true;
}

} // namespace ark::bindings
