#include "ark/core/scene_handle_table.hpp"

#include <limits>

namespace ark::core {

namespace {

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
                                                 uint64_t root_node_handle) {
    std::lock_guard lock(mutex_);
    if (scene_ptr != nullptr) {
        for (uint32_t i = 0; i < scene_slots_.size(); ++i) {
            if (scene_slots_[i].alive && scene_slots_[i].raw_ptr == scene_ptr) {
                scene_slots_[i].root_node_handle = root_node_handle;
                scene_slots_[i].name = std::string(scene_name);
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
    slot.alive = true;
    slot.raw_ptr = scene_ptr;
    slot.root_node_handle = root_node_handle;
    slot.name = std::string(scene_name);
    return make_scene_handle(slot_idx, slot.generation);
}

SceneHandleTable::LookupResult SceneHandleTable::lookup_handle(std::string_view scene_name,
                                                               void* scene_ptr,
                                                               uint64_t root_node_handle) const {
    LookupResult result{};
    result.root_node_handle = root_node_handle;
    std::lock_guard lock(mutex_);
    for (uint32_t i = 0; i < scene_slots_.size(); ++i) {
        const auto& slot = scene_slots_[i];
        if (!slot.alive) continue;
        const bool ptr_match = (scene_ptr != nullptr && slot.raw_ptr == scene_ptr);
        const bool root_match = (scene_ptr == nullptr && root_node_handle != 0 &&
                                 slot.root_node_handle == root_node_handle);
        const bool name_match = (scene_ptr == nullptr && root_node_handle == 0 &&
                                 slot.name == scene_name);
        if (ptr_match || root_match || name_match) {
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

void SceneHandleTable::retire_slot(uint32_t slot_index) {
    if (slot_index == kInvalidSlot) return;
    std::lock_guard lock(mutex_);
    if (slot_index < scene_slots_.size() && scene_slots_[slot_index].alive) {
        auto& slot = scene_slots_[slot_index];
        slot.alive = false;
        slot.raw_ptr = nullptr;
        slot.root_node_handle = 0;
        slot.name.clear();
        slot.generation = (slot.generation == std::numeric_limits<uint32_t>::max())
                              ? 1u
                              : (slot.generation + 1u);
    }
}

ArkSceneHandle SceneHandleTable::retire_handle(std::string_view scene_name,
                                               void* scene_ptr,
                                               uint64_t root_node_handle) {
    const LookupResult found = lookup_handle(scene_name, scene_ptr, root_node_handle);
    retire_slot(found.slot_index);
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
