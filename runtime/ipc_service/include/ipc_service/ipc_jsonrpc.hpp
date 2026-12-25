#pragma once

#include "ark/core/activation.hpp"

#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "ark/core/json.hpp"

namespace ark::runtime {

class IpcBridgeService;
class IScriptDebugPort;
struct IpcInboundMessage;

/**
 * JSON-RPC 2.0 Protocol v1 Router & Lua DAP / REPL Dispatcher.
 *
 * Protocol invariants:
 *  - Coexists transparently with legacy raw JSON lines (`{"cmd":"..."}`): messages
 *    without a `"jsonrpc"` field pass straight through to `ark.ipc.on_message`.
 *  - Strictly runs on the Main/GL thread via `IpcBridgeService::deliver_inbound`.
 *  - Supports protocol version negotiation (`ark.handshake`), diagnostics (`ark.ping`,
 *    `ark.metrics`), sandboxed Lua REPL (`ark.eval`), Lua DAP (`dap.*`), and
 *    mod-scoped custom JSON-RPC methods (`ark.ipc.register_rpc`).
 */
class IpcJsonRpcRouter {
    core::ResourceDomain ownership_;
    bool track_owner(std::string_view owner) {
        return ownership_.track(owner, [this](std::string_view id) { clear_custom_methods_for_mod(id); }, 950);
    }

public:
    static constexpr std::string_view kProtocolVersion = "1.0";

    /* Standard JSON-RPC 2.0 & ArkModLoader protocol error codes */
    static constexpr int kErrParseError = -32700;
    static constexpr int kErrInvalidRequest = -32600;
    static constexpr int kErrMethodNotFound = -32601;
    static constexpr int kErrInvalidParams = -32602;
    static constexpr int kErrInternalError = -32603;
    static constexpr int kErrUnsupportedVersion = -32001;
    static constexpr int kErrScriptHostUnavailable = -32002;
    static constexpr int kErrEvalFailed = -32003;
    static constexpr int kErrUnauthorized = -32004;
    static constexpr int kErrForbidden = -32005;

    struct RpcCallResult {
        bool ok = true;
        core::json::JsonVal result{nullptr};
        int error_code = 0;
        std::string error_message;
    };

    using CustomRpcHandler = std::function<RpcCallResult(uint64_t client_id, const core::json::JsonVal& params)>;
    using DeveloperRpcHandler = std::function<RpcCallResult(std::string_view method,
        std::string_view mod_id, const core::json::JsonVal& params)>;

    IpcJsonRpcRouter() = default;
    ~IpcJsonRpcRouter();

    IpcJsonRpcRouter(const IpcJsonRpcRouter&) = delete;
    IpcJsonRpcRouter& operator=(const IpcJsonRpcRouter&) = delete;

    void bind_script_host(IScriptDebugPort* host, IpcBridgeService* bridge);
    void bind_developer_tools(DeveloperRpcHandler handler);

    /* Per-session pairing token, developer-mode gate & paired mod-scope isolation */
    void set_session_token(std::string token);
    [[nodiscard]] std::string session_token() const;
    void set_developer_mode(bool enabled);
    [[nodiscard]] bool is_developer_mode() const;
    void set_allowed_dev_mod_scopes(std::vector<std::string> mod_ids);
    void authorize_dev_mod_scope(std::string mod_id);
    [[nodiscard]] std::vector<std::string> allowed_dev_mod_scopes() const;
    void revoke_client_session(uint64_t client_id);
    void clear_client_sessions();
    [[nodiscard]] bool is_client_authenticated(uint64_t client_id) const;
    [[nodiscard]] bool client_authorized_for_mod(uint64_t client_id, std::string_view mod_id) const;
    [[nodiscard]] size_t authenticated_client_count() const;
    [[nodiscard]] std::vector<uint64_t> authenticated_client_ids() const;
    [[nodiscard]] std::vector<uint64_t> clients_authorized_for_dap_mod(std::string_view mod_id) const;

    bool register_custom_method(std::string mod_id, std::string method, CustomRpcHandler handler,
                                std::string* out_error = nullptr);
    bool unregister_custom_method(std::string_view method, std::string_view requester_mod_id = {});
    void clear_custom_methods_for_mod(std::string_view mod_id);

    /* Returns true if the message was a JSON-RPC 2.0 frame and was handled (or errored). */
    bool try_handle_message(const IpcInboundMessage& msg, IpcBridgeService& bridge);

    /* Builds a serialized JSON-RPC 2.0 notification line. */
    [[nodiscard]] static std::string build_notification(std::string_view method,
                                                        core::json::JsonVal params);

    /* Directly evaluate a JSON-RPC 2.0 request string (for unit tests / tooling). */
    [[nodiscard]] std::string process_request_json(uint64_t client_id,
                                                   std::string_view payload,
                                                   const IpcBridgeService* bridge = nullptr);

private:
    struct CustomEntry {
        std::string owner_mod_id;
        CustomRpcHandler handler;
        core::OwnerToken activation = core::current_owner();
    };

    struct ClientSession {
        std::string client_name;
        std::unordered_set<std::string> mod_scopes;
    };

    RpcCallResult dispatch_builtin(uint64_t client_id,
                                   std::string_view method,
                                   const core::json::JsonVal& params,
                                   const IpcBridgeService* bridge);

    mutable std::mutex mutex_;
    IScriptDebugPort* script_host_ = nullptr;
    IpcBridgeService* bridge_ = nullptr;
    std::string session_token_;
    bool developer_mode_enabled_ = false;
    std::unordered_set<std::string> allowed_dev_mod_scopes_;
    std::unordered_map<uint64_t, ClientSession> authenticated_clients_;
    std::unordered_map<std::string, CustomEntry> custom_methods_;
    DeveloperRpcHandler developer_tools_;
};

} // namespace ark::runtime
