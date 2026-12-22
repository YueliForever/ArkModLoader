#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "generated/isolation_deps.generated.hpp"
#include "sandbox_service/online_sync_isolator.hpp"

namespace ark::runtime {
namespace {

class IsolationModule final : public IsolationModuleBase {
public:
    bool on_init(RuntimeContext& ctx) override {
        isolator_ = std::make_unique<OnlineSyncIsolator>(ctx.logger);
        isolator_->set_purge_queue_path(ctx.base_files_dir + "/mod_data/score_purge_queue.dat");
        isolator_->set_local_score_ids_path(ctx.base_files_dir + "/mod_data/local_score_song_ids.dat");
        isolator_->set_st3_backup_dir(ctx.base_files_dir + "/mod_data/st3_backups");
        const bool sigs_ok = isolator_->verify_host_signatures(*ctx.image).all_ok();
        if (ctx.summary) ctx.summary->set_health("iso_sigs", sigs_ok);
        ctx.publish->provide_service(isolator_.get());
        ctx.publish->provide_port<ISandboxIsolationPort>(isolator_.get());
        if (ctx.events) {
            subs_.subscribe<ScenePreInitEvent>(*ctx.events, [this](const ScenePreInitEvent& ev) {
                if (ev.name == "GameScene" && isolator_ && ev.native_scene) {
                    isolator_->begin_gameplay_session_for_scene(ev.native_scene);
                }
            });
            subs_.subscribe<SceneEnterEvent>(*ctx.events, [this](const SceneEnterEvent& ev) {
                if (isolator_ && (ev.scene.name == "SongSelectScene" || ev.scene.name == "MainMenuScene")) {
                    isolator_->clear_pre_run_score_snapshot();
                }
            });
            subs_.subscribe<SandboxChangedEvent>(*ctx.events, [this](const SandboxChangedEvent& ev) {
                if (isolator_) isolator_->set_sandbox_mode(ev.mode);
            }, event_priority::kSandboxModule);
        }
        return true;
    }

    bool install_hooks(RuntimeContext& ctx) override {
        if (!ctx.has_rtti() || !ctx.inline_hooks_available || !deps().hook_facet) return true;
        const bool ok = isolator_->install_chained_hooks(*ctx.image, deps().hook_facet->hook_registry());
        if (ctx.summary) ctx.summary->set_health("iso_inline", ok);
        return ok;
    }

    void on_runtime_ready(RuntimeContext&) override {
        if (auto* rs = deps().runtime_services_registry; rs && isolator_) {
            RuntimeServicesIsolationOps ops{};
            ops.ctx = isolator_.get();
            ops.set_custom_partner_active = [](void* ud, bool active, int32_t native_partner_id) -> bool {
                auto* iso = static_cast<OnlineSyncIsolator*>(ud);
                if (!iso) return false;
                iso->set_custom_partner_active(active, native_partner_id);
                return true;
            };
            ops.set_partner_catalog_active = [](void* ud, bool active) -> bool {
                auto* iso = static_cast<OnlineSyncIsolator*>(ud);
                if (!iso) return false;
                iso->set_partner_catalog_active(active);
                return !active || iso->runtime_status().http_send_guard_hooked;
            };
            rs->register_isolation_ops(ops);
        }
    }

    void shutdown() override {
        if (auto* rs = deps().runtime_services_registry; rs && isolator_) {
            rs->withdraw(isolator_.get());
        }
        subs_.clear();
        if (isolator_) isolator_->uninstall_inline_hooks();
    }

    std::vector<std::string> provided_capabilities() const override {
        if (!isolator_) return {};
        std::vector<std::string> out;
        const auto ist = isolator_->runtime_status();
        if (ist.result_builders_hooked == 5) out.emplace_back("not_saved_builders");
        if (ist.cloud_scores_hooked && ist.cloud_clears_hooked && ist.normal_submit_hooked) {
            out.emplace_back("cloud_sync_filter");
        }
        if (ist.sqlite_ready) out.emplace_back("custom_sqlite_purge");
        if (ist.native_isolated_scores_hooked) out.emplace_back("native_isolated_scores");
        return out;
    }

private:
    EventSubscriptionScope subs_;
    std::unique_ptr<OnlineSyncIsolator> isolator_;
};

} // namespace

std::unique_ptr<IRuntimeModule> create_isolation_module() {
    return std::make_unique<IsolationModule>();
}

} // namespace ark::runtime
