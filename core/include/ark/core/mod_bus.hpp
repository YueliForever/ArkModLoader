#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "ark/core/activation.hpp"
#include "ark/core/event_result.hpp"
#include "ark/core/hal.hpp"
#include "ark_api.h"

namespace ark::core {

struct NativeModApiRecord {
    std::string owner_mod_id;
    std::string api_name;
    uint32_t api_version = 0;
    uint32_t struct_size = 0;
    const void* api_table = nullptr;
    std::string registrant_mod_id;
};

/**
 * Unified Cross-Mod Public API Registry & Event Bus (JSON + High-Frequency Binary).
 *
 * Shared by BOTH Native C/C++ plugins (via ArkHostAPI v0.7) and Lua 5.4 Mods (via ark.mods.*):
 *  - Native library Mods export versioned C-ABI vtables (`export_native_api` / `import_native_api`).
 *  - Mods can publish/subscribe to named JSON topics (`publish` / `subscribe`) for Lua interop.
 *  - Native modules & standalone C-ABI extensions can publish/subscribe to high-frequency
 *    zero-JSON binary struct topics (`publish_binary` / `subscribe_binary_c`) for per-frame,
 *    touch, judgement, and lifecycle hot paths.
 */
class ModBus {
public:
    using EventCallback = std::function<void(std::string_view topic,
                                             std::string_view sender_mod_id,
                                             std::string_view payload_json)>;

    using BinaryEventCallback = std::function<void(const ArkModBinaryEvent& event)>;

    using EventV2Callback = std::function<ArkEventResult(std::string_view, std::string_view, std::string_view)>;
    using DispatchHandler = std::function<ArkDispatchStatus(std::string_view, std::string&)>;

    explicit ModBus(ILogger* logger = nullptr);
    ~ModBus();

    /* Native C-ABI Interface Export / Import */
    bool export_native_api(std::string_view owner_mod_id,
                           std::string_view api_name,
                           uint32_t api_version,
                           const void* api_table,
                           uint32_t struct_size,
                           std::string_view registrant_mod_id = {});

    // Discovery for host routing only. A name cannot authenticate the caller.
    [[nodiscard]] OwnerToken active_native_provider(std::string_view registrant_mod_id) const;

    bool import_native_api(std::string_view owner_mod_id,
                           std::string_view api_name,
                           uint32_t min_api_version,
                           ArkModApiExport* out_export) const;

    bool unexport_native_api(std::string_view owner_mod_id,
                             std::string_view api_name,
                             std::string_view requester_mod_id = {},
                             const void* expected_table = nullptr);

    [[nodiscard]] std::vector<NativeModApiRecord> list_native_apis(std::string_view owner_filter = {}) const;

    /* Unified JSON Topic Event Bus (re-entrancy safe) */
    uint64_t subscribe(std::string_view subscriber_mod_id,
                       std::string_view topic,
                       EventCallback callback);

    uint64_t subscribe_c(std::string_view subscriber_mod_id,
                         std::string_view topic,
                         ArkModBusCallback cb,
                         void* user_data);

    bool unsubscribe(uint64_t handle, std::string_view requester_mod_id = {});

    size_t publish(std::string_view sender_mod_id,
                   std::string_view topic,
                   std::string_view payload_json) const;

    uint64_t subscribe_v2(std::string_view owner, std::string_view topic, int32_t priority,
                          EventFilter filter, EventV2Callback callback);
    EventDelivery publish_v2(std::string_view sender, std::string_view topic, std::string_view json) const;
    struct EventListenerInfo {
        uint64_t handle;
        std::string topic;
        int32_t priority;
        std::string topic_prefix;
    };
    [[nodiscard]] std::vector<EventListenerInfo> event_listeners(std::string_view owner,
                                                                 std::string_view topic = {}) const;

    // The current Dispatch call only. Nested calls have their own initiator
    // and executor. Authority always follows the executor.
    struct DispatchIdentity {
        OwnerToken initiator;
        OwnerToken executor;
    };
    [[nodiscard]] static DispatchIdentity current_dispatch();

    void set_dispatch_thread_check(std::function<bool()> can_call);
    uint64_t register_dispatch(std::string_view owner, std::string_view channel,
                               uint32_t signature_hash, DispatchHandler handler);
    bool unregister_dispatch(uint64_t handle, std::string_view owner);
    ArkDispatchStatus call_dispatch(std::string_view channel, uint32_t signature_hash,
                                    std::string_view payload, std::string& response,
                                    const OwnerToken& required_target = {}) const;

    /* High-Frequency Zero-JSON Binary Event Channel (re-entrancy safe) */
    uint64_t subscribe_binary(std::string_view subscriber_mod_id,
                              std::string_view topic,
                              BinaryEventCallback callback);

    uint64_t subscribe_binary_c(std::string_view subscriber_mod_id,
                                std::string_view topic,
                                ArkModBinaryEventCallback cb,
                                void* user_data);

    bool unsubscribe_binary(uint64_t handle, std::string_view requester_mod_id = {});

    size_t publish_binary(std::string_view sender_mod_id,
                          std::string_view topic,
                          uint32_t type_tag,
                          const void* payload_data,
                          uint32_t struct_size) const;

    /* Clean teardown on Mod unload / hot reload / shutdown */
    size_t unregister_mod(std::string_view mod_id);
    void clear();

private:
    struct StoredApi {
        const char* owner_mod_id_cstr = nullptr;
        const char* api_name_cstr = nullptr;
        std::string owner_mod_id;
        std::string api_name;
        uint32_t api_version = 0;
        uint32_t struct_size = 0;
        const void* api_table = nullptr;
        std::string registrant_mod_id;
        OwnerToken activation;
    };

    struct Subscription {
        uint64_t handle = 0;
        std::string subscriber_mod_id;
        std::string topic;
        int32_t priority = 0;
        EventFilter filter;
        EventV2Callback callback;
        OwnerToken activation;
    };

    struct DispatchRegistration {
        uint64_t handle;
        std::string owner;
        uint32_t signature_hash;
        DispatchHandler handler;
        OwnerToken activation;
    };

    struct BinarySubscription {
        uint64_t handle = 0;
        std::string subscriber_mod_id;
        std::string subscriber_key;
        std::string topic;
        ArkModBinaryEventCallback c_cb = nullptr;
        void* c_user_data = nullptr;
        BinaryEventCallback cpp_cb;
        OwnerToken activation;
        std::atomic<bool> active{true};
        std::atomic<uint32_t> in_flight{0};
    };

    struct StringViewHash {
        using is_transparent = void;
        size_t operator()(std::string_view sv) const noexcept { return std::hash<std::string_view>{}(sv); }
        size_t operator()(const std::string& s) const noexcept { return std::hash<std::string_view>{}(s); }
    };

    struct BinaryTopicIndex {
        std::unordered_map<std::string, std::vector<std::shared_ptr<BinarySubscription>>,
                           StringViewHash, std::equal_to<>> by_topic;
        std::vector<std::shared_ptr<BinarySubscription>> wildcards;
    };

    static bool is_valid_name(std::string_view s) noexcept;
    static std::string make_api_key(std::string_view owner, std::string_view name);
    const char* intern_api_string_locked(std::string_view s);
    void publish_binary_index_locked(
        std::vector<std::unique_ptr<const BinaryTopicIndex>>& out_reclaimed);
    void reclaim_retired_binary_indices_locked(
        std::vector<std::unique_ptr<const BinaryTopicIndex>>& out_reclaimed);

    ILogger* logger_ = nullptr;
    mutable std::mutex mutex_;
    mutable std::condition_variable dispatch_cv_;
    // Pointer-stable interned strings so ArkModApiExport::owner_mod_id / api_name never dangle even after unexport.
    std::unordered_set<std::string> interned_api_strings_;
    std::unordered_map<std::string, std::unique_ptr<StoredApi>> native_apis_;
    std::vector<Subscription> subscriptions_;
    std::vector<std::shared_ptr<BinarySubscription>> binary_subscriptions_;
    std::atomic<const BinaryTopicIndex*> binary_index_{nullptr};
    mutable std::atomic<uint32_t> binary_publish_readers_{0};
    std::vector<std::unique_ptr<const BinaryTopicIndex>> retired_binary_indices_;
    std::unordered_map<std::string, std::shared_ptr<const DispatchRegistration>> dispatch_;
    std::function<bool()> dispatch_thread_check_;
    uint64_t next_sub_handle_ = 1;
    ResourceDomain ownership_;
    bool track_locked(std::string_view owner);
};

} // namespace ark::core
