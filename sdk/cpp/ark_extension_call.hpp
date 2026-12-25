#pragma once

#include "ark_sdk.hpp"

#include <functional>
#include <string>
#include <utility>

namespace ark::sdk::detail {

// An imported C table carries no callee context. Execute work on the
// provider's registered synchronous handler, keeping the caller's identity
// on the host. A remote call cannot supply a closure or a pointer to run.
class ExtensionCall {
public:
    ExtensionCall() = default;
    ExtensionCall(const ExtensionCall&) = delete;
    ExtensionCall& operator=(const ExtensionCall&) = delete;

    // Bind once at plugin initialization. The host revokes the handler with ctx.
    bool bind(const ark::sdk::HostClient& client, const char* channel) {
        if (!client.bound() || !channel || !*channel || ctx_) return false;
        const auto* api = ark::sdk::import_api<ArkDispatchAPI>(client.host());
        if (!api) return true; // Older hosts predate activation scopes.
        if (!api->register_handler || !api->call) return false;
        std::string ch(channel);
        const uint64_t handle = api->register_handler(
            client.ctx(), ch.c_str(), 0,
            [](const char*, size_t, ArkDispatchReply, void*, void* target) {
                if (!pending_ || pending_->target != target) return ARK_DISPATCH_INVALID_ARGUMENT;
                auto* operation = std::exchange(pending_, nullptr);
                operation->result = operation->work();
                return ARK_DISPATCH_OK;
            }, this);
        if (handle == 0) return false;
        api_ = api;
        ctx_ = client.ctx();
        channel_ = std::move(ch);
        return true;
    }

    bool run(std::function<bool()> work) const {
        if (!api_) return work();
        if (pending_) return false;
        Operation operation{this, std::move(work)};
        struct ClearPending {
            ~ClearPending() { pending_ = nullptr; }
        } clear;
        pending_ = &operation;
        const auto status = api_->call(ctx_, channel_.c_str(), 0, "null", 4, nullptr, nullptr);
        return status == ARK_DISPATCH_OK && operation.result;
    }

private:
    struct Operation {
        const ExtensionCall* target;
        std::function<bool()> work;
        bool result = false;
    };
    static inline thread_local Operation* pending_ = nullptr;
    const ArkDispatchAPI* api_ = nullptr;
    const ArkModContext* ctx_ = nullptr;
    std::string channel_;
};

} // namespace ark::sdk::detail
