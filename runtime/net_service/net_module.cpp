#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "generated/net_deps.generated.hpp"
#include "net_service/net_service.hpp"

namespace ark::runtime {
namespace {

class NetModule final : public NetModuleBase {
public:
    bool on_init(RuntimeContext& ctx) override {
        events_ = ctx.events;
        isolator_ = deps().sandbox_isolation;
        registry_service_ = deps().registry;

        const auto* credentials = ctx.platform_adapters.get<NetCredentialStore>(kNetCredentialStoreKey);
        net_service_ = std::make_unique<NetService>(
            ctx.base_files_dir + "/net_endpoints.cfg",
            std::move(ctx.http_transport),
            ctx.main_thread, credentials ? *credentials : NetCredentialStore{});
        if (ctx.image) {
            if (const auto profile = ctx.image->binding_profile()) {
                net_service_->configure_from_binding_profile(*profile);
            }
        }
        if (!ctx.base_files_dir.empty()) {
            std::vector<std::string> roots{
                ctx.base_files_dir + "/mod_data",
                ctx.base_files_dir + "/ark_asset_store",
                ctx.base_files_dir + "/import",
            };
            if (!ctx.cache_dir.empty()) roots.push_back(ctx.cache_dir);
            net_service_->set_allowed_download_roots(std::move(roots));
            net_service_->set_user_mod_data_root(ctx.base_files_dir + "/mod_data");
        }
        if (deps().mod_storage) {
            net_service_->set_writes_paused_checker([storage = deps().mod_storage]() {
                return storage->writes_paused();
            });
        }

        if (deps().network_mode_facet) {
            deps().network_mode_facet->set_network_mode(net_service_->network_mode());
        }
        if (deps().mod_bus_facet) {
            (void)net_service_->export_to_mod_bus(deps().mod_bus_facet->mod_bus());
        }

        net_service_->set_network_mode_changed_callback(
            [this](ArkNetworkMode mode, const std::optional<CommunityServerProfile>& prof) {
                CommunityIsolationPolicy iso_pol{};
                if (mode == ARK_NET_MODE_COMMUNITY && prof.has_value()) {
                    iso_pol.active = true;
                    iso_pol.server_id = prof->id;
                    iso_pol.api_origin = prof->api_origin;
                    iso_pol.allow_custom_song_scores = prof->allow_custom_song_scores;
                    iso_pol.allow_modified_gameplay_scores = prof->allow_modified_gameplay_scores;
                    iso_pol.allow_cloud_sync_custom_songs = prof->allow_cloud_sync_custom_songs;
                }
                if (deps().network_mode_facet) deps().network_mode_facet->set_network_mode(mode);
                if (isolator_) isolator_->set_network_mode(mode, iso_pol);
                if (registry_service_) {
                    registry_service_->set_network_mode(
                        mode, (mode == ARK_NET_MODE_COMMUNITY && prof.has_value())
                                  ? std::string_view(prof->id)
                                  : std::string_view{});
                }
                if (events_) events_->publish(NetworkModeChangedEvent{mode});
            });

        net_service_->set_server_environment_changed_callback(
            [this](bool is_official, ArkNetworkMode mode, std::string_view connected_url) {
                if (events_) {
                    events_->publish(ServerEnvironmentChangedEvent{
                        is_official, mode, std::string(connected_url)});
                }
            });

        ctx.publish->provide_service(net_service_.get());
        if (ctx.events) {
            subs_.subscribe<SandboxChangedEvent>(*ctx.events, [this](const SandboxChangedEvent& ev) {
                if (net_service_) net_service_->set_sandbox_mode(ev.mode);
            }, event_priority::kSandboxModule);
        }
        return true;
    }

    bool install_hooks(RuntimeContext& ctx) override {
        if (ctx.safe_mode || !ctx.has_rtti() || !ctx.inline_hooks_available || !deps().hook_facet) return true;
        // One optional installer owns both native entry points. Retain its
        // joint binding guard, while host routes and observers stay usable.
        if (ctx.is_capability_binding_ready(id(), "net_native_observe") &&
            ctx.is_capability_binding_ready(id(), "net_native_route")) {
            (void)net_service_->install_native_observer(*ctx.image, deps().hook_facet->hook_registry(), ctx.logger);
        }
        return true;
    }

    void on_runtime_ready(RuntimeContext&) override {
        if (!net_service_) return;
        const auto mode = net_service_->network_mode();
        const auto prof = net_service_->community_server_profile();
        if (registry_service_) {
            registry_service_->set_network_mode(
                mode, (mode == ARK_NET_MODE_COMMUNITY && prof.has_value())
                          ? std::string_view(prof->id)
                          : std::string_view{});
        }
        if (events_) {
            const auto info = net_service_->server_info();
            events_->publish(ServerEnvironmentChangedEvent{
                info.is_official, info.mode, info.connected_url});
        }
    }

    void shutdown() override {
        subs_.clear();
        events_ = nullptr;
        if (net_service_) {
            net_service_->set_server_environment_changed_callback({});
            net_service_->set_network_mode_changed_callback({});
            net_service_->unexport_from_mod_bus();
            net_service_->uninstall_native_observer();
        }
    }

    std::vector<std::string> provided_capabilities() const override {
        if (!net_service_) return {};
        std::vector<std::string> out{"net_route", "net_observe", "net_community_mode"};
        if (net_service_->is_exported()) out.emplace_back("net_c_abi");
        if (net_service_->has_native_observer()) out.emplace_back("net_native_observe");
        if (net_service_->has_native_router()) out.emplace_back("net_native_route");
        return out;
    }

private:
    EventSubscriptionScope subs_;
    TypedEventBus* events_ = nullptr;
    ISandboxIsolationPort* isolator_ = nullptr;
    IRegistryPort* registry_service_ = nullptr;
    std::unique_ptr<NetService> net_service_;
};

} // namespace

std::unique_ptr<IRuntimeModule> create_net_module() {
    return std::make_unique<NetModule>();
}

} // namespace ark::runtime
