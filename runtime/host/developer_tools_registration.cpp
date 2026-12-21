#include "host/host_registrations.hpp"

#include <algorithm>
#include <charconv>
#include <cmath>
#include "ark/core/mod_bus.hpp"
#include "host/host_diagnostics_port.hpp"
#include "host/main_thread_dispatcher.hpp"
#include "ipc_service/ipc_bridge_service.hpp"
#include "mod_discovery/hot_reload_manager.hpp"
#include "ui_service/ui_bridge_port.hpp"
#include "ui_service/ui_tree_port.hpp"

namespace ark::runtime {

DeveloperToolsRegistration::DeveloperToolsRegistration(
    IpcBridgeService& ipc, MainThreadDispatcher& main_thread, core::ModBus& bus,
    std::weak_ptr<HotReloadManager> manager, IUiTreePort* tree, IUiBridgePort* ui,
    const IHostDiagnosticsPort* diagnostics)
    : ipc_(ipc), main_thread_(main_thread), ui_(ui), outline_(std::make_shared<uint64_t>(0)) {
    ipc.rpc_router().bind_developer_tools(
        [&ipc, &main_thread, &bus, manager, tree, ui, diagnostics, outline = outline_](
            std::string_view method, std::string_view mod_id, const core::json::JsonVal& params) {
            using Router = IpcJsonRpcRouter;
            using core::json::JsonArray;
            using core::json::JsonObject;
            using core::json::JsonVal;
            const auto fail = [](std::string message, int code = Router::kErrInvalidParams) {
                return Router::RpcCallResult{false, JsonVal{nullptr}, code, std::move(message)};
            };
            const auto ok = [](JsonVal result) { return Router::RpcCallResult{true, std::move(result), 0, {}}; };
            auto reload = manager.lock();
            if (!reload) return fail("Developer tools unavailable", Router::kErrInternalError);
            if (!main_thread.is_main_thread()) return fail("GL thread unavailable", Router::kErrInternalError);
            if (method == "dev.sync") {
                if (ipc.owner_mod_id() == mod_id) {
                    return fail("Start IPC from the protected Mod Manager before syncing its target");
                }
                const auto pending = [&](uint64_t id) {
                    return ok(JsonVal{JsonObject{{"pending", JsonVal{true}}, {"request_id", JsonVal{std::to_string(id)}}}});
                };
                SingleReloadResult result;
                if (const auto* key = params.find("request_id")) {
                    const auto id = key->as_str();
                    uint64_t number = 0;
                    auto parsed = std::from_chars(id.data(), id.data() + id.size(), number);
                    if (parsed.ec != std::errc{} || parsed.ptr != id.data() + id.size()) return fail("Invalid sync id");
                    const auto ticket = main_thread.find_request(number);
                    if (!ticket) return fail("Unconfirmed sync. Receipt expired or unavailable");
                    const auto receipt = ticket.receipt();
                    if (!receipt) return pending(number);
                    const auto* sync = std::any_cast<DevSyncResult>(&receipt->result);
                    if (!sync || sync->target != mod_id) return fail("Unconfirmed sync for this target");
                    result = *sync;
                } else {
                    const auto* value = params.find("changes");
                    const auto* changes = value ? value->as_arr() : nullptr;
                    if (!changes) return fail("Expected a changes array");
                    if (const auto* async = params.find("async"); async && async->as_bool()) {
                        std::string error;
                        const auto ticket = reload->submit_sync(std::string(mod_id), *changes, error);
                        return ticket ? pending(ticket.id()) : fail(error);
                    }
                    result = reload->sync_dev_files(mod_id, *changes);
                }
                if (!result.files_committed) return fail(result.error);
                JsonArray reloaded;
                for (const auto& id : result.reloaded_ids) reloaded.emplace_back(JsonVal{id});
                return ok(JsonVal{JsonObject{{"reloaded", JsonVal{std::move(reloaded)}},
                    {"files_committed", JsonVal{result.files_committed}},
                    {"configuration_saved", JsonVal{result.configuration_saved}},
                    {"requires_restart", JsonVal{result.requires_restart}},
                    {"unconfirmed", JsonVal{result.unconfirmed}},
                    {"stage", JsonVal{result.stage}},
                    {"reload_error", JsonVal{result.ok ? std::string{} : result.error}}}});
            }
            if (method == "dev.diagnostics_snapshot") {
                if (!diagnostics) return fail("Host diagnostics unavailable", Router::kErrInternalError);
                // Pairing grants a Mod scope, not local access to other identities.
                return ok(diagnostics->collect_snapshot(true));
            }
            if (method == "events.trace_snapshot") {
                const auto* value = params.find("topic");
                JsonArray listeners;
                for (const auto& listener : bus.event_listeners(mod_id, value ? value->as_str() : "")) {
                    listeners.emplace_back(JsonVal{JsonObject{
                        {"handle", JsonVal{std::to_string(listener.handle)}}, {"topic", JsonVal{listener.topic}},
                        {"priority", JsonVal{static_cast<double>(listener.priority)}},
                        {"topic_prefix", JsonVal{listener.topic_prefix}},
                    }});
                }
                return ok(JsonVal{JsonObject{{"listeners", JsonVal{std::move(listeners)}}}});
            }
            if (!tree || !ui) return fail("UI inspector unavailable", Router::kErrInternalError);
            auto root = ui->active_scene_root_handle();
            if (!root) root = tree->get_running_scene_handle();
            if (!root || !ui->is_valid(root)) return fail("No active scene", Router::kErrInternalError);
            const auto bounds_json = [](const NodeBounds& bounds) {
                return JsonVal{JsonObject{{"cx", JsonVal{static_cast<double>(bounds.cx)}},
                    {"cy", JsonVal{static_cast<double>(bounds.cy)}}, {"width", JsonVal{static_cast<double>(bounds.width)}},
                    {"height", JsonVal{static_cast<double>(bounds.height)}}}};
            };
            if (method == "ui.dump_tree") {
                const auto* value = params.find("depth");
                const auto depth = value ? std::clamp(value->as_int(8), int64_t{0}, int64_t{24}) : 8;
                JsonArray nodes;
                for (const auto& node : tree->dump_tree(root, static_cast<int>(depth))) {
                    if (node.handle == *outline) continue;
                    JsonObject item{{"handle", JsonVal{std::to_string(node.handle)}},
                        {"depth", JsonVal{static_cast<double>(node.depth)}}, {"name", JsonVal{node.name.substr(0, 128)}},
                        {"node_id", JsonVal{node.node_id.substr(0, 128)}}, {"rtti", JsonVal{node.rtti_class}},
                        {"visible", JsonVal{node.visible}}};
                    if (const auto bounds = ui->get_design_bounds(node.handle)) item.emplace_back("bounds", bounds_json(*bounds));
                    nodes.emplace_back(JsonVal{std::move(item)});
                }
                return ok(JsonVal{JsonObject{{"nodes", JsonVal{std::move(nodes)}}}});
            }
            if (method == "ui.hit_test") {
                const auto* x = params.find("x");
                const auto* y = params.find("y");
                if (!x || !y || !x->is_num() || !y->is_num() ||
                    std::abs(x->as_num()) > 1e6 || std::abs(y->as_num()) > 1e6) return fail("Expected design coordinates x and y");
                const auto hit = tree->hit_test_node(static_cast<float>(x->as_num()), static_cast<float>(y->as_num()), root);
                if (!hit) return ok(JsonVal{nullptr});
                return ok(JsonVal{JsonObject{{"handle", JsonVal{std::to_string(hit->handle)}},
                    {"name", JsonVal{hit->name}}, {"node_id", JsonVal{hit->node_id}}, {"rtti", JsonVal{hit->rtti_class}},
                    {"bounds", bounds_json({hit->cx, hit->cy, hit->width, hit->height})}}});
            }
            (void)tree->clear_inspector_highlights("__ark.inspector");
            if (*outline && ui->is_valid(*outline)) (void)ui->remove_node(*outline);
            *outline = 0;
            const auto* id = params.find("node_id");
            const auto* handle = params.find("handle");
            if (!id && !handle) return ok(JsonVal{true});
            ArkNodeHandle selected = id ? tree->get_by_id(id->as_str(), root) : kInvalidNodeHandle;
            if (handle && handle->is_str()) {
                const auto text = handle->as_str();
                const auto parsed = std::from_chars(text.data(), text.data() + text.size(), selected);
                if (parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size()) return fail("Invalid node handle");
            }
            if (!selected || !ui->is_valid(selected) || ui->owner_scene_of(selected) != ui->owner_scene_of(root)) {
                return fail("Node is absent from the active scene");
            }
            const auto bounds = ui->get_design_bounds(selected);
            if (!bounds || bounds->width <= 0 || bounds->height <= 0) return fail("Node has no design bounds");
            *outline = tree->draw_inspector_highlight(root, *bounds);
            if (!*outline) return fail("Could not draw highlight", Router::kErrInternalError);
            return ok(bounds_json(*bounds));
        });
}

DeveloperToolsRegistration::~DeveloperToolsRegistration() {
    ipc_.rpc_router().bind_developer_tools({});
    // Node removal belongs on the GL thread. The UI module owns remaining nodes on teardown.
    if (*outline_ && ui_ && main_thread_.is_main_thread() && ui_->is_valid(*outline_)) {
        (void)ui_->remove_node(*outline_);
    }
}

} // namespace ark::runtime
