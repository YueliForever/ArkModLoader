#include "ark/core/hook_chain.hpp"

#include <cstring>
#include <utility>

namespace ark::core {

namespace {

#ifdef _MSC_VER
constexpr size_t kAbiPrefixSlots = 1; /* MSVC: [-1] CompleteObjectLocator* */
#else
constexpr size_t kAbiPrefixSlots = 2; /* Itanium ABI (Android/iOS): [-2] offset_to_top, [-1] typeinfo* */
#endif

} // namespace

ShadowVTable::~ShadowVTable() {
    detach();
}

ShadowVTable::ShadowVTable(ShadowVTable&& other) noexcept
    : instance_(std::exchange(other.instance_, nullptr)),
      original_vtable_(std::exchange(other.original_vtable_, nullptr)),
      cloned_storage_(std::move(other.cloned_storage_)),
      slot_count_(std::exchange(other.slot_count_, 0)) {}

ShadowVTable& ShadowVTable::operator=(ShadowVTable&& other) noexcept {
    if (this != &other) {
        detach();
        instance_ = std::exchange(other.instance_, nullptr);
        original_vtable_ = std::exchange(other.original_vtable_, nullptr);
        cloned_storage_ = std::move(other.cloned_storage_);
        slot_count_ = std::exchange(other.slot_count_, 0);
    }
    return *this;
}

bool ShadowVTable::attach(void* instance_ptr, size_t slot_count) {
    if (!instance_ptr || slot_count == 0) return false;
    detach();

    void*** vptr_loc = reinterpret_cast<void***>(instance_ptr);
    void** orig_vt = *vptr_loc;
    if (!orig_vt) return false;

    cloned_storage_.resize(kAbiPrefixSlots + slot_count);
    void** src_begin = orig_vt - kAbiPrefixSlots;
    std::memcpy(cloned_storage_.data(), src_begin, (kAbiPrefixSlots + slot_count) * sizeof(void*));

    instance_ = instance_ptr;
    original_vtable_ = orig_vt;
    slot_count_ = slot_count;

    // Swap the object's vptr to our writable shadow vtable
    *vptr_loc = cloned_storage_.data() + kAbiPrefixSlots;
    return true;
}

void* ShadowVTable::replace_slot(size_t slot_index, void* replacement_fn) {
    if (!attached() || slot_index >= slot_count_ || !replacement_fn) return nullptr;
    void*& slot = cloned_storage_[kAbiPrefixSlots + slot_index];
    void* prev = slot;
    slot = replacement_fn;
    return prev;
}

bool ShadowVTable::restore_slot(size_t slot_index) {
    if (!attached() || slot_index >= slot_count_) return false;
    cloned_storage_[kAbiPrefixSlots + slot_index] = original_vtable_[slot_index];
    return true;
}

void* ShadowVTable::original_slot(size_t slot_index) const noexcept {
    if (!attached() || slot_index >= slot_count_) return nullptr;
    return original_vtable_[slot_index];
}

void ShadowVTable::detach() {
    if (instance_ && original_vtable_) {
        void*** vptr_loc = reinterpret_cast<void***>(instance_);
        *vptr_loc = original_vtable_;
    }
    instance_ = nullptr;
    original_vtable_ = nullptr;
    cloned_storage_.clear();
    slot_count_ = 0;
}

} // namespace ark::core
