#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

namespace ark::core {

/**
 * W^X-safe & iOS non-jailbreak-safe Shadow VTable wrapper.
 *
 * Clones an object's vtable (preserving the 2 Itanium ABI prefix slots:
 * offset_to_top at [-2] and typeinfo* at [-1], so dynamic_cast/typeid remain intact)
 * into writable heap memory and swaps the instance's vptr atomically.
 *
 * Zero __TEXT or .data.rel.ro page permission changes required.
 */
class ShadowVTable {
public:
    ShadowVTable() = default;
    ~ShadowVTable();

    ShadowVTable(const ShadowVTable&) = delete;
    ShadowVTable& operator=(const ShadowVTable&) = delete;
    ShadowVTable(ShadowVTable&& other) noexcept;
    ShadowVTable& operator=(ShadowVTable&& other) noexcept;

    /**
     * Attaches to a polymorphic C++ object instance (`instance_ptr`) whose primary vtable
     * has `slot_count` virtual function pointers.
     */
    bool attach(void* instance_ptr, size_t slot_count);

    /**
     * Replaces virtual slot `slot_index` with `replacement_fn` and returns the original pointer.
     */
    void* replace_slot(size_t slot_index, void* replacement_fn);

    /**
     * Restores a single slot back to its original virtual function.
     */
    bool restore_slot(size_t slot_index);

    /**
     * Restores the instance's original vptr and detaches cleanly.
     */
    void detach();

    [[nodiscard]] bool attached() const noexcept { return instance_ != nullptr; }
    [[nodiscard]] void* original_slot(size_t slot_index) const noexcept;
    [[nodiscard]] size_t slot_count() const noexcept { return slot_count_; }

private:
    static constexpr size_t kPrefixSlots = 2; /* [-2]: offset_to_top, [-1]: typeinfo* */

    void* instance_ = nullptr;
    void** original_vtable_ = nullptr;
    std::vector<void*> cloned_storage_;
    size_t slot_count_ = 0;
};

} // namespace ark::core
