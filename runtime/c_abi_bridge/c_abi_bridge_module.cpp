#include <algorithm>
#include <cstring>
#include <memory>
#include <string_view>

#include "ark/core/activation.hpp"
#include "c_abi_bridge/runtime_services_facade.hpp"
#include "cocos312/game_string.hpp"
#include "generated/c_abi_bridge_deps.generated.hpp"
#include "host/generated/ark_runtime_services_api.generated.hpp"
#include "host/generated/ark_core_events.generated.hpp"

namespace ark::runtime {
namespace {

void copy_cstr_out(char* dst, size_t cap, std::string_view src) noexcept {
    if (!dst || cap == 0) return;
    const size_t n = std::min(src.size(), cap - 1);
    if (n > 0) std::memcpy(dst, src.data(), n);
    dst[n] = '\0';
}

bool storage_bucket_permitted(const char* bucket_id) noexcept {
    if (!bucket_id || !bucket_id[0]) return false;
    if (core::is_trusted_host_or_first_party()) return true;
    // First-party native extensions executing inside a Lua binding (e.g., ark.modes, ark.story)
    // legitimately persist to their own extension-managed buckets on behalf of Lua callers.
    if (const auto& exec = core::native_lua_executor();
        exec && exec->active() && exec->authority == core::Authority::FirstParty) {
        return true;
    }
    const auto& owner = core::current_owner();
    return owner && owner->active() && owner->mod_id == bucket_id;
}

bool descriptor_owner_permitted(const char* owner_mod_id, bool allow_internal) noexcept {
    if (allow_internal && !core::is_trusted_host_or_first_party()) return false;
    if (core::is_trusted_host_or_first_party()) return true;
    const auto& owner = core::current_owner();
    return owner && owner->active() && owner_mod_id && owner->mod_id == owner_mod_id;
}

bool abi_storage_get_string(const char* bucket_id, const char* key,
                            char* out_buf, size_t out_cap, size_t* out_len) {
    if (!storage_bucket_permitted(bucket_id)) return false;
    auto* f = core::ServiceInstanceSlot<RuntimeServicesFacade>::get();
    const auto ops = f ? f->storage_ops() : RuntimeServicesStorageOps{};
    return ops.get_string && ops.get_string(ops.ctx, bucket_id, key, out_buf, out_cap, out_len);
}
bool abi_storage_set_string(const char* bucket_id, const char* key, const char* value) {
    if (!storage_bucket_permitted(bucket_id)) return false;
    auto* f = core::ServiceInstanceSlot<RuntimeServicesFacade>::get();
    const auto ops = f ? f->storage_ops() : RuntimeServicesStorageOps{};
    return ops.set_string && ops.set_string(ops.ctx, bucket_id, key, value);
}
bool abi_storage_remove_key(const char* bucket_id, const char* key) {
    if (!storage_bucket_permitted(bucket_id)) return false;
    auto* f = core::ServiceInstanceSlot<RuntimeServicesFacade>::get();
    const auto ops = f ? f->storage_ops() : RuntimeServicesStorageOps{};
    return ops.remove_key && ops.remove_key(ops.ctx, bucket_id, key);
}
bool abi_storage_save(const char* bucket_id) {
    if (!storage_bucket_permitted(bucket_id)) return false;
    auto* f = core::ServiceInstanceSlot<RuntimeServicesFacade>::get();
    const auto ops = f ? f->storage_ops() : RuntimeServicesStorageOps{};
    return ops.save && ops.save(ops.ctx, bucket_id);
}
size_t abi_storage_list_entries(const char* bucket_id, ArkKvEntryVisitor visitor, void* ud) {
    if (!storage_bucket_permitted(bucket_id)) return 0u;
    auto* f = core::ServiceInstanceSlot<RuntimeServicesFacade>::get();
    const auto ops = f ? f->storage_ops() : RuntimeServicesStorageOps{};
    return ops.list_entries ? ops.list_entries(ops.ctx, bucket_id, visitor, ud) : 0u;
}
bool abi_storage_get_bool(const char* bucket_id, const char* key, bool* out_val) {
    if (!storage_bucket_permitted(bucket_id)) return false;
    auto* f = core::ServiceInstanceSlot<RuntimeServicesFacade>::get();
    const auto ops = f ? f->storage_ops() : RuntimeServicesStorageOps{};
    return ops.get_bool && ops.get_bool(ops.ctx, bucket_id, key, out_val);
}
bool abi_storage_set_bool(const char* bucket_id, const char* key, bool val) {
    if (!storage_bucket_permitted(bucket_id)) return false;
    auto* f = core::ServiceInstanceSlot<RuntimeServicesFacade>::get();
    const auto ops = f ? f->storage_ops() : RuntimeServicesStorageOps{};
    return ops.set_bool && ops.set_bool(ops.ctx, bucket_id, key, val);
}

bool abi_registry_register_descriptor(const char* owner_mod_id, const char* kind, const char* id,
                                      const ArkRegistryDescriptorSpec* spec, bool allow_internal,
                                      char* out_err, size_t out_err_cap) {
    if (!descriptor_owner_permitted(owner_mod_id, allow_internal)) {
        copy_cstr_out(out_err, out_err_cap, "Forbidden registry descriptor owner or internal namespace");
        return false;
    }
    auto* f = core::ServiceInstanceSlot<RuntimeServicesFacade>::get();
    const auto ops = f ? f->registry_ops() : RuntimeServicesRegistryOps{};
    if (!ops.register_descriptor) {
        copy_cstr_out(out_err, out_err_cap, "RegistryService unavailable");
        return false;
    }
    return ops.register_descriptor(
        ops.ctx, owner_mod_id, kind, id, spec, allow_internal, out_err, out_err_cap);
}
bool abi_registry_unregister_descriptor(const char* kind, const char* id, const char* owner_mod_id) {
    if (!descriptor_owner_permitted(owner_mod_id, false)) return false;
    auto* f = core::ServiceInstanceSlot<RuntimeServicesFacade>::get();
    const auto ops = f ? f->registry_ops() : RuntimeServicesRegistryOps{};
    return ops.unregister_descriptor && ops.unregister_descriptor(ops.ctx, kind, id, owner_mod_id);
}
bool abi_registry_add_host_capabilities(const char* const* caps, size_t count) {
    if (!core::is_trusted_host_or_first_party()) return false;
    auto* f = core::ServiceInstanceSlot<RuntimeServicesFacade>::get();
    const auto ops = f ? f->registry_ops() : RuntimeServicesRegistryOps{};
    return ops.add_host_capabilities && ops.add_host_capabilities(ops.ctx, caps, count);
}
bool abi_registry_has_capability(const char* capability) {
    auto* f = core::ServiceInstanceSlot<RuntimeServicesFacade>::get();
    return f && f->registry_ops().has_capability &&
           f->registry_ops().has_capability(f->registry_ops().ctx, capability);
}
bool abi_registry_is_module_active(const char* module_id) {
    auto* f = core::ServiceInstanceSlot<RuntimeServicesFacade>::get();
    return f && f->registry_ops().is_module_active &&
           f->registry_ops().is_module_active(f->registry_ops().ctx, module_id);
}
double abi_registry_get_binding_coverage(size_t* out_satisfied, size_t* out_total) {
    auto* f = core::ServiceInstanceSlot<RuntimeServicesFacade>::get();
    if (!f || !f->registry_ops().get_binding_coverage) {
        if (out_satisfied) *out_satisfied = 0;
        if (out_total) *out_total = 0;
        return 0.0;
    }
    return f->registry_ops().get_binding_coverage(f->registry_ops().ctx, out_satisfied, out_total);
}
size_t abi_registry_list_capabilities(bool degraded_only, ArkCapabilityVisitor visitor, void* ud) {
    auto* f = core::ServiceInstanceSlot<RuntimeServicesFacade>::get();
    return (f && f->registry_ops().list_capabilities)
               ? f->registry_ops().list_capabilities(f->registry_ops().ctx, degraded_only, visitor, ud)
               : 0u;
}

bool abi_hooks_set_default_fallback(const char* point_id, ArkVoidCallback fallback_fn, void* ud) {
    auto* f = core::ServiceInstanceSlot<RuntimeServicesFacade>::get();
    return f && f->hooks_ops().set_default_fallback &&
           f->hooks_ops().set_default_fallback(f->hooks_ops().ctx, point_id, fallback_fn, ud);
}
size_t abi_hooks_dispatch_observers(const char* point_id, const char* type_tag, const void* payload_data) {
    auto* f = core::ServiceInstanceSlot<RuntimeServicesFacade>::get();
    return (f && f->hooks_ops().dispatch_observers)
               ? f->hooks_ops().dispatch_observers(f->hooks_ops().ctx, point_id, type_tag, payload_data)
               : 0u;
}
size_t abi_hooks_run_modifiers(const char* point_id, const char* type_tag, void* payload_data) {
    auto* f = core::ServiceInstanceSlot<RuntimeServicesFacade>::get();
    return (f && f->hooks_ops().run_modifiers)
               ? f->hooks_ops().run_modifiers(f->hooks_ops().ctx, point_id, type_tag, payload_data)
               : 0u;
}
bool abi_hooks_invoke_replacement(const char* point_id, const char* type_tag, void* payload_data) {
    auto* f = core::ServiceInstanceSlot<RuntimeServicesFacade>::get();
    return f && f->hooks_ops().invoke_replacement &&
           f->hooks_ops().invoke_replacement(f->hooks_ops().ctx, point_id, type_tag, payload_data);
}

bool abi_settings_register_category(const char* id, const char* title, int32_t order) {
    auto* f = core::ServiceInstanceSlot<RuntimeServicesFacade>::get();
    return f && f->settings_ops().register_category &&
           f->settings_ops().register_category(f->settings_ops().ctx, id, title, order);
}
bool abi_settings_register_toggle(const char* callback_owner_id, const char* item_owner_mod_id,
                                  const char* item_id, const char* category,
                                  const char* title, const char* description,
                                  int32_t default_option,
                                  ArkSettingOptionChangedFn on_changed, void* ud) {
    auto* f = core::ServiceInstanceSlot<RuntimeServicesFacade>::get();
    return f && f->settings_ops().register_toggle &&
           f->settings_ops().register_toggle(f->settings_ops().ctx, callback_owner_id, item_owner_mod_id,
                                             item_id, category, title, description,
                                             default_option, on_changed, ud);
}
bool abi_settings_unregister_item(const char* item_id) {
    auto* f = core::ServiceInstanceSlot<RuntimeServicesFacade>::get();
    return f && f->settings_ops().unregister_item &&
           f->settings_ops().unregister_item(f->settings_ops().ctx, item_id);
}
void abi_settings_unregister_callback_owner(const char* callback_owner_id) {
    auto* f = core::ServiceInstanceSlot<RuntimeServicesFacade>::get();
    if (f && f->settings_ops().unregister_callback_owner) {
        f->settings_ops().unregister_callback_owner(f->settings_ops().ctx, callback_owner_id);
    }
}
bool abi_settings_register_slider(const char* callback_owner_id, const char* item_owner_mod_id,
                                  const char* item_id, const char* category, const char* title,
                                  const char* description, float min_val, float max_val, float default_val,
                                  const char* submenu_id, ArkSettingFloatChangedFn on_changed, void* ud) {
    auto* f = core::ServiceInstanceSlot<RuntimeServicesFacade>::get();
    return f && f->settings_ops().register_slider &&
           f->settings_ops().register_slider(f->settings_ops().ctx, callback_owner_id, item_owner_mod_id,
                                             item_id, category, title, description,
                                             min_val, max_val, default_val, submenu_id, on_changed, ud);
}
bool abi_settings_register_action(const char* callback_owner_id, const char* item_owner_mod_id,
                                  const char* item_id, const char* category, const char* title,
                                  const char* description, const char* button_label, const char* submenu_id,
                                  ArkVoidCallback on_action, void* ud) {
    auto* f = core::ServiceInstanceSlot<RuntimeServicesFacade>::get();
    return f && f->settings_ops().register_action &&
           f->settings_ops().register_action(f->settings_ops().ctx, callback_owner_id, item_owner_mod_id,
                                             item_id, category, title, description,
                                             button_label, submenu_id, on_action, ud);
}
bool abi_settings_register_text(const char* callback_owner_id, const char* item_owner_mod_id,
                                const char* item_id, const char* category, const char* title,
                                const char* description, const char* default_text, const char* hint,
                                bool editable, const char* submenu_id,
                                ArkSettingTextChangedFn on_changed, void* ud) {
    auto* f = core::ServiceInstanceSlot<RuntimeServicesFacade>::get();
    return f && f->settings_ops().register_text &&
           f->settings_ops().register_text(f->settings_ops().ctx, callback_owner_id, item_owner_mod_id,
                                           item_id, category, title, description, default_text,
                                           hint, editable, submenu_id, on_changed, ud);
}
bool abi_settings_register_submenu(const char* callback_owner_id, const char* item_owner_mod_id,
                                   const char* item_id, const char* category, const char* title,
                                   const char* description, const char* target_submenu_id,
                                   const char* button_label, const char* parent_submenu_id,
                                   ArkVoidCallback on_open, void* ud) {
    auto* f = core::ServiceInstanceSlot<RuntimeServicesFacade>::get();
    return f && f->settings_ops().register_submenu &&
           f->settings_ops().register_submenu(f->settings_ops().ctx, callback_owner_id, item_owner_mod_id,
                                              item_id, category, title, description, target_submenu_id,
                                              button_label, parent_submenu_id, on_open, ud);
}
bool abi_settings_mod_register_category(const char* mod_id, const char* id,
                                        const char* title, int32_t order) {
    auto* f = core::ServiceInstanceSlot<RuntimeServicesFacade>::get();
    return f && f->settings_ops().mod_register_category &&
           f->settings_ops().mod_register_category(f->settings_ops().ctx, mod_id, id, title, order);
}
bool abi_settings_mod_register_toggle(const char* mod_id, const char* item_id, const char* category,
                                      const char* title, const char* description,
                                      const char* const* options, size_t option_count, int32_t default_option,
                                      const char* submenu_id, ArkSettingOptionChangedFn on_changed, void* ud) {
    auto* f = core::ServiceInstanceSlot<RuntimeServicesFacade>::get();
    return f && f->settings_ops().mod_register_toggle &&
           f->settings_ops().mod_register_toggle(f->settings_ops().ctx, mod_id, item_id, category, title,
                                                 description, options, option_count, default_option,
                                                 submenu_id, on_changed, ud);
}
bool abi_settings_mod_register_slider(const char* mod_id, const char* item_id, const char* category,
                                      const char* title, const char* description,
                                      float min_val, float max_val, float default_val, const char* submenu_id,
                                      ArkSettingFloatChangedFn on_changed, void* ud) {
    auto* f = core::ServiceInstanceSlot<RuntimeServicesFacade>::get();
    return f && f->settings_ops().mod_register_slider &&
           f->settings_ops().mod_register_slider(f->settings_ops().ctx, mod_id, item_id, category, title,
                                                 description, min_val, max_val, default_val,
                                                 submenu_id, on_changed, ud);
}
bool abi_settings_mod_register_action(const char* mod_id, const char* item_id, const char* category,
                                      const char* title, const char* description,
                                      const char* button_label, const char* submenu_id,
                                      ArkVoidCallback on_action, void* ud) {
    auto* f = core::ServiceInstanceSlot<RuntimeServicesFacade>::get();
    return f && f->settings_ops().mod_register_action &&
           f->settings_ops().mod_register_action(f->settings_ops().ctx, mod_id, item_id, category, title,
                                                 description, button_label, submenu_id, on_action, ud);
}
bool abi_settings_mod_register_text(const char* mod_id, const char* item_id, const char* category,
                                    const char* title, const char* description,
                                    const char* default_text, const char* hint, bool editable,
                                    const char* submenu_id, ArkSettingTextChangedFn on_changed, void* ud) {
    auto* f = core::ServiceInstanceSlot<RuntimeServicesFacade>::get();
    return f && f->settings_ops().mod_register_text &&
           f->settings_ops().mod_register_text(f->settings_ops().ctx, mod_id, item_id, category, title,
                                               description, default_text, hint, editable,
                                               submenu_id, on_changed, ud);
}
bool abi_settings_mod_register_submenu(const char* mod_id, const char* item_id, const char* category,
                                       const char* title, const char* description,
                                       const char* target_submenu_id, const char* button_label,
                                       const char* parent_submenu_id, ArkVoidCallback on_open, void* ud) {
    auto* f = core::ServiceInstanceSlot<RuntimeServicesFacade>::get();
    return f && f->settings_ops().mod_register_submenu &&
           f->settings_ops().mod_register_submenu(f->settings_ops().ctx, mod_id, item_id, category, title,
                                                  description, target_submenu_id, button_label,
                                                  parent_submenu_id, on_open, ud);
}
bool abi_settings_mod_remove_item(const char* mod_id, const char* item_id) {
    auto* f = core::ServiceInstanceSlot<RuntimeServicesFacade>::get();
    return f && f->settings_ops().mod_remove_item &&
           f->settings_ops().mod_remove_item(f->settings_ops().ctx, mod_id, item_id);
}
size_t abi_settings_mod_clear_items(const char* mod_id, const char* category, const char* submenu_id) {
    auto* f = core::ServiceInstanceSlot<RuntimeServicesFacade>::get();
    return (f && f->settings_ops().mod_clear_items)
               ? f->settings_ops().mod_clear_items(f->settings_ops().ctx, mod_id, category, submenu_id)
               : 0u;
}
bool abi_settings_mod_get_option(const char* mod_id, const char* item_id, int32_t* out) {
    auto* f = core::ServiceInstanceSlot<RuntimeServicesFacade>::get();
    return f && f->settings_ops().mod_get_option &&
           f->settings_ops().mod_get_option(f->settings_ops().ctx, mod_id, item_id, out);
}
bool abi_settings_mod_get_float(const char* mod_id, const char* item_id, float* out) {
    auto* f = core::ServiceInstanceSlot<RuntimeServicesFacade>::get();
    return f && f->settings_ops().mod_get_float &&
           f->settings_ops().mod_get_float(f->settings_ops().ctx, mod_id, item_id, out);
}
bool abi_settings_mod_set_option(const char* mod_id, const char* item_id, int32_t option_index) {
    auto* f = core::ServiceInstanceSlot<RuntimeServicesFacade>::get();
    return f && f->settings_ops().mod_set_option &&
           f->settings_ops().mod_set_option(f->settings_ops().ctx, mod_id, item_id, option_index);
}
bool abi_settings_ui_refresh() {
    auto* f = core::ServiceInstanceSlot<RuntimeServicesFacade>::get();
    return f && f->settings_ui_ops().refresh && f->settings_ui_ops().refresh(f->settings_ui_ops().ctx);
}
bool abi_settings_ui_go_back() {
    auto* f = core::ServiceInstanceSlot<RuntimeServicesFacade>::get();
    return f && f->settings_ui_ops().go_back && f->settings_ui_ops().go_back(f->settings_ui_ops().ctx);
}
bool abi_settings_ui_close() {
    auto* f = core::ServiceInstanceSlot<RuntimeServicesFacade>::get();
    return f && f->settings_ui_ops().close && f->settings_ui_ops().close(f->settings_ui_ops().ctx);
}

uint64_t abi_pause_add_timeline_button(const char* mod, const char* item, const char* title,
                                       ArkPauseTimelineQueryFn query, ArkPauseTimelineSeekFn seek, void* ud) {
    auto* f = core::ServiceInstanceSlot<RuntimeServicesFacade>::get();
    return f && f->settings_ui_ops().add_timeline_button && mod && item && title && query && seek
        ? f->settings_ui_ops().add_timeline_button(f->settings_ui_ops().ctx, mod, item, title, query, seek, ud)
        : 0;
}

bool abi_pause_remove_timeline_button(const char* mod, uint64_t handle) {
    auto* f = core::ServiceInstanceSlot<RuntimeServicesFacade>::get();
    return f && f->settings_ui_ops().remove_timeline_button && mod &&
           f->settings_ui_ops().remove_timeline_button(f->settings_ui_ops().ctx, mod, handle);
}

bool abi_catalog_get_local_custom_song(const char* song_id, ArkLocalCustomSongInfo* out_info) {
    auto* f = core::ServiceInstanceSlot<RuntimeServicesFacade>::get();
    return f && f->catalog_ops().get_local_custom_song &&
           f->catalog_ops().get_local_custom_song(f->catalog_ops().ctx, song_id, out_info);
}
bool abi_catalog_reload() {
    auto* f = core::ServiceInstanceSlot<RuntimeServicesFacade>::get();
    if (!f) return false;
    if (f->vfs_ops().purge_game_path_cache) {
        f->vfs_ops().purge_game_path_cache(f->vfs_ops().ctx);
    }
    return f->catalog_ops().reload && f->catalog_ops().reload(f->catalog_ops().ctx);
}
bool abi_lifecycle_return_to_start_scene() {
    auto* f = core::ServiceInstanceSlot<RuntimeServicesFacade>::get();
    return f && f->lifecycle_ops().return_to_start_scene &&
           f->lifecycle_ops().return_to_start_scene(f->lifecycle_ops().ctx);
}
bool abi_lifecycle_purge_caches() {
    auto* f = core::ServiceInstanceSlot<RuntimeServicesFacade>::get();
    if (!f) return false;
    bool any = false;
    if (f->vfs_ops().purge_game_path_cache) {
        f->vfs_ops().purge_game_path_cache(f->vfs_ops().ctx);
        any = true;
    }
    if (f->lifecycle_ops().purge_texture_cache &&
        f->lifecycle_ops().purge_texture_cache(f->lifecycle_ops().ctx)) {
        any = true;
    }
    return any;
}

bool abi_audio_play_sfx_file(const char* path, bool loop, float volume) {
    auto* f = core::ServiceInstanceSlot<RuntimeServicesFacade>::get();
    return f && f->audio_ops().play_sfx_file &&
           f->audio_ops().play_sfx_file(f->audio_ops().ctx, path, loop, volume);
}
bool abi_audio_stop_sfx_file(const char* path) {
    auto* f = core::ServiceInstanceSlot<RuntimeServicesFacade>::get();
    return f && f->audio_ops().stop_sfx_file &&
           f->audio_ops().stop_sfx_file(f->audio_ops().ctx, path);
}

bool abi_audio_set_bgm_source_override(const char* owner_mod_id, const char* song_id,
                                       int32_t difficulty, float rate, const char* path) {
    auto* f = core::ServiceInstanceSlot<RuntimeServicesFacade>::get();
    return f && owner_mod_id && song_id && f->audio_ops().set_bgm_source_override &&
           f->audio_ops().set_bgm_source_override(f->audio_ops().ctx, owner_mod_id, song_id, difficulty, rate, path);
}

void abi_vfs_purge_game_path_cache() {
    auto* f = core::ServiceInstanceSlot<RuntimeServicesFacade>::get();
    if (f && f->vfs_ops().purge_game_path_cache) {
        f->vfs_ops().purge_game_path_cache(f->vfs_ops().ctx);
    }
}

bool abi_read_game_std_string(const void* game_str, char* out_buf, size_t out_cap, size_t* out_len) {
    if (!game_str) return false;
    const auto* gs = static_cast<const bindings::GameStdString*>(game_str);
    const std::string_view sv = gs->view();
    if (out_len) *out_len = sv.size();
    copy_cstr_out(out_buf, out_cap, sv);
    return true;
}

bool abi_init_game_std_string(void* raw_24b_storage, const char* data, size_t len) {
    if (!raw_24b_storage) return false;
    auto* gs = static_cast<bindings::GameStdString*>(raw_24b_storage);
    return bindings::GameStdStringBridge::init_from_view(
        gs, std::string_view(data ? data : "", data ? len : 0u));
}

void abi_destroy_game_std_string(void* raw_24b_storage) {
    if (!raw_24b_storage) return;
    bindings::GameStdStringBridge::destroy(static_cast<bindings::GameStdString*>(raw_24b_storage));
}

bool abi_binding_has_code_patch(const void* mod_ctx, const char* patch_key) {
    auto* f = core::ServiceInstanceSlot<RuntimeServicesFacade>::get();
    auto* cp = f ? f->code_patch() : nullptr;
    if (!cp || !mod_ctx || !patch_key || !patch_key[0]) return false;
    return cp->has_binding_code_patch(static_cast<const ArkModContext*>(mod_ctx), patch_key);
}

bool abi_binding_apply_code_patch(const void* mod_ctx, const char* patch_key) {
    auto* f = core::ServiceInstanceSlot<RuntimeServicesFacade>::get();
    auto* cp = f ? f->code_patch() : nullptr;
    if (!cp || !mod_ctx || !patch_key || !patch_key[0]) return false;
    return cp->apply_binding_code_patch(static_cast<const ArkModContext*>(mod_ctx), patch_key);
}

bool abi_binding_restore_code_patch(const void* mod_ctx, const char* patch_key) {
    auto* f = core::ServiceInstanceSlot<RuntimeServicesFacade>::get();
    auto* cp = f ? f->code_patch() : nullptr;
    if (!cp || !mod_ctx || !patch_key || !patch_key[0]) return false;
    return cp->restore_binding_code_patch(static_cast<const ArkModContext*>(mod_ctx), patch_key);
}

bool abi_manager_get_crash_status(ArkCrashStatusSnapshot* out_status) {
    if (!core::is_trusted_host_or_first_party()) return false;
    auto* f = core::ServiceInstanceSlot<RuntimeServicesFacade>::get();
    const auto ops = f ? f->manager_ops() : RuntimeServicesManagerOps{};
    return ops.get_crash_status ? ops.get_crash_status(ops.ctx, out_status) : false;
}

bool abi_manager_install_profile_package(const char* amod_path, char* out_err, size_t out_err_cap) {
    if (!core::is_trusted_host_or_first_party()) {
        copy_cstr_out(out_err, out_err_cap, "Forbidden: manager authority required");
        return false;
    }
    auto* f = core::ServiceInstanceSlot<RuntimeServicesFacade>::get();
    const auto ops = f ? f->manager_ops() : RuntimeServicesManagerOps{};
    if (!ops.install_profile_package) {
        copy_cstr_out(out_err, out_err_cap, "Manager service unavailable");
        return false;
    }
    return ops.install_profile_package(ops.ctx, amod_path, out_err, out_err_cap);
}

bool abi_manager_import_mod_archive(const char* archive_path, const char* display_name,
                                    uint32_t* out_imported_count, char* out_err, size_t out_err_cap) {
    if (!core::is_trusted_host_or_first_party()) {
        copy_cstr_out(out_err, out_err_cap, "Forbidden: manager authority required");
        return false;
    }
    auto* f = core::ServiceInstanceSlot<RuntimeServicesFacade>::get();
    const auto ops = f ? f->manager_ops() : RuntimeServicesManagerOps{};
    if (!ops.import_mod_archive) {
        copy_cstr_out(out_err, out_err_cap, "Manager service unavailable");
        return false;
    }
    return ops.import_mod_archive(ops.ctx, archive_path, display_name, out_imported_count, out_err, out_err_cap);
}

uint64_t abi_manager_import_async(const char* path, const char* display, bool profile,
                                  ArkPackageResultFn callback, void* user_data) {
    if (!core::is_trusted_host_or_first_party()) return 0;
    auto* f = core::ServiceInstanceSlot<RuntimeServicesFacade>::get();
    const auto ops = f ? f->manager_ops() : RuntimeServicesManagerOps{};
    return ops.import_async ? ops.import_async(ops.ctx, path, display, profile, callback, user_data) : 0;
}

bool abi_manager_reload_all() {
    if (!core::is_trusted_host_or_first_party()) return false;
    auto* f = core::ServiceInstanceSlot<RuntimeServicesFacade>::get();
    const auto ops = f ? f->manager_ops() : RuntimeServicesManagerOps{};
    return ops.reload_all ? ops.reload_all(ops.ctx) : false;
}

bool abi_diagnostics_get_snapshot_json(bool shareable_redacted, char* out_json, size_t out_cap, size_t* out_len) {
    auto* f = core::ServiceInstanceSlot<RuntimeServicesFacade>::get();
    const auto ops = f ? f->diagnostics_ops() : RuntimeServicesDiagnosticsOps{};
    if (out_len) *out_len = 0;
    if (out_json && out_cap) out_json[0] = '\0';
    if (!ops.get_snapshot_json || (core::current_owner() && !core::current_owner()->active())) return false;
    return ops.get_snapshot_json(ops.ctx, shareable_redacted || !core::is_trusted_host_or_first_party(),
                                 out_json, out_cap, out_len);
}

bool abi_audio_unload_sfx_file(const char* path) {
    auto* f = core::ServiceInstanceSlot<RuntimeServicesFacade>::get();
    return f && path && f->audio_ops().unload_sfx_file &&
           f->audio_ops().unload_sfx_file(f->audio_ops().ctx, path);
}

bool abi_vfs_read_original_string(const char* asset_path, char* out_buf, size_t out_cap, size_t* out_len) {
    if (out_len) *out_len = 0;
    if (out_buf && out_cap > 0) out_buf[0] = '\0';
    auto* f = core::ServiceInstanceSlot<RuntimeServicesFacade>::get();
    return f && asset_path && asset_path[0] && f->vfs_ops().read_original_string &&
           f->vfs_ops().read_original_string(f->vfs_ops().ctx, asset_path, out_buf, out_cap, out_len);
}

bool abi_manager_query_mod_consent_status(const char* mod_id, ArkModConsentStatus* out_status) {
    if (!core::is_trusted_host_or_first_party()) return false;
    if (!mod_id || !mod_id[0] || !out_status || out_status->struct_size < sizeof(ArkModConsentStatus)) {
        return false;
    }
    auto* f = core::ServiceInstanceSlot<RuntimeServicesFacade>::get();
    const auto ops = f ? f->manager_ops() : RuntimeServicesManagerOps{};
    return ops.query_mod_consent_status && ops.query_mod_consent_status(ops.ctx, mod_id, out_status);
}

bool abi_isolation_set_custom_partner_active(bool active, int32_t native_partner_id) {
    if (!core::is_trusted_host_or_first_party()) return false;
    auto* f = core::ServiceInstanceSlot<RuntimeServicesFacade>::get();
    const auto ops = f ? f->isolation_ops() : RuntimeServicesIsolationOps{};
    return ops.set_custom_partner_active && ops.set_custom_partner_active(ops.ctx, active, native_partner_id);
}

bool abi_isolation_set_partner_catalog_active(bool active) {
    if (!core::is_trusted_host_or_first_party()) return false;
    auto* f = core::ServiceInstanceSlot<RuntimeServicesFacade>::get();
    const auto ops = f ? f->isolation_ops() : RuntimeServicesIsolationOps{};
    return ops.set_partner_catalog_active && ops.set_partner_catalog_active(ops.ctx, active);
}

class CAbiBridgeModule final : public CAbiBridgeModuleBase {
public:
    bool on_init(RuntimeContext& ctx) override {
        bus_ = deps().mod_bus_facet ? &deps().mod_bus_facet->mod_bus() : nullptr;
        facade_ = std::make_unique<RuntimeServicesFacade>(deps().code_patch_facet);
        if (bus_) {
            (void)facade_->export_to_mod_bus(*bus_);
        }
        if (ctx.publish) {
            ctx.publish->provide_port<IRuntimeServicesRegistryPort>(facade_.get());
        }
        if (ctx.events) {
            subs_.subscribe<ModUnloadEvent>(*ctx.events, [this](const ModUnloadEvent& ev) {
                if (!bus_ || ev.mod_id.empty()) return;
                ArkModUnloadedEvent uev{};
                copy_cstr_out(uev.mod_id, sizeof(uev.mod_id), ev.mod_id);
                (void)idl::publish_mod_unloaded(*bus_, uev);
            }, ctx.mod_unload_priority());
        }
        return true;
    }

    void shutdown() override {
        subs_.clear();
        if (facade_) facade_->unexport();
        bus_ = nullptr;
    }

private:
    EventSubscriptionScope subs_;
    core::ModBus* bus_ = nullptr;
    std::unique_ptr<RuntimeServicesFacade> facade_;
};

} // namespace

RuntimeServicesFacade::RuntimeServicesFacade(core::ICodePatchFacet* code_patch) noexcept
    : code_patch_(code_patch) {
    reset_to_defaults();
}

RuntimeServicesFacade::~RuntimeServicesFacade() {
    unexport();
}

void RuntimeServicesFacade::reset_to_defaults() noexcept {
    {
        std::unique_lock lock(ops_mutex_);
        storage_ops_ = {};
        settings_ops_ = {};
        registry_ops_ = {};
        hooks_ops_ = {};
        catalog_ops_ = {};
        audio_ops_ = {};
        vfs_ops_ = {};
        lifecycle_ops_ = {};
        manager_ops_ = {};
        settings_ui_ops_ = {};
        diagnostics_ops_ = {};
        isolation_ops_ = {};
    }
    services_api_ = idl::make_ArkRuntimeServicesAPI(
        abi_storage_get_string,
        abi_storage_set_string,
        abi_storage_remove_key,
        abi_storage_save,
        abi_storage_list_entries,
        abi_storage_get_bool,
        abi_storage_set_bool,
        abi_registry_register_descriptor,
        abi_registry_unregister_descriptor,
        abi_registry_add_host_capabilities,
        abi_hooks_set_default_fallback,
        abi_hooks_dispatch_observers,
        abi_hooks_run_modifiers,
        abi_hooks_invoke_replacement,
        abi_settings_register_category,
        abi_settings_register_toggle,
        abi_settings_unregister_item,
        abi_settings_unregister_callback_owner,
        abi_catalog_get_local_custom_song,
        abi_audio_play_sfx_file,
        abi_audio_stop_sfx_file,
        abi_vfs_purge_game_path_cache,
        abi_read_game_std_string,
        abi_init_game_std_string,
        abi_destroy_game_std_string,
        abi_registry_has_capability,
        abi_registry_is_module_active,
        abi_registry_get_binding_coverage,
        abi_registry_list_capabilities,
        abi_binding_has_code_patch,
        abi_binding_apply_code_patch,
        abi_binding_restore_code_patch,
        abi_settings_register_slider,
        abi_settings_register_action,
        abi_settings_register_text,
        abi_settings_register_submenu,
        abi_settings_mod_register_category,
        abi_settings_mod_register_toggle,
        abi_settings_mod_register_slider,
        abi_settings_mod_register_action,
        abi_settings_mod_register_text,
        abi_settings_mod_register_submenu,
        abi_settings_mod_remove_item,
        abi_settings_mod_clear_items,
        abi_lifecycle_return_to_start_scene,
        abi_lifecycle_purge_caches,
        abi_catalog_reload,
        abi_audio_set_bgm_source_override,
        abi_manager_get_crash_status,
        abi_manager_install_profile_package,
        abi_manager_import_mod_archive,
        abi_manager_reload_all,
        abi_settings_ui_refresh,
        abi_settings_ui_go_back,
        abi_settings_ui_close,
        abi_pause_add_timeline_button,
        abi_pause_remove_timeline_button,
        abi_settings_mod_get_option,
        abi_settings_mod_get_float,
        abi_settings_mod_set_option,
        abi_manager_import_async,
        &core::is_trusted_host_or_first_party,
        abi_diagnostics_get_snapshot_json,
        abi_audio_unload_sfx_file,
        abi_vfs_read_original_string,
        abi_manager_query_mod_consent_status,
        abi_isolation_set_custom_partner_active,
        abi_isolation_set_partner_catalog_active);
}

bool RuntimeServicesFacade::export_to_mod_bus(core::ModBus& bus) {
    if (bus_ && bus_ != &bus) return false;
    bus_ = &bus;
    active_guard_.bind(this);
    exported_ = idl::export_api(bus, services_api_);
    if (!exported_) {
        active_guard_.reset();
        bus_ = nullptr;
    }
    return exported_;
}

void RuntimeServicesFacade::unexport() {
    active_guard_.reset();
    if (bus_) {
        if (exported_) {
            idl::unexport_api(*bus_, services_api_);
            exported_ = false;
        }
        bus_ = nullptr;
    }
    reset_to_defaults();
}

void RuntimeServicesFacade::withdraw(void* owner) noexcept {
    if (!owner) return;
    std::unique_lock lock(ops_mutex_);
    if (storage_ops_.ctx == owner) storage_ops_ = {};
    if (settings_ops_.ctx == owner) settings_ops_ = {};
    if (registry_ops_.ctx == owner) registry_ops_ = {};
    if (hooks_ops_.ctx == owner) hooks_ops_ = {};
    if (catalog_ops_.ctx == owner) catalog_ops_ = {};
    if (audio_ops_.ctx == owner) audio_ops_ = {};
    if (vfs_ops_.ctx == owner) vfs_ops_ = {};
    if (lifecycle_ops_.ctx == owner) lifecycle_ops_ = {};
    if (manager_ops_.ctx == owner) manager_ops_ = {};
    if (settings_ui_ops_.ctx == owner) settings_ui_ops_ = {};
    if (diagnostics_ops_.ctx == owner) diagnostics_ops_ = {};
    if (isolation_ops_.ctx == owner) isolation_ops_ = {};
}

void RuntimeServicesFacade::register_storage_ops(const RuntimeServicesStorageOps& ops) noexcept {
    std::unique_lock lock(ops_mutex_);
    storage_ops_ = ops;
}

void RuntimeServicesFacade::register_settings_ops(const RuntimeServicesSettingsOps& ops) noexcept {
    std::unique_lock lock(ops_mutex_);
    settings_ops_ = ops;
}

void RuntimeServicesFacade::register_registry_ops(const RuntimeServicesRegistryOps& ops) noexcept {
    std::unique_lock lock(ops_mutex_);
    registry_ops_ = ops;
}

void RuntimeServicesFacade::register_hooks_ops(const RuntimeServicesHooksOps& ops) noexcept {
    std::unique_lock lock(ops_mutex_);
    hooks_ops_ = ops;
}

void RuntimeServicesFacade::register_catalog_ops(const RuntimeServicesCatalogOps& ops) noexcept {
    std::unique_lock lock(ops_mutex_);
    catalog_ops_ = ops;
}

void RuntimeServicesFacade::register_audio_ops(const RuntimeServicesAudioOps& ops) noexcept {
    std::unique_lock lock(ops_mutex_);
    audio_ops_ = ops;
}

void RuntimeServicesFacade::register_vfs_ops(const RuntimeServicesVfsOps& ops) noexcept {
    std::unique_lock lock(ops_mutex_);
    vfs_ops_ = ops;
}

void RuntimeServicesFacade::register_lifecycle_ops(const RuntimeServicesLifecycleOps& ops) noexcept {
    std::unique_lock lock(ops_mutex_);
    lifecycle_ops_ = ops;
}

void RuntimeServicesFacade::register_manager_ops(const RuntimeServicesManagerOps& ops) noexcept {
    std::unique_lock lock(ops_mutex_);
    manager_ops_ = ops;
}

void RuntimeServicesFacade::register_settings_ui_ops(const RuntimeServicesSettingsUiOps& ops) noexcept {
    std::unique_lock lock(ops_mutex_);
    settings_ui_ops_ = ops;
}

void RuntimeServicesFacade::register_diagnostics_ops(const RuntimeServicesDiagnosticsOps& ops) noexcept {
    std::unique_lock lock(ops_mutex_);
    diagnostics_ops_ = ops;
}

void RuntimeServicesFacade::register_isolation_ops(const RuntimeServicesIsolationOps& ops) noexcept {
    std::unique_lock lock(ops_mutex_);
    isolation_ops_ = ops;
}

std::unique_ptr<IRuntimeModule> create_c_abi_bridge_module() {
    return std::make_unique<CAbiBridgeModule>();
}

} // namespace ark::runtime
