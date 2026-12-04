#include "ark/core/shadow_vtable_manager.hpp"
#include "ark/core/event_result.hpp"

#include <algorithm>
#include <atomic>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace ark::core {
namespace {

#ifdef _MSC_VER
constexpr size_t kAbiPrefix = 1;
constexpr size_t kDestructorSlots = 1;
#else
constexpr size_t kAbiPrefix = 2;
constexpr size_t kDestructorSlots = 2;
#endif

struct ManagerIndex {
    std::recursive_mutex mutex;
    std::unordered_map<void*, ShadowVTableManager*> owners;
    std::atomic<size_t> tracked_count{0};
};

ManagerIndex& index() {
    static auto* value = new ManagerIndex;
    return *value;
}

void** load_vptr(void* instance) {
    auto* location = static_cast<void***>(instance);
#if defined(__cpp_lib_atomic_ref)
    return std::atomic_ref<void**>(*location).load(std::memory_order_acquire);
#else
    // The iOS 16.5 cross SDK ships an older libc++ without atomic_ref.
    return __atomic_load_n(location, __ATOMIC_ACQUIRE);
#endif
}

void store_vptr(void* instance, void** table) {
    auto* location = static_cast<void***>(instance);
#if defined(__cpp_lib_atomic_ref)
    std::atomic_ref<void**>(*location).store(table, std::memory_order_release);
#else
    __atomic_store_n(location, table, __ATOMIC_RELEASE);
#endif
}

void restore_vptr(void* instance, void** expected, void** original) {
    auto* location = static_cast<void***>(instance);
#if defined(__cpp_lib_atomic_ref)
    std::atomic_ref<void**>(*location).compare_exchange_strong(expected, original, std::memory_order_acq_rel);
#else
    __atomic_compare_exchange_n(location, &expected, original, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
#endif
}

struct Patch {
    size_t slot;
    void* entry;
    bool operator==(const Patch&) const = default;
};

struct Clone {
    void** original = nullptr;
    size_t slots = 0;
    std::vector<Patch> patches;
    std::vector<void*> storage;
};

// Rebuild immutably so instances sharing a table never observe one another's changes.
struct Instance {
    ShadowVTableManager::Target target;
    ShadowVTableManager::OnDestroy on_destroy;
    std::shared_ptr<Clone> table;
    uint64_t generation;
};

struct Hook {
    uint64_t id;
    std::string owner;
    void* instance;
    void** original;
    size_t slot;
    VCallSignature signature;
    int32_t priority;
    ShadowVTableManager::Callback callback;
    std::atomic<bool> active{true};

    [[nodiscard]] bool matches(void* ptr, void** table) const {
        return instance ? instance == ptr : original == table;
    }
};

bool valid_target(ShadowVTableManager::Target target) {
    return target.vtable && target.slots > 0 && target.slots <= kVCallSlotCount &&
           (!target.virtual_destructor || target.slots >= kDestructorSlots);
}

bool valid_slot(ShadowVTableManager::Target target, size_t slot) {
    return valid_target(target) && slot < target.slots &&
           (!target.virtual_destructor || slot >= kDestructorSlots);
}

} // namespace

struct ShadowVTableManager::State {
    uint64_t next_id = 1;
    uint64_t next_generation = 1;
    std::unordered_map<void*, Instance> instances;
    std::vector<std::shared_ptr<Hook>> hooks;
    std::vector<std::weak_ptr<Clone>> clones;

    void refresh(void* ptr, Instance& entry) {
        std::vector<Patch> patches;
        for (const auto& hook : hooks) {
            if (hook->matches(ptr, entry.target.vtable)) {
                patches.push_back({hook->slot, vcall_thunk(hook->slot, hook->signature)});
            }
        }
        if (entry.target.virtual_destructor && (entry.on_destroy || !patches.empty())) {
            for (size_t slot = 0; slot < kDestructorSlots; ++slot) {
                patches.push_back({slot, destructor_thunk(slot)});
            }
        }
        std::sort(patches.begin(), patches.end(), [](const Patch& a, const Patch& b) { return a.slot < b.slot; });
        patches.erase(std::unique(patches.begin(), patches.end()), patches.end());

        std::shared_ptr<Clone> table;
        if (!patches.empty()) {
            std::erase_if(clones, [](const auto& clone) { return clone.expired(); });
            for (const auto& candidate : clones) {
                auto value = candidate.lock();
                if (value && value->original == entry.target.vtable && value->slots == entry.target.slots &&
                    value->patches == patches) {
                    table = std::move(value);
                    break;
                }
            }
            if (!table) {
                table = std::make_shared<Clone>();
                table->original = entry.target.vtable;
                table->slots = entry.target.slots;
                table->patches = std::move(patches);
                table->storage.assign(table->original - kAbiPrefix, table->original + table->slots);
                for (const auto& patch : table->patches) table->storage[kAbiPrefix + patch.slot] = patch.entry;
                clones.push_back(table);
            }
        }
        store_vptr(ptr, table ? table->storage.data() + kAbiPrefix : entry.target.vtable);
        entry.table = std::move(table);
    }

    void refresh_hooks(void* instance, void** original) {
        for (auto& [ptr, entry] : instances) {
            if (instance ? ptr == instance : original == entry.target.vtable) refresh(ptr, entry);
        }
    }

    uint64_t add(std::string_view owner, void* instance, Target target, size_t slot,
                 VCallSignature signature, int32_t priority, Callback&& callback) {
        if (owner.empty() || !callback || !valid_slot(target, slot) || !vcall_thunk(slot, signature)) return 0;
        for (const auto& hook : hooks) {
            if (hook->original == target.vtable && hook->slot == slot && hook->signature != signature) return 0;
        }
        auto hook = std::make_shared<Hook>(
            next_id++, std::string(owner), instance, target.vtable, slot, signature, priority, std::move(callback));
        const auto pos = std::upper_bound(hooks.begin(), hooks.end(), priority,
                                         [](int32_t p, const auto& h) { return p > h->priority; });
        hooks.insert(pos, hook);
        refresh_hooks(instance, target.vtable);
        return hook->id;
    }
};

ShadowVTableManager::ShadowVTableManager() : state_(std::make_unique<State>()) {}
ShadowVTableManager::~ShadowVTableManager() { clear(); }

bool ShadowVTableManager::track(void* instance, Target target, OnDestroy&& on_destroy) {
    if (!instance || !valid_target(target)) return false;
    auto& registry = index();
    std::lock_guard lock(registry.mutex);
    if (auto it = state_->instances.find(instance); it != state_->instances.end()) {
        const auto& existing = it->second.target;
        if (existing.vtable != target.vtable || existing.slots != target.slots ||
            existing.virtual_destructor != target.virtual_destructor) return false;
        if (on_destroy) {
            it->second.on_destroy = std::move(on_destroy);
            state_->refresh(instance, it->second);
        }
        return true;
    }
    if (registry.owners.contains(instance) || load_vptr(instance) != target.vtable) return false;
    auto [it, inserted] = state_->instances.emplace(instance, Instance{target, std::move(on_destroy), {}, state_->next_generation++});
    (void)inserted;
    registry.owners.emplace(instance, this);
    registry.tracked_count.store(registry.owners.size(), std::memory_order_release);
    state_->refresh(instance, it->second);
    return true;
}

bool ShadowVTableManager::detach(void* instance) {
    auto& registry = index();
    std::lock_guard lock(registry.mutex);
    const auto it = state_->instances.find(instance);
    if (it == state_->instances.end()) return false;
    if (it->second.table) {
        auto* expected = it->second.table->storage.data() + kAbiPrefix;
        restore_vptr(instance, expected, it->second.target.vtable);
    }
    registry.owners.erase(instance);
    registry.tracked_count.store(registry.owners.size(), std::memory_order_release);
    state_->instances.erase(it);
    std::erase_if(state_->hooks, [&](const auto& hook) {
        if (hook->instance != instance) return false;
        hook->active.store(false, std::memory_order_release);
        return true;
    });
    return true;
}

void** ShadowVTableManager::original_vtable(void* instance) const {
    if (!instance) return nullptr;
    std::lock_guard lock(index().mutex);
    const auto it = state_->instances.find(instance);
    return it == state_->instances.end() ? load_vptr(instance) : it->second.target.vtable;
}

void** ShadowVTableManager::canonical_vtable(const void* instance) {
    if (!instance) return nullptr;
    auto* raw = const_cast<void*>(instance);
    auto& registry = index();
    if (registry.tracked_count.load(std::memory_order_acquire) == 0) {
        return load_vptr(raw);
    }
    std::lock_guard lock(registry.mutex);
    const auto owner = registry.owners.find(raw);
    if (owner == registry.owners.end()) return load_vptr(raw);
    const auto inst = owner->second->state_->instances.find(raw);
    return inst == owner->second->state_->instances.end() ? load_vptr(raw) : inst->second.target.vtable;
}

bool ShadowVTableManager::has_class_hooks(void** vtable) const {
    std::lock_guard lock(index().mutex);
    return std::any_of(state_->hooks.begin(), state_->hooks.end(),
                       [vtable](const auto& hook) { return !hook->instance && hook->original == vtable; });
}

uint64_t ShadowVTableManager::hook_instance_vslot(std::string_view owner, void* instance, size_t slot,
                                                  VCallSignature signature, int32_t priority, Callback&& callback) {
    std::lock_guard lock(index().mutex);
    const auto it = state_->instances.find(instance);
    if (it == state_->instances.end()) return 0;
    return state_->add(owner, instance, it->second.target, slot, signature, priority, std::move(callback));
}

uint64_t ShadowVTableManager::hook_class_vslot(std::string_view owner, Target target, size_t slot,
                                               VCallSignature signature, int32_t priority, Callback&& callback) {
    std::lock_guard lock(index().mutex);
    return state_->add(owner, nullptr, target, slot, signature, priority, std::move(callback));
}

bool ShadowVTableManager::unhook(uint64_t handle, std::string_view owner) {
    std::lock_guard lock(index().mutex);
    const auto it = std::find_if(state_->hooks.begin(), state_->hooks.end(), [&](const auto& hook) {
        return hook->id == handle && (owner.empty() || hook->owner == owner);
    });
    if (it == state_->hooks.end()) return false;
    const auto hook = *it;
    hook->active.store(false, std::memory_order_release);
    state_->hooks.erase(it);
    state_->refresh_hooks(hook->instance, hook->original);
    return true;
}

size_t ShadowVTableManager::unregister_mod(std::string_view owner) {
    std::lock_guard lock(index().mutex);
    const auto removed = std::erase_if(state_->hooks, [&](const auto& hook) {
        if (hook->owner != owner) return false;
        hook->active.store(false, std::memory_order_release);
        return true;
    });
    if (removed) {
        for (auto& [ptr, entry] : state_->instances) state_->refresh(ptr, entry);
    }
    return removed;
}

void ShadowVTableManager::clear() {
    std::lock_guard lock(index().mutex);
    while (!state_->instances.empty()) detach(state_->instances.begin()->first);
    for (const auto& hook : state_->hooks) hook->active.store(false, std::memory_order_release);
    state_->hooks.clear();
    state_->clones.clear();
}

void* ShadowVTableManager::route(void* instance, size_t slot, ArkVCallFrame& frame) {
    auto& registry = index();
    std::vector<std::shared_ptr<Hook>> callbacks;
    ShadowVTableManager* manager = nullptr;
    uint64_t generation = 0;
    void* original = nullptr;
    {
        std::lock_guard lock(registry.mutex);
        const auto it = registry.owners.find(instance);
        if (it == registry.owners.end()) return nullptr;
        manager = it->second;
        const auto& state = *manager->state_;
        const auto& entry = state.instances.at(instance);
        generation = entry.generation;
        original = entry.target.vtable[slot];
        for (const auto& hook : state.hooks) {
            if (hook->slot == slot && hook->matches(instance, entry.target.vtable)) callbacks.push_back(hook);
        }
    }
    EventDelivery delivery;
    for (const auto& hook : callbacks) {
        if (hook->active.load(std::memory_order_acquire) && !delivery.add(hook->callback(frame))) break;
    }
    if (!delivery.allows_default()) return nullptr;
    std::lock_guard lock(registry.mutex);
    const auto owner = registry.owners.find(instance);
    if (owner == registry.owners.end() || owner->second != manager) return nullptr;
    return manager->state_->instances.at(instance).generation == generation ? original : nullptr;
}

void* ShadowVTableManager::before_destroy(void* instance, size_t slot) {
    auto& registry = index();
    OnDestroy notify;
    void* original = nullptr;
    {
        std::lock_guard lock(registry.mutex);
        const auto it = registry.owners.find(instance);
        if (it == registry.owners.end()) return nullptr;
        auto& manager = *it->second;
        auto& entry = manager.state_->instances.at(instance);
        original = entry.target.vtable[slot];
        notify = std::move(entry.on_destroy);
        manager.detach(instance);
    }
    if (notify) notify(instance);
    return original;
}

} // namespace ark::core
