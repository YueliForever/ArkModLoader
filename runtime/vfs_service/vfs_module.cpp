#include <algorithm>
#include <cstring>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "ark/core/vfs.hpp"
#include "generated/vfs_deps.generated.hpp"
#include "host/scene_events.hpp"
#include "host/vfs_cache_port.hpp"
#include "vfs_service/vfs_hook_service.hpp"

namespace ark::runtime {
namespace {

class VfsModule final : public VfsModuleBase, public IVfsCachePort {
public:
    bool on_init(RuntimeContext& ctx) override {
        if (deps().vfs_facet) {
            ctx.publish->provide_service(&deps().vfs_facet->vfs());
            if (const auto* lister =
                    ctx.platform_adapters.get<core::VfsApkAssetLister>(kApkAssetListerAdapterKey)) {
                deps().vfs_facet->vfs().set_apk_asset_lister(*lister);
                lister_owner_ = &deps().vfs_facet->vfs();
            }
        }
        if (deps().rtti_facet && deps().hook_facet && deps().vfs_facet) {
            vfs_hooks_ = std::make_unique<VfsHookService>(
                *ctx.image, deps().rtti_facet->rtti_resolver(), deps().hook_facet->hook_registry(),
                deps().vfs_facet->vfs(), ctx.logger);
        }
        ctx.publish->provide_service(vfs_hooks_.get());
        ctx.publish->provide_port<IVfsPort>(vfs_hooks_.get());
        ctx.publish->provide_port<IVfsCachePort>(this);
        if (ctx.events) {
            subs_.subscribe<SceneEnterEvent>(*ctx.events, [this](const SceneEnterEvent& ev) {
                if (ev.scene.is_main_scene() && deps().vfs_facet) {
                    deps().vfs_facet->vfs().set_active_scene(ev.scene.name);
                }
            });
        }
        return true;
    }

    void purge_cache() override {
        if (vfs_hooks_) vfs_hooks_->purge_game_path_cache();
    }

    bool install_hooks(RuntimeContext& ctx) override {
        if (!vfs_hooks_ || !ctx.has_rtti()) return true;
        vfs_ok_ = vfs_hooks_->install();
        if (ctx.summary) ctx.summary->set_health("vfs", vfs_ok_);
        return vfs_ok_;
    }

    void on_runtime_ready(RuntimeContext&) override {
        if (auto* rs = deps().runtime_services_registry) {
            RuntimeServicesVfsOps ops{};
            ops.ctx = this;
            ops.purge_game_path_cache = [](void* ud) {
                if (auto* self = static_cast<VfsModule*>(ud)) {
                    self->purge_cache();
                }
            };
            ops.read_original_string = [](void* ud, const char* asset_path,
                                          char* out_buf, size_t out_cap, size_t* out_len) -> bool {
                auto* self = static_cast<VfsModule*>(ud);
                if (!self || !self->vfs_hooks_ || !asset_path || !asset_path[0]) return false;
                auto content = self->vfs_hooks_->read_original_string(nullptr, asset_path);
                if (!content) return false;
                if (out_len) *out_len = content->size();
                if (out_buf && out_cap > 0) {
                    const size_t n = std::min(content->size(), out_cap - 1);
                    if (n > 0) std::memcpy(out_buf, content->data(), n);
                    out_buf[n] = '\0';
                }
                return true;
            };
            rs->register_vfs_ops(ops);
        }
    }

    void on_gl_ready(RuntimeContext&) override {
        if (vfs_hooks_) vfs_hooks_->purge_game_path_cache();
    }

    void shutdown() override {
        if (auto* rs = deps().runtime_services_registry) rs->withdraw(this);
        subs_.clear();
        if (vfs_hooks_) vfs_hooks_->uninstall();
        if (lister_owner_) {
            lister_owner_->set_apk_asset_lister({});
            lister_owner_ = nullptr;
        }
    }

    std::vector<std::string> provided_capabilities() const override {
        return vfs_ok_ ? std::vector<std::string>{"vfs"} : std::vector<std::string>{};
    }

private:
    EventSubscriptionScope subs_;
    core::VirtualFileSystem* lister_owner_ = nullptr;
    std::unique_ptr<VfsHookService> vfs_hooks_;
    bool vfs_ok_ = false;
};

} // namespace

std::unique_ptr<IRuntimeModule> create_vfs_module() {
    return std::make_unique<VfsModule>();
}

} // namespace ark::runtime
