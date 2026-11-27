#include <memory>
#include <string_view>
#include <vector>

#include "generated/ipc_deps.generated.hpp"
#include "ipc_service/ipc_bridge_service.hpp"

namespace ark::runtime {
namespace {

class IpcModule final : public IpcModuleBase {
public:
    bool on_init(RuntimeContext& ctx) override {
        ipc_service_ = std::make_unique<IpcBridgeService>(ctx.logger, ctx.main_thread);
        if (!ctx.base_files_dir.empty()) {
            std::string tok_path = ctx.base_files_dir;
            if (!tok_path.empty() && tok_path.back() != '/' && tok_path.back() != '\\') {
                tok_path.push_back('/');
            }
            tok_path.append("ipc_pairing_token.txt");
            ipc_service_->set_token_file_path(std::move(tok_path));
        }
        ctx.publish->provide_service(ipc_service_.get());
        if (ctx.events) {
            subs_.subscribe<ModUnloadEvent>(*ctx.events, [this](const ModUnloadEvent& ev) {
                if (ipc_service_) ipc_service_->unregister_mod(ev.mod_id);
            }, ctx.mod_unload_priority());
        }
        return true;
    }

    void on_runtime_ready(RuntimeContext&) override {
        if (ipc_service_) {
            ipc_service_->bind_script_host(deps().script_debug);
        }
    }

    void shutdown() override {
        subs_.clear();
        if (ipc_service_) {
            ipc_service_->bind_script_host(nullptr);
            (void)ipc_service_->stop_server();
        }
    }

private:
    EventSubscriptionScope subs_;
    std::unique_ptr<IpcBridgeService> ipc_service_;
};

} // namespace

std::unique_ptr<IRuntimeModule> create_ipc_module() {
    return std::make_unique<IpcModule>();
}

} // namespace ark::runtime
