#include "ark/core/mod_bus.hpp"
#include "ark/core/crash_breadcrumb.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <utility>

namespace ark::core {

ModBus::ModBus(ILogger* logger) : logger_(logger) {}

bool ModBus::is_valid_name(std::string_view s) noexcept {
    if (s.empty() || s.size() > 128) return false;
    for (unsigned char c : s) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                        (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.' || c == ':';
        if (!ok) return false;
    }
    return true;
}

std::string ModBus::make_api_key(std::string_view owner, std::string_view name) {
    std::string key;
    key.reserve(owner.size() + 1 + name.size());
    key.append(owner);
    key.push_back(':');
    key.append(name);
    return key;
}

bool ModBus::export_native_api(std::string_view owner_mod_id,
                               std::string_view api_name,
                               uint32_t api_version,
                               const void* api_table,
                               uint32_t struct_size,
                               std::string_view registrant_mod_id) {
    if (!is_valid_name(owner_mod_id) || !is_valid_name(api_name) ||
        api_version == 0 || !api_table || struct_size == 0) {
        return false;
    }
    const std::string_view eff_registrant = registrant_mod_id.empty() ? owner_mod_id : registrant_mod_id;
    if (!is_valid_name(eff_registrant)) {
        return false;
    }
    std::lock_guard lock(mutex_);
    const std::string key = make_api_key(owner_mod_id, api_name);
    auto rec = std::make_unique<StoredApi>();
    rec->owner_mod_id = std::string(owner_mod_id);
    rec->api_name = std::string(api_name);
    rec->api_version = api_version;
    rec->struct_size = struct_size;
    rec->api_table = api_table;
    rec->registrant_mod_id = std::string(eff_registrant);
    native_apis_[key] = std::move(rec);
    if (logger_) {
        logger_->log(ARK_LOG_INFO, "ModBus", "Exported native API '" + key + "'");
    }
    return true;
}

bool ModBus::import_native_api(std::string_view owner_mod_id,
                               std::string_view api_name,
                               uint32_t min_api_version,
                               ArkModApiExport* out_export) const {
    if (owner_mod_id.empty() || api_name.empty() || !out_export) return false;
    std::lock_guard lock(mutex_);
    const auto it = native_apis_.find(make_api_key(owner_mod_id, api_name));
    if (it == native_apis_.end() || !it->second) return false;
    const StoredApi& rec = *it->second;
    if (min_api_version != 0) {
        if ((rec.api_version >> 16) != (min_api_version >> 16) ||
            rec.api_version < min_api_version) {
            return false;
        }
    }
    out_export->owner_mod_id = rec.owner_mod_id.c_str();
    out_export->api_name = rec.api_name.c_str();
    out_export->api_version = rec.api_version;
    out_export->struct_size = rec.struct_size;
    out_export->api_table = rec.api_table;
    return true;
}

bool ModBus::unexport_native_api(std::string_view owner_mod_id,
                                 std::string_view api_name,
                                 std::string_view requester_mod_id) {
    if (owner_mod_id.empty() || api_name.empty()) return false;
    std::lock_guard lock(mutex_);
    const auto it = native_apis_.find(make_api_key(owner_mod_id, api_name));
    if (it == native_apis_.end() || !it->second) return false;
    if (!requester_mod_id.empty() &&
        it->second->registrant_mod_id != requester_mod_id &&
        it->second->owner_mod_id != requester_mod_id) {
        return false;
    }
    native_apis_.erase(it);
    return true;
}

std::vector<NativeModApiRecord> ModBus::list_native_apis(std::string_view owner_filter) const {
    std::lock_guard lock(mutex_);
    std::vector<NativeModApiRecord> out;
    out.reserve(native_apis_.size());
    for (const auto& [k, rec] : native_apis_) {
        (void)k;
        if (!rec) continue;
        if (!owner_filter.empty() && rec->owner_mod_id != owner_filter) continue;
        out.push_back(NativeModApiRecord{
            rec->owner_mod_id, rec->api_name, rec->api_version, rec->struct_size,
            rec->api_table, rec->registrant_mod_id});
    }
    std::sort(out.begin(), out.end(), [](const NativeModApiRecord& a, const NativeModApiRecord& b) {
        if (a.owner_mod_id != b.owner_mod_id) return a.owner_mod_id < b.owner_mod_id;
        return a.api_name < b.api_name;
    });
    return out;
}

uint64_t ModBus::subscribe(std::string_view subscriber_mod_id,
                           std::string_view topic,
                           EventCallback callback) {
    if (subscriber_mod_id.empty() || !is_valid_name(topic) || !callback) return 0;
    std::lock_guard lock(mutex_);
    const uint64_t handle = next_sub_handle_++;
    subscriptions_.push_back(Subscription{
        handle, std::string(subscriber_mod_id), std::string(topic), std::move(callback)});
    return handle;
}

uint64_t ModBus::subscribe_c(std::string_view subscriber_mod_id,
                             std::string_view topic,
                             ArkModBusCallback cb,
                             void* user_data) {
    if (!cb) return 0;
    return subscribe(subscriber_mod_id, topic,
                     [cb, user_data](std::string_view t, std::string_view sender, std::string_view json) {
                         std::string t_str(t);
                         std::string s_str(sender);
                         std::string p_str(json);
                         cb(t_str.c_str(), s_str.c_str(), p_str.c_str(), user_data);
                     });
}

bool ModBus::unsubscribe(uint64_t handle, std::string_view requester_mod_id) {
    if (handle == 0) return false;
    std::lock_guard lock(mutex_);
    const auto before = subscriptions_.size();
    std::erase_if(subscriptions_, [&](const Subscription& s) {
        if (s.handle != handle) return false;
        return requester_mod_id.empty() || s.subscriber_mod_id == requester_mod_id;
    });
    return subscriptions_.size() != before;
}

size_t ModBus::publish(std::string_view sender_mod_id,
                       std::string_view topic,
                       std::string_view payload_json) const {
    if (topic.empty()) return 0;
    struct MatchedSub {
        std::string subscriber_mod_id;
        EventCallback callback;
    };
    std::vector<MatchedSub> matched;
    {
        std::lock_guard lock(mutex_);
        for (const auto& s : subscriptions_) {
            if (s.topic == topic || s.topic == "*") {
                matched.push_back(MatchedSub{s.subscriber_mod_id, s.callback});
            }
        }
    }
    for (const auto& sub : matched) {
        if (sub.callback) {
            CrashBreadcrumb::Scope bc(sub.subscriber_mod_id, "modbus.event");
            sub.callback(topic, sender_mod_id, payload_json);
        }
    }
    return matched.size();
}

uint64_t ModBus::subscribe_binary(std::string_view subscriber_mod_id,
                                  std::string_view topic,
                                  BinaryEventCallback callback) {
    if (subscriber_mod_id.empty() || !is_valid_name(topic) || !callback) return 0;
    std::lock_guard lock(mutex_);
    const uint64_t handle = next_sub_handle_++;
    binary_subscriptions_.push_back(BinarySubscription{
        handle, std::string(subscriber_mod_id), std::string(topic),
        nullptr, nullptr, std::move(callback)});
    return handle;
}

uint64_t ModBus::subscribe_binary_c(std::string_view subscriber_mod_id,
                                    std::string_view topic,
                                    ArkModBinaryEventCallback cb,
                                    void* user_data) {
    if (subscriber_mod_id.empty() || !is_valid_name(topic) || !cb) return 0;
    std::lock_guard lock(mutex_);
    const uint64_t handle = next_sub_handle_++;
    binary_subscriptions_.push_back(BinarySubscription{
        handle, std::string(subscriber_mod_id), std::string(topic),
        cb, user_data, {}});
    return handle;
}

bool ModBus::unsubscribe_binary(uint64_t handle, std::string_view requester_mod_id) {
    if (handle == 0) return false;
    std::lock_guard lock(mutex_);
    const auto before = binary_subscriptions_.size();
    std::erase_if(binary_subscriptions_, [&](const BinarySubscription& s) {
        if (s.handle != handle) return false;
        return requester_mod_id.empty() || s.subscriber_mod_id == requester_mod_id;
    });
    return binary_subscriptions_.size() != before;
}

size_t ModBus::publish_binary(std::string_view sender_mod_id,
                              std::string_view topic,
                              uint32_t type_tag,
                              const void* payload_data,
                              uint32_t struct_size) const {
    if (topic.empty() || topic.size() > 128 || sender_mod_id.size() > 128) return 0;
    if (struct_size > 0 && !payload_data) return 0;

    struct Match {
        std::string subscriber_mod_id;
        ArkModBinaryEventCallback c_cb = nullptr;
        void* c_user_data = nullptr;
        BinaryEventCallback cpp_cb;
    };
    std::vector<Match> matched;
    {
        std::lock_guard lock(mutex_);
        if (binary_subscriptions_.empty()) return 0;
        for (const auto& s : binary_subscriptions_) {
            if (s.topic == topic || s.topic == "*") {
                matched.push_back(Match{s.subscriber_mod_id, s.c_cb, s.c_user_data, s.cpp_cb});
            }
        }
    }
    if (matched.empty()) return 0;

    std::array<char, 136> topic_buf{};
    std::array<char, 136> sender_buf{};
    std::memcpy(topic_buf.data(), topic.data(), topic.size());
    topic_buf[topic.size()] = '\0';
    if (!sender_mod_id.empty()) {
        std::memcpy(sender_buf.data(), sender_mod_id.data(), sender_mod_id.size());
    }
    sender_buf[sender_mod_id.size()] = '\0';

    ArkModBinaryEvent ev{};
    ev.topic = topic_buf.data();
    ev.sender_mod_id = sender_buf.data();
    ev.type_tag = type_tag;
    ev.struct_size = struct_size;
    ev.payload_data = payload_data;

    for (const auto& m : matched) {
        CrashBreadcrumb::Scope bc(m.subscriber_mod_id, "modbus.binary_event");
        if (m.c_cb) {
            m.c_cb(&ev, m.c_user_data);
        } else if (m.cpp_cb) {
            m.cpp_cb(ev);
        }
    }
    return matched.size();
}

size_t ModBus::unregister_mod(std::string_view mod_id) {
    if (mod_id.empty()) return 0;
    std::lock_guard lock(mutex_);
    size_t removed = 0;
    for (auto it = native_apis_.begin(); it != native_apis_.end();) {
        if (it->second &&
            (it->second->registrant_mod_id == mod_id || it->second->owner_mod_id == mod_id)) {
            it = native_apis_.erase(it);
            ++removed;
        } else {
            ++it;
        }
    }
    const auto before_subs = subscriptions_.size();
    std::erase_if(subscriptions_, [&](const Subscription& s) {
        return s.subscriber_mod_id == mod_id;
    });
    removed += (before_subs - subscriptions_.size());

    const auto before_bin = binary_subscriptions_.size();
    std::erase_if(binary_subscriptions_, [&](const BinarySubscription& s) {
        return s.subscriber_mod_id == mod_id;
    });
    removed += (before_bin - binary_subscriptions_.size());
    return removed;
}

void ModBus::clear() {
    std::lock_guard lock(mutex_);
    native_apis_.clear();
    subscriptions_.clear();
    binary_subscriptions_.clear();
}

} // namespace ark::core
