#include "ark/core/mod_bus.hpp"
#include "ark/core/crash_breadcrumb.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <utility>

namespace ark::core {

namespace {

thread_local ModBus::DispatchIdentity dispatch_identity;

std::vector<std::string>& tls_active_binary_mods() {
    thread_local std::vector<std::string> active;
    return active;
}

bool current_thread_in_binary_mod(std::string_view mod_id) noexcept {
    const auto& active = tls_active_binary_mods();
    return std::any_of(active.begin(), active.end(),
                       [&](const std::string& id) { return id == mod_id; });
}

bool current_thread_in_any_binary_mod() noexcept {
    return !tls_active_binary_mods().empty();
}

} // namespace

ModBus::ModBus(ILogger* logger) : logger_(logger) {}

bool ModBus::track_locked(std::string_view owner) {
    return ownership_.track(owner, [this](std::string_view id) { unregister_mod(id); },
                            1000, ResourceThread::Any);
}

ModBus::DispatchIdentity ModBus::current_dispatch() {
    return dispatch_identity;
}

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
    const auto existing = native_apis_.find(key);
    if (current_owner() && existing != native_apis_.end() &&
        existing->second->activation != current_owner()) return false;
    if (!track_locked(eff_registrant)) return false;
    auto rec = std::make_unique<StoredApi>();
    rec->activation = current_owner();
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

OwnerToken ModBus::active_native_provider(std::string_view registrant_mod_id) const {
    std::lock_guard lock(mutex_);
    OwnerToken provider;
    for (const auto& [_, entry] : native_apis_) {
        if (entry->registrant_mod_id != registrant_mod_id) continue;
        const auto& token = entry->activation;
        if (!token || token->backend != Backend::Native || !token->active() ||
            (provider && provider != token)) return {};
        provider = token;
    }
    return provider;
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
    if ((rec.activation && !rec.activation->active()) || (current_owner() && !current_owner()->active())) {
        return false;
    }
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
                                 std::string_view requester_mod_id,
                                 const void* expected_table) {
    if (owner_mod_id.empty() || api_name.empty()) return false;
    std::lock_guard lock(mutex_);
    const auto it = native_apis_.find(make_api_key(owner_mod_id, api_name));
    if (it == native_apis_.end() || !it->second) return false;
    // An older module generation must not withdraw a replacement's table.
    if (expected_table && it->second->api_table != expected_table) return false;
    if ((current_owner() || !requester_mod_id.empty()) && !same_owner(it->second->activation)) return false;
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
        if (!rec || (rec->activation && !rec->activation->active())) continue;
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
    if (!callback) return 0;
    return subscribe_v2(subscriber_mod_id, topic, 0, {},
        [fn = std::move(callback)](std::string_view t, std::string_view sender, std::string_view json) {
            fn(t, sender, json);
            return ARK_EVENT_PROPAGATE;
        });
}

uint64_t ModBus::subscribe_v2(std::string_view owner, std::string_view topic, int32_t priority,
                             EventFilter filter, EventV2Callback callback) {
    if (owner.empty() || (topic != "*" && !is_valid_name(topic)) || !callback) return 0;
    std::lock_guard lock(mutex_);
    const uint64_t handle = next_sub_handle_++;
    if (!track_locked(owner)) return 0;
    const auto pos = std::upper_bound(subscriptions_.begin(), subscriptions_.end(), priority,
                                     [](int32_t p, const Subscription& s) { return p > s.priority; });
    subscriptions_.insert(pos, Subscription{handle, std::string(owner), std::string(topic),
                                           priority, std::move(filter), std::move(callback), current_owner()});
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
        if (s.handle != handle || !same_owner(s.activation)) return false;
        return requester_mod_id.empty() || s.subscriber_mod_id == requester_mod_id;
    });
    return subscriptions_.size() != before;
}

size_t ModBus::publish(std::string_view sender_mod_id,
                       std::string_view topic,
                       std::string_view payload_json) const {
    return publish_v2(sender_mod_id, topic, payload_json).count;
}

EventDelivery ModBus::publish_v2(std::string_view sender, std::string_view topic, std::string_view json) const {
    EventDelivery delivery;
    if (topic.empty() || (current_owner() && !current_owner()->active())) return delivery;
    struct Match {
        uint64_t handle;
        std::string owner;
        EventV2Callback callback;
        OwnerToken activation;
    };
    std::vector<Match> matched;
    {
        std::lock_guard lock(mutex_);
        for (const auto& sub : subscriptions_) {
            if ((sub.topic == topic || sub.topic == "*") && sub.filter.matches({.topic = topic})) {
                matched.push_back({sub.handle, sub.subscriber_mod_id, sub.callback, sub.activation});
            }
        }
    }
    for (const auto& sub : matched) {
        {
            std::lock_guard lock(mutex_);
            if (std::none_of(subscriptions_.begin(), subscriptions_.end(),
                            [&](const Subscription& current) { return current.handle == sub.handle; })) continue;
        }
        OwnerScope scope(sub.activation);
        if (!scope.entered()) continue;
        CrashBreadcrumb::Scope bc(sub.owner, "modbus.event");
        if (!delivery.add(sub.callback(topic, sender, json))) break;
    }
    return delivery;
}

void ModBus::set_dispatch_thread_check(std::function<bool()> can_call) {
    std::lock_guard lock(mutex_);
    dispatch_thread_check_ = std::move(can_call);
}

std::vector<ModBus::EventListenerInfo> ModBus::event_listeners(std::string_view owner,
                                                              std::string_view topic) const {
    std::vector<EventListenerInfo> result;
    std::lock_guard lock(mutex_);
    for (const auto& sub : subscriptions_) {
        if (result.size() == 256) break;
        if (sub.subscriber_mod_id != owner || (current_owner() && !same_owner(sub.activation))) continue;
        if (!topic.empty() && ((sub.topic != topic && sub.topic != "*") ||
                               !sub.filter.matches({.topic = topic}))) continue;
        result.push_back({sub.handle, sub.topic, sub.priority, sub.filter.topic_prefix});
    }
    return result;
}

uint64_t ModBus::register_dispatch(std::string_view owner, std::string_view channel,
                                  uint32_t signature_hash, DispatchHandler handler) {
    if (!is_valid_name(owner) || !is_valid_name(channel) || !handler ||
        !channel.starts_with(owner) || channel.size() <= owner.size() + 1 || channel[owner.size()] != ':') return 0;
    std::lock_guard lock(mutex_);
    if (dispatch_.contains(std::string(channel)) || !track_locked(owner)) return 0;
    const uint64_t handle = next_sub_handle_++;
    dispatch_.emplace(channel, std::make_shared<DispatchRegistration>(
        DispatchRegistration{handle, std::string(owner), signature_hash, std::move(handler), current_owner()}));
    return handle;
}

bool ModBus::unregister_dispatch(uint64_t handle, std::string_view owner) {
    std::shared_ptr<const DispatchRegistration> retired;
    {
        std::lock_guard lock(mutex_);
        const auto it = std::find_if(dispatch_.begin(), dispatch_.end(), [&](const auto& item) {
            return item.second->handle == handle && item.second->owner == owner &&
                   same_owner(item.second->activation);
        });
        if (it == dispatch_.end()) return false;
        retired = std::move(it->second);
        dispatch_.erase(it);
    }
    return true;
}

ArkDispatchStatus ModBus::call_dispatch(std::string_view channel, uint32_t signature_hash,
                                       std::string_view payload, std::string& response,
                                       const OwnerToken& required_target) const {
    constexpr size_t kMaxPayload = 2 * 1024 * 1024;
    if (current_owner() && !current_owner()->active()) return ARK_DISPATCH_INVALID_ARGUMENT;
    if (!is_valid_name(channel) || payload.size() > kMaxPayload) return ARK_DISPATCH_INVALID_ARGUMENT;
    std::shared_ptr<const DispatchRegistration> target;
    {
        std::lock_guard lock(mutex_);
        if (dispatch_thread_check_ && !dispatch_thread_check_()) return ARK_DISPATCH_INVALID_ARGUMENT;
        const auto it = dispatch_.find(std::string(channel));
        if (it == dispatch_.end()) return ARK_DISPATCH_NOT_FOUND;
        target = it->second;
    }
    if ((required_target && target->activation != required_target) ||
        (target->activation && !target->activation->active())) return ARK_DISPATCH_NOT_FOUND;
    if (signature_hash != 0 && signature_hash != target->signature_hash) return ARK_DISPATCH_SIGNATURE_MISMATCH;

    thread_local unsigned depth = 0;
    if (depth >= 32) return ARK_DISPATCH_RECURSION_LIMIT;
    struct CallDepth {
        unsigned& value;
        explicit CallDepth(unsigned& depth) : value(depth) { ++value; }
        ~CallDepth() { --value; }
    } call_depth(depth);
    struct RestoreIdentity {
        DispatchIdentity previous;
        ~RestoreIdentity() { dispatch_identity = std::move(previous); }
    } restore{std::exchange(dispatch_identity, DispatchIdentity{current_owner(), target->activation})};
    OwnerScope scope(target->activation);
    if (!scope.entered()) return ARK_DISPATCH_NOT_FOUND;
    CrashBreadcrumb::Scope bc(target->owner, "modbus.dispatch");
    std::string result;
    const auto status = target->handler(payload, result);
    if (status != ARK_DISPATCH_OK) return status;
    // A synchronous reply belongs to the stack that made the call. It
    // cannot be routed by name to the caller's next activation.
    if (result.size() > kMaxPayload) return ARK_DISPATCH_HANDLER_ERROR;
    response = std::move(result);
    return ARK_DISPATCH_OK;
}

uint64_t ModBus::subscribe_binary(std::string_view subscriber_mod_id,
                                  std::string_view topic,
                                  BinaryEventCallback callback) {
    if (subscriber_mod_id.empty() || !is_valid_name(topic) || !callback) return 0;
    std::lock_guard lock(mutex_);
    const uint64_t handle = next_sub_handle_++;
    if (!track_locked(subscriber_mod_id)) return 0;
    binary_subscriptions_.push_back(BinarySubscription{
        handle, std::string(subscriber_mod_id), std::string(topic),
        nullptr, nullptr, std::move(callback), current_owner()});
    return handle;
}

uint64_t ModBus::subscribe_binary_c(std::string_view subscriber_mod_id,
                                    std::string_view topic,
                                    ArkModBinaryEventCallback cb,
                                    void* user_data) {
    if (subscriber_mod_id.empty() || !is_valid_name(topic) || !cb) return 0;
    std::lock_guard lock(mutex_);
    const uint64_t handle = next_sub_handle_++;
    if (!track_locked(subscriber_mod_id)) return 0;
    binary_subscriptions_.push_back(BinarySubscription{
        handle, std::string(subscriber_mod_id), std::string(topic),
        cb, user_data, {}, current_owner()});
    return handle;
}

bool ModBus::unsubscribe_binary(uint64_t handle, std::string_view requester_mod_id) {
    if (handle == 0) return false;
    std::string removed_mod;
    std::unique_lock lock(mutex_);
    const auto before = binary_subscriptions_.size();
    std::erase_if(binary_subscriptions_, [&](const BinarySubscription& s) {
        if (s.handle != handle || !same_owner(s.activation)) return false;
        if (!requester_mod_id.empty() && s.subscriber_mod_id != requester_mod_id) return false;
        removed_mod = resource_key(s.subscriber_mod_id);
        return true;
    });
    const bool erased = (binary_subscriptions_.size() != before);
    if (erased && !removed_mod.empty() && (!current_owner() || current_owner()->active()) &&
        !current_thread_in_binary_mod(removed_mod)) {
        dispatch_cv_.wait(lock, [&]() {
            auto it = in_flight_binary_dispatches_.find(removed_mod);
            return it == in_flight_binary_dispatches_.end() || it->second == 0u;
        });
    }
    return erased;
}

size_t ModBus::publish_binary(std::string_view sender_mod_id,
                              std::string_view topic,
                              uint32_t type_tag,
                              const void* payload_data,
                              uint32_t struct_size) const {
    if (topic.empty() || topic.size() > 128 || sender_mod_id.size() > 128) return 0;
    if (struct_size > 0 && !payload_data) return 0;
    if (current_owner() && !current_owner()->active()) return 0;

    struct Match {
        uint64_t handle = 0;
        std::string subscriber_mod_id;
        ArkModBinaryEventCallback c_cb = nullptr;
        void* c_user_data = nullptr;
        BinaryEventCallback cpp_cb;
        OwnerToken activation;
    };
    std::vector<Match> matched;
    {
        std::lock_guard lock(mutex_);
        if (binary_subscriptions_.empty()) return 0;
        for (const auto& s : binary_subscriptions_) {
            if (s.topic == topic || s.topic == "*") {
                matched.push_back(Match{s.handle, s.subscriber_mod_id, s.c_cb, s.c_user_data, s.cpp_cb, s.activation});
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

    size_t delivered = 0;
    for (const auto& m : matched) {
        OwnerScope scope(m.activation);
        if (!scope.entered()) continue;
        const auto key = resource_key(m.subscriber_mod_id);
        {
            std::lock_guard lock(mutex_);
            const bool still_registered = std::any_of(
                binary_subscriptions_.begin(), binary_subscriptions_.end(),
                [&](const BinarySubscription& cur) { return cur.handle == m.handle; });
            if (!still_registered || (m.activation && !m.activation->active())) continue;
            ++in_flight_binary_dispatches_[key];
        }
        struct InFlightGuard {
            const ModBus* bus;
            std::string mod_id;
            InFlightGuard(const ModBus* b, std::string id) : bus(b), mod_id(std::move(id)) {
                tls_active_binary_mods().push_back(mod_id);
            }
            ~InFlightGuard() {
                if (!tls_active_binary_mods().empty()) tls_active_binary_mods().pop_back();
                std::lock_guard lock(bus->mutex_);
                auto it = bus->in_flight_binary_dispatches_.find(mod_id);
                if (it != bus->in_flight_binary_dispatches_.end()) {
                    if (--it->second == 0u) {
                        bus->in_flight_binary_dispatches_.erase(it);
                    }
                }
                bus->dispatch_cv_.notify_all();
            }
        } in_flight_guard(this, key);

        CrashBreadcrumb::Scope bc(m.subscriber_mod_id, "modbus.binary_event");
        if (m.c_cb) {
            m.c_cb(&ev, m.c_user_data);
        } else if (m.cpp_cb) {
            m.cpp_cb(ev);
        }
        ++delivered;
    }
    return delivered;
}

size_t ModBus::unregister_mod(std::string_view mod_id) {
    if (mod_id.empty()) return 0;
    decltype(dispatch_) retired;
    std::unique_lock lock(mutex_);
    for (auto it = dispatch_.begin(); it != dispatch_.end();) {
        auto current = it++;
        if (current->second->activation == current_owner() && current->second->owner == mod_id) {
            retired.insert(dispatch_.extract(current));
        }
    }
    size_t removed = retired.size();
    for (auto it = native_apis_.begin(); it != native_apis_.end();) {
        if (it->second && it->second->activation == current_owner() &&
            (it->second->registrant_mod_id == mod_id || it->second->owner_mod_id == mod_id)) {
            it = native_apis_.erase(it);
            ++removed;
        } else {
            ++it;
        }
    }
    const auto before_subs = subscriptions_.size();
    std::erase_if(subscriptions_, [&](const Subscription& s) {
        return s.activation == current_owner() && s.subscriber_mod_id == mod_id;
    });
    removed += (before_subs - subscriptions_.size());

    const auto before_bin = binary_subscriptions_.size();
    std::erase_if(binary_subscriptions_, [&](const BinarySubscription& s) {
        return s.activation == current_owner() && s.subscriber_mod_id == mod_id;
    });
    removed += (before_bin - binary_subscriptions_.size());

    const auto mod_key = resource_key(mod_id);
    // Managed retirement polls the owner count. Only a live explicit
    // unsubscribe or an unmanaged caller needs the synchronous barrier.
    if ((!current_owner() || current_owner()->active()) && !current_thread_in_binary_mod(mod_key)) {
        dispatch_cv_.wait(lock, [&]() {
            auto it = in_flight_binary_dispatches_.find(mod_key);
            return it == in_flight_binary_dispatches_.end() || it->second == 0u;
        });
    }
    return removed;
}

void ModBus::clear() {
    decltype(dispatch_) retired;
    std::unique_lock lock(mutex_);
    retired.swap(dispatch_);
    native_apis_.clear();
    subscriptions_.clear();
    binary_subscriptions_.clear();
    if (!current_thread_in_any_binary_mod()) {
        dispatch_cv_.wait(lock, [&]() { return in_flight_binary_dispatches_.empty(); });
    }
}

} // namespace ark::core
