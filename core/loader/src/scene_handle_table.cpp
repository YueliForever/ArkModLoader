#include "ark/core/scene_handle_table.hpp"

#include <atomic>

namespace ark::core {

namespace {

std::atomic<uint64_t> next_generation{1};

ArkSceneHandle make_scene_handle(uint32_t slot_index, uint32_t generation) noexcept {
    return (static_cast<uint64_t>(generation) << 32) | static_cast<uint64_t>(slot_index + 1u);
}

bool unpack_scene_handle(ArkSceneHandle handle, uint32_t& out_slot, uint32_t& out_gen) noexcept {
    const uint32_t low = static_cast<uint32_t>(handle & 0xFFFFFFFFu);
    const uint32_t high = static_cast<uint32_t>(handle >> 32);
    if (low == 0 || high == 0) return false;
    out_slot = low - 1u;
    out_gen = high;
    return true;
}

} // namespace

ArkSceneHandle SceneHandleTable::allocate_handle(std::string_view scene_name,
                                                 void* scene_ptr,
                                                 uint64_t root_node_handle, uint64_t lifetime) {
    if (!scene_ptr && !root_node_handle) return ARK_INVALID_SCENE_HANDLE;
    std::lock_guard lock(mutex_);
    if (scene_ptr != nullptr) {
        for (uint32_t i = 0; i < scene_slots_.size(); ++i) {
            if (scene_slots_[i].alive && scene_slots_[i].address == reinterpret_cast<uintptr_t>(scene_ptr)) {
                if (scene_slots_[i].root_node_handle != root_node_handle || scene_slots_[i].name != scene_name ||
                    (lifetime && scene_slots_[i].lifetime != lifetime)) {
                    scene_slots_[i] = {};
                    break;
                }
                return make_scene_handle(i, scene_slots_[i].generation);
            }
        }
    }

    uint32_t slot_idx = static_cast<uint32_t>(scene_slots_.size());
    for (uint32_t i = 0; i < scene_slots_.size(); ++i) {
        if (!scene_slots_[i].alive) {
            slot_idx = i;
            break;
        }
    }
    if (slot_idx == scene_slots_.size()) {
        scene_slots_.push_back(ActiveSceneSlot{});
    }
    auto& slot = scene_slots_[slot_idx];
    const auto generation = next_generation.fetch_add(1, std::memory_order_relaxed);
    if (generation > UINT32_MAX) return ARK_INVALID_SCENE_HANDLE;
    slot.generation = static_cast<uint32_t>(generation);
    slot.alive = true;
    slot.lifetime = lifetime;
    slot.address = reinterpret_cast<uintptr_t>(scene_ptr);
    slot.root_node_handle = root_node_handle;
    slot.name = std::string(scene_name);
    return make_scene_handle(slot_idx, slot.generation);
}

SceneHandleTable::LookupResult SceneHandleTable::lookup_handle(std::string_view scene_name,
                                                               void* scene_ptr,
                                                               uint64_t root_node_handle, uint64_t lifetime) const {
    LookupResult result{};
    result.root_node_handle = root_node_handle;
    std::lock_guard lock(mutex_);
    for (uint32_t i = 0; i < scene_slots_.size(); ++i) {
        const auto& slot = scene_slots_[i];
        if (!slot.alive || (lifetime && lifetime != slot.lifetime)) continue;
        if (scene_ptr && slot.address != reinterpret_cast<uintptr_t>(scene_ptr)) continue;
        if (root_node_handle && root_node_handle != slot.root_node_handle) continue;
        if (slot.name == scene_name && (scene_ptr || root_node_handle)) {
            result.slot_index = i;
            result.handle = make_scene_handle(i, slot.generation);
            if (result.root_node_handle == 0) {
                result.root_node_handle = slot.root_node_handle;
            }
            break;
        }
    }
    return result;
}

void SceneHandleTable::retire_slot(ArkSceneHandle expected) {
    uint32_t index, generation;
    if (!unpack_scene_handle(expected, index, generation)) return;
    std::lock_guard lock(mutex_);
    if (index < scene_slots_.size() && scene_slots_[index].generation == generation) {
        scene_slots_[index] = {};
    }
}

ArkSceneHandle SceneHandleTable::retire_handle(std::string_view scene_name,
                                               void* scene_ptr,
                                               uint64_t root_node_handle) {
    const LookupResult found = lookup_handle(scene_name, scene_ptr, root_node_handle);
    retire_slot(found.handle);
    return found.handle;
}

bool SceneHandleTable::is_handle_valid(ArkSceneHandle handle) const {
    uint32_t slot_idx = 0;
    uint32_t gen = 0;
    if (!unpack_scene_handle(handle, slot_idx, gen)) return false;
    std::lock_guard lock(mutex_);
    return slot_idx < scene_slots_.size() &&
           scene_slots_[slot_idx].alive &&
           scene_slots_[slot_idx].generation == gen;
}

void SceneHandleTable::clear() {
    std::lock_guard lock(mutex_);
    scene_slots_.clear();
}

} // namespace ark::core
