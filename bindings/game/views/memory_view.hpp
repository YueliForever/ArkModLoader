#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "cocos312/game_string.hpp"
#include "game/resolved_bindings.hpp"

namespace ark::bindings {

/**
 * Low-level strict-aliasing-safe memory helpers used exclusively inside typed Native Views.
 */
namespace detail {

template <typename T>
[[nodiscard]] inline T read_mem(const void* base, size_t offset) noexcept {
    T v{};
    if (!base) return v;
    std::memcpy(&v, static_cast<const uint8_t*>(base) + offset, sizeof(T));
    return v;
}

template <typename T>
inline void write_mem(void* base, size_t offset, const T& value) noexcept {
    if (!base) return;
    std::memcpy(static_cast<uint8_t*>(base) + offset, &value, sizeof(T));
}

template <typename T>
[[nodiscard]] inline T* field_ptr(void* base, size_t offset) noexcept {
    if (!base) return nullptr;
    return reinterpret_cast<T*>(static_cast<uint8_t*>(base) + offset);
}

template <typename T>
[[nodiscard]] inline const T* field_ptr(const void* base, size_t offset) noexcept {
    if (!base) return nullptr;
    return reinterpret_cast<const T*>(static_cast<const uint8_t*>(base) + offset);
}

template <typename Fn>
[[nodiscard]] inline Fn vslot_fn(const void* obj, size_t slot_index) noexcept {
    if (!obj) return nullptr;
    auto* vtable = read_mem<void* const*>(obj, 0);
    if (!vtable) return nullptr;
    return reinterpret_cast<Fn>(vtable[slot_index]);
}

[[nodiscard]] inline std::optional<std::string_view> read_game_string_view(
    const void* base,
    size_t offset,
    size_t max_len = 4096) noexcept {
    if (!base) return std::nullopt;
    const auto* gs = field_ptr<const GameStdString>(base, offset);
    if (!gs) return std::nullopt;
    const size_t sz = gs->size();
    if (sz > max_len) return std::nullopt;
    if (gs->is_long()) {
        if (!gs->l.ptr) return std::nullopt;
        return std::string_view(gs->l.ptr, sz);
    }
    if (sz > GameStdString::kMaxShortLen) return std::nullopt;
    return std::string_view(gs->s.chars, sz);
}

} // namespace detail

/**
 * Thread-safe, lock-free holder for an immutable `ResolvedBindings` snapshot.
 * Keeps previous snapshots alive if desired or holds the active snapshot owned by a service.
 */
class BindingsHolder {
public:
    BindingsHolder()
        : owned_(ResolvedBindings::baseline_shared()),
          ptr_(owned_.get()) {}

    explicit BindingsHolder(std::shared_ptr<const ResolvedBindings> initial)
        : owned_(initial ? std::move(initial) : ResolvedBindings::baseline_shared()),
          ptr_(owned_.get()) {}

    void set(std::shared_ptr<const ResolvedBindings> next) {
        if (!next) next = ResolvedBindings::baseline_shared();
        std::lock_guard lock(mutex_);
        if (owned_ == next) return;
        auto prev = std::move(owned_);
        owned_ = std::move(next);
        // Publish the new pointer before retiring the previous snapshot so lock-free
        // readers via `get()` never observe a destroyed ResolvedBindings instance.
        ptr_.store(owned_.get(), std::memory_order_release);
        if (prev) retired_.push_back(std::move(prev));
    }

    void set_from_image(const core::IBinaryImage& image) {
        set(ResolvedBindings::from_image(image));
    }

    [[nodiscard]] const ResolvedBindings& get() const noexcept {
        const auto* p = ptr_.load(std::memory_order_acquire);
        return p ? *p : ResolvedBindings::baseline();
    }

    [[nodiscard]] std::shared_ptr<const ResolvedBindings> shared() const {
        std::lock_guard lock(mutex_);
        return owned_;
    }

private:
    mutable std::mutex mutex_;
    std::shared_ptr<const ResolvedBindings> owned_;
    std::vector<std::shared_ptr<const ResolvedBindings>> retired_;
    std::atomic<const ResolvedBindings*> ptr_{nullptr};
};

/**
 * Base class for read-write typed Native Views over an engine or game object pointer.
 */
class NativeViewBase {
public:
    NativeViewBase() noexcept = default;
    NativeViewBase(const void* ptr, const ResolvedBindings& bindings) noexcept
        : ptr_(const_cast<void*>(ptr)), bindings_(&bindings) {}

    [[nodiscard]] explicit operator bool() const noexcept { return ptr_ != nullptr; }
    [[nodiscard]] void* raw() const noexcept { return ptr_; }
    [[nodiscard]] uint8_t* bytes() const noexcept { return static_cast<uint8_t*>(ptr_); }
    [[nodiscard]] const ResolvedBindings& bindings() const noexcept {
        return bindings_ ? *bindings_ : ResolvedBindings::baseline();
    }
    [[nodiscard]] uintptr_t vtable_ptr() const noexcept {
        return detail::read_mem<uintptr_t>(ptr_, 0);
    }
    void set_vtable_ptr(uintptr_t vt) const noexcept {
        detail::write_mem<uintptr_t>(ptr_, 0, vt);
    }

protected:
    template <typename T>
    [[nodiscard]] T read(size_t offset) const noexcept {
        return detail::read_mem<T>(ptr_, offset);
    }

    template <typename T>
    void write(size_t offset, const T& value) const noexcept {
        detail::write_mem<T>(ptr_, offset, value);
    }

    template <typename T>
    [[nodiscard]] T* at(size_t offset) const noexcept {
        return detail::field_ptr<T>(ptr_, offset);
    }

    template <typename Fn>
    [[nodiscard]] Fn vslot(size_t slot_index) const noexcept {
        return detail::vslot_fn<Fn>(ptr_, slot_index);
    }

    void* ptr_ = nullptr;
    const ResolvedBindings* bindings_ = nullptr;
};

} // namespace ark::bindings
