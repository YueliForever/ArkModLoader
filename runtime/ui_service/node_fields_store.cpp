#include "ui_service/node_fields_store.hpp"

#include <algorithm>
#include <bit>
#include <new>

namespace ark::runtime {

NodeFieldsStore::Field::~Field() {
    if (!data) return;
    if (destroy) {
        core::OwnerScope scope(activation);
        destroy(data);
    }
    ::operator delete(data, std::align_val_t(alignment));
}

void* NodeFieldsStore::get_or_create(Node node, std::string_view owner, std::string_view key,
                                    size_t size, size_t alignment, Construct construct,
                                    Destroy destroy, void* context, bool lua) {
    if (!node.raw || !node.handle || owner.empty() || key.empty() || size == 0 ||
        !std::has_single_bit(alignment) || !construct) return nullptr;

    alignment = std::max(alignment, alignof(std::max_align_t));
    const auto find_field = [&] {
        return std::find_if(fields_.begin(), fields_.end(), [&](const Field& field) {
            return field.matches(node) && field.owner == owner && field.key == key && field.lua == lua;
        });
    };
    const auto find_data = [&](const Field& field) {
        return field.size == size && field.alignment == alignment ? field.data : nullptr;
    };
    if (auto it = find_field(); it != fields_.end()) return find_data(*it);

    std::list<Field> pending;
    auto& field = pending.emplace_back(node, std::string(owner), std::string(key), size, alignment, lua);
    field.data = ::operator new(size, std::align_val_t(alignment), std::nothrow);
    if (!field.data || !construct(field.data, context)) return nullptr;
    field.destroy = destroy;
    if (auto it = find_field(); it != fields_.end()) return find_data(*it);
    fields_.splice(fields_.end(), pending);
    return field.data;
}

bool NodeFieldsStore::erase(Node node, std::string_view owner, std::string_view key) {
    bool erased = false;
    remove([&](const Field& field) {
        const bool match = !field.lua && field.matches(node) && field.owner == owner && field.key == key;
        erased |= match;
        return match;
    });
    return erased;
}

void NodeFieldsStore::invalidate(Node node) {
    remove([&](const Field& field) { return field.matches(node); });
}

void NodeFieldsStore::unload(std::string_view owner) {
    remove([&](const Field& field) { return field.owner == owner; });
}

void NodeFieldsStore::clear() {
    remove([](const Field&) { return true; });
}

} // namespace ark::runtime
