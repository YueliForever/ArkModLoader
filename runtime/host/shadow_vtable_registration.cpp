#include "host/host_registrations.hpp"

#include <algorithm>
#include "ark/core/loader.hpp"
#include "ark/core/binding_profile.hpp"
#include "generated/reflection_descriptors.generated.hpp"
#include "host/main_thread_dispatcher.hpp"
#include "sandbox_service/isolation_port.hpp"
#include "ui_service/ui_bridge_port.hpp"
#include "ui_service/ui_tree_port.hpp"

namespace ark::runtime {

ShadowVTableRegistration::ShadowVTableRegistration(
    core::ArkLoader& loader, core::IBinaryImage& image, MainThreadDispatcher& main_thread,
    IUiTreePort* tree, IUiBridgePort* bridge, ISandboxIsolationPort* isolation)
    : loader_(loader), image_(image), main_thread_(main_thread), tree_(tree), bridge_(bridge), isolation_(isolation) {}

ShadowVTableRegistration::~ShadowVTableRegistration() {
    if (tree_ || bridge_ || isolation_) detach();
}

void ShadowVTableRegistration::detach() {
    tree_ = nullptr;
    bridge_ = nullptr;
    isolation_ = nullptr;
}

bool ShadowVTableRegistration::can_modify_virtual_calls() const {
    if (!main_thread_.is_main_thread() || loader_.is_safe_mode() ||
        loader_.sandbox_mode() != ARK_SANDBOX_OFFLINE) return false;
    const auto* isolation = isolation_;
    if (!isolation) return false;
    const auto status = isolation->runtime_status();
    return status.sandbox_mode == ARK_SANDBOX_OFFLINE && isolation->result_isolation_ready(status);
}

uint64_t ShadowVTableRegistration::register_hook(const ArkModContext* ctx, uint64_t node, const char* class_name,
                                           const char* slot_name, int32_t priority, ArkVCallCallback callback,
                                           void* user_data, bool whole_class, ArkVCallAroundCallback around) {
    if (!class_name || !slot_name || (!callback && !around) || !can_modify_virtual_calls()) return 0;
    const auto record = loader_.contexts().borrow(ctx);
    if (!record || !record->owner->permits(ARK_CAP_NATIVE_HOOK)) return 0;
    const auto& owner = record->owner;
    const auto profile = image_.binding_profile();
    auto* ui = tree_;
    auto* bridge = bridge_;
    if (!profile || !ui || !bridge || !image_.supports_native_game_abi()) return 0;

    namespace metadata = bindings::reflection;
    const auto cls = std::find_if(metadata::kClasses.begin(), metadata::kClasses.end(),
                                  [&](const auto& entry) { return entry.name == class_name ||
                                                                 entry.rtti == class_name; });
    if (cls == metadata::kClasses.end()) return 0;
    const auto member = std::find_if(cls->slots.begin(), cls->slots.end(),
                                     [&](const auto& entry) { return entry.name == slot_name; });
    if (member == cls->slots.end()) return 0;
    auto* raw = bridge->raw_node_of(node);
    const auto* resolved = loader_.resolver().find_class(cls->rtti);
    if (!raw || !resolved || ui->identify_rtti_class(raw) != cls->rtti) return 0;
    const auto length = profile->class_vtable_lengths.find(std::string(cls->rtti));
    const auto slot = profile->vtable_slots.find(std::string(member->profile_key));
    if (length == profile->class_vtable_lengths.end() || slot == profile->vtable_slots.end() ||
        length->second != resolved->vfunc_count() || slot->second >= length->second) return 0;

    const auto sig = member->vcall_signature;
    if (!ui->track_node_lifetime(raw)) return 0;
    auto& shadow = loader_.hook_registry().shadow_vtables();
    auto handler = [this, owner, callback, user_data](ArkVCallFrame& frame) {
        core::OwnerScope scope(owner);
        if (!scope.entered() || !owner->permits(ARK_CAP_NATIVE_HOOK) || !can_modify_virtual_calls() ||
            (isolation_->has_result_session() && !isolation_->protect_write(nullptr, 0, "shadow_vtable")))
            return ARK_EVENT_PROPAGATE;
        return callback(&frame, user_data);
    };
    const core::ShadowVTableManager::Target target{
        reinterpret_cast<void**>(resolved->vtable_vaddr), length->second, true, resolved->vtable_prefix_slots};
    uint64_t handle;
    if (around) {
        auto wrapper = [this, owner, around, user_data](ArkVCallFrame& frame, ArkVCallProceedFn proceed, void* context) {
            {
                core::OwnerScope scope(owner);
                if (scope.entered() && owner->permits(ARK_CAP_NATIVE_HOOK) && can_modify_virtual_calls() &&
                    (!isolation_->has_result_session() || isolation_->protect_write(nullptr, 0, "shadow_vtable"))) {
                    around(&frame, proceed, context, user_data);
                    return;
                }
            }
            proceed(&frame, context);
        };
        handle = whole_class
            ? shadow.hook_class_vslot_around(owner->resource_key, target, slot->second, sig, priority, std::move(wrapper))
            : shadow.hook_instance_vslot_around(owner->resource_key, raw, slot->second, sig, priority, std::move(wrapper));
    } else {
        handle = whole_class
            ? shadow.hook_class_vslot(owner->resource_key, target, slot->second, sig, priority, std::move(handler))
            : shadow.hook_instance_vslot(owner->resource_key, raw, slot->second, sig, priority, std::move(handler));
    }
    if (handle) {
        if (!loader_.track_native_hooks(owner)) {
            (void)shadow.unhook(handle, owner->resource_key);
            return 0;
        }
        if (whole_class) ui->track_existing_class_nodes();
        isolation_->mark_session_modified("shadow_vtable");
    }
    return handle;
}

} // namespace ark::runtime
