#pragma once

#include <mutex>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <typeindex>
#include <unordered_map>

namespace ark::runtime {

// Assembly only. Runtime feature availability is read through CapabilitySnapshot.
class ServiceLocator {
public:
    void provide_raw(std::type_index type, void* instance, const void* owner = nullptr) {
        provide_port_raw({}, type, instance, owner);
    }

    [[nodiscard]] void* find_raw(std::type_index type) const noexcept {
        std::lock_guard lock(mutex_);
        const auto it = services_.find(type);
        return it != services_.end() ? it->second.instance : nullptr;
    }

    [[nodiscard]] bool has_raw(std::type_index type) const noexcept {
        return find_raw(type) != nullptr;
    }

    void provide_port_raw(std::string_view port_name, std::type_index type, void* instance,
                          const void* owner = nullptr) {
        std::lock_guard lock(mutex_);
        const auto update = [&](auto& dest, const auto& key) {
            if (instance) {
                dest.insert_or_assign(key, Registration{instance, owner});
            } else if (auto it = dest.find(key); it != dest.end() && it->second.owner == owner) {
                dest.erase(it);
            }
        };
        update(services_, type);
        if (!port_name.empty()) update(ports_, std::string(port_name));
    }

    // A host-supplied service can satisfy a dependency, but cannot discharge
    // a module's own promise to publish the same port during this startup.
    [[nodiscard]] bool owns_port(std::string_view name, const void* owner) const {
        std::lock_guard lock(mutex_);
        const auto it = ports_.find(std::string(name));
        return it != ports_.end() && it->second.owner == owner;
    }

    void withdraw_owner(const void* owner) {
        std::lock_guard lock(mutex_);
        const auto owned = [owner](const auto& item) { return item.second.owner == owner; };
        std::erase_if(services_, owned);
        std::erase_if(ports_, owned);
        std::erase_if(flags_, owned);
    }

    template <typename PortT>
    void provide_port(PortT* instance) {
        static_assert(std::is_abstract_v<PortT>,
                      "ServiceLocator::provide_port<PortT> requires an abstract Port interface");
        provide_port_raw(PortT::kPortName, std::type_index(typeid(PortT*)), static_cast<void*>(instance));
    }

    [[nodiscard]] bool has_port(std::string_view port_name) const noexcept {
        std::lock_guard lock(mutex_);
        return ports_.contains(std::string(port_name));
    }

    template <typename T>
    void provide(T* instance) {
        provide_raw(std::type_index(typeid(T*)), static_cast<void*>(instance));
    }

    template <typename T>
    [[nodiscard]] bool has() const noexcept {
        return has_raw(std::type_index(typeid(T*)));
    }

    template <typename T>
    [[nodiscard]] T* get() const noexcept {
        return static_cast<T*>(find_raw(std::type_index(typeid(T*))));
    }

    template <typename T>
    [[nodiscard]] T& require() const {
        T* ptr = get<T>();
        if (!ptr) {
            throw std::logic_error("ServiceLocator: required service not registered");
        }
        return *ptr;
    }

    // Private flags for custom module registration. They never grant capabilities.
    void set_flag(std::string_view key, bool value, const void* owner = nullptr) {
        std::lock_guard lock(mutex_);
        flags_.insert_or_assign(std::string(key), Flag{value, owner});
    }

    [[nodiscard]] bool flag(std::string_view key) const noexcept {
        std::lock_guard lock(mutex_);
        const auto it = flags_.find(std::string(key));
        return it != flags_.end() && it->second.value;
    }

    void clear() {
        std::lock_guard lock(mutex_);
        services_.clear();
        ports_.clear();
        flags_.clear();
    }

private:
    mutable std::mutex mutex_;
    struct Registration {
        void* instance;
        const void* owner;
    };
    std::unordered_map<std::type_index, Registration> services_;
    std::unordered_map<std::string, Registration> ports_;
    struct Flag {
        bool value;
        const void* owner;
    };
    std::unordered_map<std::string, Flag> flags_;
};

} // namespace ark::runtime
