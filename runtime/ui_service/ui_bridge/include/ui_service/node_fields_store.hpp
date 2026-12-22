#pragma once

#include "ark/core/activation.hpp"

#include <cstddef>
#include <cstdint>
#include <list>
#include <string>
#include <string_view>

namespace ark::runtime {

// Used on the GL thread. A handle includes the generation of the CocosBridge slot.
class NodeFieldsStore {
public:
    NodeFieldsStore() = default;
    NodeFieldsStore(const NodeFieldsStore&) = delete;
    NodeFieldsStore& operator=(const NodeFieldsStore&) = delete;

    struct Node {
        void* raw = nullptr;
        uint64_t handle = 0;
    };

    using Construct = bool (*)(void*, void*);
    using Destroy = void (*)(void*);

    void* get_or_create(Node node, std::string_view owner, std::string_view key,
                        size_t size, size_t alignment, Construct construct, Destroy destroy,
                        void* context, bool lua = false);
    bool erase(Node node, std::string_view owner, std::string_view key);
    void invalidate(Node node);
    template <typename Predicate>
    void invalidate_if(Predicate matches) {
        remove([&](const Field& field) { return matches(field.node.handle); });
    }
    void unload(std::string_view owner);
    void clear();
    [[nodiscard]] bool has_raw_node(void* raw) const noexcept {
        if (!raw) return false;
        for (const auto& field : fields_) {
            if (field.node.raw == raw) return true;
        }
        return false;
    }

private:
    struct Field {
        Node node;
        std::string owner;
        std::string key;
        size_t size;
        size_t alignment;
        bool lua;
        void* data = nullptr;
        Destroy destroy = nullptr;
        core::OwnerToken activation = core::current_owner();

        ~Field();
        bool matches(Node other) const noexcept {
            return node.handle == other.handle && node.raw == other.raw;
        }
    };

    template <typename Predicate>
    void remove(Predicate predicate) {
        // A field destructor may call back into the UI API.
        std::list<Field> retired;
        for (auto it = fields_.begin(); it != fields_.end();) {
            auto current = it++;
            if (predicate(*current)) retired.splice(retired.end(), fields_, current);
        }
    }

    std::list<Field> fields_;
};
} // namespace ark::runtime
