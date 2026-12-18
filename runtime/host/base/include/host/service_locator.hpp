#pragma once

#include <mutex>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <typeindex>
#include <unordered_map>

namespace ark::runtime {

// Published after binding and again when the graphics context becomes ready.
// Consumers can observe changes without accessing the service directory.
class RuntimeFeatureFlags {
public:
    void set_flag(std::string_view key, bool value) {
        std::lock_guard lock(mutex_);
        flags_.insert_or_assign(std::string(key), value);
    }

    [[nodiscard]] bool flag(std::string_view key) const noexcept {
        std::lock_guard lock(mutex_);
        const auto it = flags_.find(std::string(key));
        return it != flags_.end() && it->second;
    }

    void clear() {
        std::lock_guard lock(mutex_);
        flags_.clear();
    }

private:
    mutable std::mutex mutex_;
    std::unordered_map<std::string, bool> flags_;
};

/**
 * Unified Type-Indexed Service Locator & Runtime Feature Flags.
 *
 * ModuleRegistry owns the assembly directory. Modules publish once during
 * on_init(). Generated module and Lua registrars borrow only the entries their
 * manifests declare. Runtime flags remain live across readiness transitions.
 */
class ServiceLocator {
public:
    void provide_raw(std::type_index type, void* instance) {
        std::lock_guard lock(mutex_);
        if (instance) {
            services_.insert_or_assign(type, instance);
        } else {
            services_.erase(type);
        }
    }

    [[nodiscard]] void* find_raw(std::type_index type) const noexcept {
        std::lock_guard lock(mutex_);
        const auto it = services_.find(type);
        return it != services_.end() ? it->second : nullptr;
    }

    [[nodiscard]] bool has_raw(std::type_index type) const noexcept {
        return find_raw(type) != nullptr;
    }

    void provide_port_raw(std::string_view port_name, std::type_index type, void* instance) {
        std::lock_guard lock(mutex_);
        if (instance) {
            services_.insert_or_assign(type, instance);
            if (!port_name.empty()) {
                ports_.insert_or_assign(std::string(port_name), instance);
            }
        } else {
            services_.erase(type);
            if (!port_name.empty()) {
                ports_.erase(std::string(port_name));
            }
        }
    }

    template <typename PortT>
    void provide_port(PortT* instance) {
        static_assert(std::is_abstract_v<PortT>,
                      "ServiceLocator::provide_port<PortT> requires an abstract Port interface");
        provide_port_raw(PortT::kPortName, std::type_index(typeid(PortT*)), static_cast<void*>(instance));
    }

    [[nodiscard]] bool has_port(std::string_view port_name) const noexcept {
        std::lock_guard lock(mutex_);
        const auto it = ports_.find(std::string(port_name));
        return it != ports_.end() && it->second != nullptr;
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

    void set_flag(std::string_view key, bool value) { flags_.set_flag(key, value); }
    [[nodiscard]] bool flag(std::string_view key) const noexcept { return flags_.flag(key); }
    [[nodiscard]] const RuntimeFeatureFlags& flags() const noexcept { return flags_; }

    void clear() {
        std::lock_guard lock(mutex_);
        services_.clear();
        ports_.clear();
        flags_.clear();
    }

private:
    mutable std::mutex mutex_;
    std::unordered_map<std::type_index, void*> services_;
    std::unordered_map<std::string, void*> ports_;
    RuntimeFeatureFlags flags_;
};

} // namespace ark::runtime
