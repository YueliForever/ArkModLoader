#pragma once

#include <cstdint>
#include <limits>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

#include "ark_api.h"

namespace ark::core {

/**
 * Generation-checked `ArkSceneHandle` lifecycle table.
 *
 * Strictly owns scene handle allocation, lookup, generation validation, and retirement;
 * C-ABI scene/frame event subscription and dispatch live in the runtime projection adapter
 * bound to `TypedEventBus`.
 */
class SceneHandleTable {
public:
    static constexpr uint32_t kInvalidSlot = std::numeric_limits<uint32_t>::max();

    struct LookupResult {
        ArkSceneHandle handle = ARK_INVALID_SCENE_HANDLE;
        uint64_t root_node_handle = 0;
        uint32_t slot_index = kInvalidSlot;
    };

    SceneHandleTable() = default;
    ~SceneHandleTable() = default;

    SceneHandleTable(const SceneHandleTable&) = delete;
    SceneHandleTable& operator=(const SceneHandleTable&) = delete;

    ArkSceneHandle allocate_handle(std::string_view scene_name,
                                   void* scene_ptr,
                                   uint64_t root_node_handle = 0, uint64_t lifetime = 0);

    [[nodiscard]] LookupResult lookup_handle(std::string_view scene_name,
                                             void* scene_ptr,
                                             uint64_t root_node_handle = 0, uint64_t lifetime = 0) const;

    void retire_slot(ArkSceneHandle expected);

    ArkSceneHandle retire_handle(std::string_view scene_name,
                                 void* scene_ptr,
                                 uint64_t root_node_handle = 0);

    [[nodiscard]] bool is_handle_valid(ArkSceneHandle handle) const;

    void clear();

private:
    struct ActiveSceneSlot {
        uint32_t generation = 0;
        bool alive = false;
        uint64_t lifetime = 0;
        uintptr_t address = 0;  // Opaque identity, never dereferenced.
        uint64_t root_node_handle = 0;
        std::string name;
    };

    mutable std::mutex mutex_;
    std::vector<ActiveSceneSlot> scene_slots_;
};

} // namespace ark::core
