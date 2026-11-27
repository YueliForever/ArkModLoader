#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

#include "ipc_service/ipc_jsonrpc.hpp"

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    if (!data || size > 131072u) return 0;
    const std::string_view input(reinterpret_cast<const char*>(data), size);

    ark::runtime::IpcJsonRpcRouter router;
    router.set_session_token("ark-fuzz-pairing-token-0123456789abcdef");
    router.set_developer_mode(true);
    router.authorize_dev_mod_scope("demo.fuzz");
    (void)router.register_custom_method(
        "demo.fuzz",
        "demo.echo",
        [](uint64_t, const ark::core::json::JsonVal& params) {
            ark::runtime::IpcJsonRpcRouter::RpcCallResult r;
            r.ok = true;
            r.result = params;
            return r;
        });

    // Exercise both unauthenticated (client 1) and pre-authenticated dev-scoped (client 2) paths.
    (void)router.process_request_json(1u, input);
    (void)router.process_request_json(
        2u,
        R"({"jsonrpc":"2.0","id":0,"method":"ark.handshake","params":{"protocol_version":"1.0","token":"ark-fuzz-pairing-token-0123456789abcdef","mod_scope":"demo.fuzz"}})");
    (void)router.process_request_json(2u, input);
    return 0;
}
