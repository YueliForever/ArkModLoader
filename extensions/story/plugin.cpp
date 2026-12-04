/**
 * Standalone First-Party Story Mode & Native VN Engine Extension (`ark.story`).
 *
 * Compiles strictly against `sdk/c_api/` ONLY (zero `core/`, `runtime/`, `bindings/`, or `lua.h`).
 * Exports ONLY `ark_mod_min_api_version`, `ark_mod_init`, `ark_mod_shutdown`.
 */

#include "story_engine.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <charconv>
#include <cstring>
#include <filesystem>
#include <limits>
#include <sstream>
#include <utility>

namespace ark_story_ext {
namespace {

constexpr const char* kStoryProgressBucket = "ark.story_progress";
constexpr const char* kStoryVarsBucket = "ark.story_vars";
constexpr const char* kStoryOverlayOwner = "__ark.story_vn";
constexpr size_t kMaxVnCmdClasses = 32;

constexpr std::array<const char*, 17> kVnCommandClasses = {
    "VNScriptAuto",
    "VNScriptAutoLegacy",
    "VNScriptHide",
    "VNScriptHideTextBox",
    "VNScriptMove",
    "VNScriptPlay",
    "VNScriptPlayGame",
    "VNScriptSay",
    "VNScriptSayLegacy",
    "VNScriptScale",
    "VNScriptShow",
    "VNScriptStop",
    "VNScriptStopGame",
    "VNScriptUnloadTextures",
    "VNScriptVolume",
    "VNScriptVolumeGame",
    "VNScriptWait",
};

using StorySelectEntryFn = int32_t (*)(void* self, void* story_entry_ptr);
using VnSceneInitFn = void (*)(void* self, void* story_entry_ptr, const void* script_name_str,
                               void* finish_cb, uint8_t flag);
using VnScriptLoadFn = bool (*)(void* self, const void* script_path_str);
using VnCmdExecuteFn = void (*)(void* self, void* vn_scene, void* finish_cb);

struct VnCmdSlotEntry {
    std::atomic<uintptr_t> vtable_addr{0};
    std::atomic<uintptr_t> typeinfo_addr{0};
    std::atomic<void* const*> next_slot{nullptr};
    std::atomic<VnCmdExecuteFn> orig_fn{nullptr};
    std::atomic<const char*> class_name{nullptr};
};

struct VnCmdNextTable {
    std::array<VnCmdSlotEntry, kMaxVnCmdClasses> entries{};
    std::atomic<size_t> count{0};

    void clear() noexcept {
        const size_t n = count.exchange(0, std::memory_order_acq_rel);
        for (size_t i = 0; i < std::min(n, kMaxVnCmdClasses); ++i) {
            entries[i].vtable_addr.store(0, std::memory_order_relaxed);
            entries[i].typeinfo_addr.store(0, std::memory_order_relaxed);
            entries[i].next_slot.store(nullptr, std::memory_order_relaxed);
            entries[i].orig_fn.store(nullptr, std::memory_order_relaxed);
            entries[i].class_name.store(nullptr, std::memory_order_relaxed);
        }
    }

    void insert(uintptr_t vtable_addr, uintptr_t typeinfo_addr, void* const* next_slot,
                VnCmdExecuteFn orig, const char* name) noexcept {
        if (!vtable_addr || (!orig && !next_slot)) return;
        const size_t cur = count.load(std::memory_order_acquire);
        for (size_t i = 0; i < std::min(cur, kMaxVnCmdClasses); ++i) {
            if (entries[i].vtable_addr.load(std::memory_order_relaxed) == vtable_addr) {
                entries[i].typeinfo_addr.store(typeinfo_addr, std::memory_order_release);
                entries[i].next_slot.store(next_slot, std::memory_order_release);
                entries[i].orig_fn.store(orig, std::memory_order_release);
                entries[i].class_name.store(name, std::memory_order_release);
                return;
            }
        }
        const size_t idx = count.fetch_add(1, std::memory_order_acq_rel);
        if (idx >= kMaxVnCmdClasses) {
            count.store(kMaxVnCmdClasses, std::memory_order_release);
            return;
        }
        entries[idx].class_name.store(name, std::memory_order_relaxed);
        entries[idx].typeinfo_addr.store(typeinfo_addr, std::memory_order_relaxed);
        entries[idx].next_slot.store(next_slot, std::memory_order_release);
        entries[idx].orig_fn.store(orig, std::memory_order_release);
        entries[idx].vtable_addr.store(vtable_addr, std::memory_order_release);
    }

    const VnCmdSlotEntry* find(uintptr_t vtable_addr) const noexcept {
        if (!vtable_addr) return nullptr;
        const size_t n = std::min(count.load(std::memory_order_acquire), kMaxVnCmdClasses);
        bool any_typeinfo = false;
        for (size_t i = 0; i < n; ++i) {
            if (entries[i].vtable_addr.load(std::memory_order_acquire) == vtable_addr) {
                return &entries[i];
            }
            if (entries[i].typeinfo_addr.load(std::memory_order_relaxed) != 0) any_typeinfo = true;
        }
#if !defined(_MSC_VER)
        if (any_typeinfo) {
            const uintptr_t ti = reinterpret_cast<const uintptr_t*>(vtable_addr)[-1];
            if (ti != 0) {
                for (size_t i = 0; i < n; ++i) {
                    if (entries[i].typeinfo_addr.load(std::memory_order_acquire) == ti) {
                        return &entries[i];
                    }
                }
            }
        }
#else
        (void)any_typeinfo;
#endif
        return nullptr;
    }
};

std::atomic<StandaloneStoryExtension*> g_ext{nullptr};
std::unique_ptr<StandaloneStoryExtension> g_owned_ext;
std::atomic<void* const*> g_next_story_select{nullptr};
std::atomic<void* const*> g_next_vn_init{nullptr};
std::atomic<void* const*> g_next_vn_script_load{nullptr};
VnCmdNextTable g_vn_cmd_table{};
ArkStoryVnAPI g_exported_story_api{};

template <typename Fn>
Fn load_chained(const std::atomic<void* const*>& slot_atomic) noexcept {
    void* const* slot = slot_atomic.load(std::memory_order_acquire);
    if (!slot) return nullptr;
    return reinterpret_cast<Fn>(*slot);
}

std::string trim_sv(std::string_view sv) {
    size_t b = 0;
    while (b < sv.size() && std::isspace(static_cast<unsigned char>(sv[b]))) ++b;
    size_t e = sv.size();
    while (e > b && std::isspace(static_cast<unsigned char>(sv[e - 1]))) --e;
    return std::string(sv.substr(b, e - b));
}

std::optional<int32_t> parse_story_index(std::string_view text) {
    int32_t value = 0;
    const auto result = std::from_chars(text.data(), text.data() + text.size(), value);
    if (result.ec != std::errc{} || result.ptr != text.data() + text.size()) return std::nullopt;
    return value;
}

std::vector<std::string> split_ws(std::string_view sv) {
    std::vector<std::string> out;
    size_t i = 0;
    while (i < sv.size()) {
        while (i < sv.size() && std::isspace(static_cast<unsigned char>(sv[i]))) ++i;
        if (i >= sv.size()) break;
        const size_t start = i;
        while (i < sv.size() && !std::isspace(static_cast<unsigned char>(sv[i]))) ++i;
        out.emplace_back(sv.substr(start, i - start));
    }
    return out;
}

std::vector<std::string> split_char(std::string_view sv, char sep) {
    std::vector<std::string> out;
    size_t pos = 0;
    while (pos <= sv.size()) {
        const size_t next = sv.find(sep, pos);
        if (next == std::string_view::npos) {
            out.push_back(trim_sv(sv.substr(pos)));
            break;
        }
        out.push_back(trim_sv(sv.substr(pos, next - pos)));
        pos = next + 1;
    }
    return out;
}

std::string read_game_string_via_cabi(const StandaloneStoryExtension* ext,
                                      const void* base_ptr,
                                      size_t offset,
                                      size_t max_len = 256) {
    if (!ext || !base_ptr) return {};
    const auto* svc = ext->services();
    if (!svc || !svc->read_game_std_string) return {};
    const void* field = static_cast<const uint8_t*>(base_ptr) + offset;
    std::string buf(max_len + 1, '\0');
    size_t len = 0;
    if (!svc->read_game_std_string(field, buf.data(), buf.size(), &len)) return {};
    buf.resize(std::min(len, max_len));
    return buf;
}

std::string read_fixed_cstr(const char* buf, size_t cap) {
    if (!buf || cap == 0) return {};
    size_t len = 0;
    while (len < cap && buf[len] != '\0') ++len;
    return std::string(buf, len);
}

int32_t hooked_story_select_entry(void* self, void* story_entry_ptr) {
    if (auto* owner = g_ext.load(std::memory_order_acquire)) {
        const std::string entry_id =
            read_game_string_via_cabi(owner, story_entry_ptr, owner->story_entry_id_offset(), 256);
        owner->on_native_story_entry_selected(entry_id);
    }
    if (auto orig = load_chained<StorySelectEntryFn>(g_next_story_select)) {
        return orig(self, story_entry_ptr);
    }
    return 0;
}

void hooked_vn_scene_init(void* self,
                          void* story_entry_ptr,
                          const void* script_name_str,
                          void* finish_cb,
                          uint8_t flag) {
    if (auto* owner = g_ext.load(std::memory_order_acquire)) {
        const std::string entry_id =
            read_game_string_via_cabi(owner, story_entry_ptr, owner->story_entry_id_offset(), 256);
        const std::string script_name = read_game_string_via_cabi(owner, script_name_str, 0, 512);
        owner->on_native_vn_init(entry_id, script_name, self);
    }
    if (auto orig = load_chained<VnSceneInitFn>(g_next_vn_init)) {
        orig(self, story_entry_ptr, script_name_str, finish_cb, flag);
    }
}

bool hooked_vn_script_load(void* self, const void* script_path_str) {
    auto* owner = g_ext.load(std::memory_order_acquire);
    const std::string path = owner ? read_game_string_via_cabi(owner, script_path_str, 0, 512) : std::string{};
    std::optional<std::string> override_path;
    if (owner) {
        override_path = owner->resolve_native_vn_script_override(path);
        owner->on_native_vn_script_loaded(override_path ? *override_path : path);
    }
    if (auto orig = load_chained<VnScriptLoadFn>(g_next_vn_script_load)) {
        const auto* svc = owner ? owner->services() : nullptr;
        if (override_path && svc && svc->init_game_std_string && svc->destroy_game_std_string) {
            alignas(8) uint8_t replaced[24]{};
            if (svc->init_game_std_string(replaced, override_path->data(), override_path->size())) {
                const bool ok = orig(self, replaced);
                svc->destroy_game_std_string(replaced);
                return ok;
            }
        }
        return orig(self, script_path_str);
    }
    return true;
}

void hooked_vn_command_execute(void* self, void* vn_scene, void* finish_cb) {
    uintptr_t vtable_addr = 0;
    if (self) {
        std::memcpy(&vtable_addr, self, sizeof(vtable_addr));
    }
    const VnCmdSlotEntry* slot = g_vn_cmd_table.find(vtable_addr);
    VnCmdExecuteFn orig = nullptr;
    if (slot) {
        orig = load_chained<VnCmdExecuteFn>(slot->next_slot);
        if (!orig) {
            orig = slot->orig_fn.load(std::memory_order_acquire);
        }
    }
    if (!orig) return;
    const char* cls_name = slot->class_name.load(std::memory_order_acquire);

    if (auto* owner = g_ext.load(std::memory_order_acquire); owner && cls_name) {
        NativeVnCommandInvocation inv;
        inv.command_type = cls_name;
        inv.vn_scene_ptr = vn_scene;

        const bool is_say = (inv.command_type == "VNScriptSay" || inv.command_type == "VNScriptSayLegacy");
        const bool is_play_game = (inv.command_type == "VNScriptPlayGame");
        if (is_say && self) {
            inv.text_or_arg = read_game_string_via_cabi(owner, self, owner->vn_say_text_offset(), 4096);
        } else if (is_play_game && self) {
            inv.text_or_arg = read_game_string_via_cabi(owner, self, owner->vn_play_game_song_id_offset(), 256);
        }

        owner->dispatch_native_vn_command(inv);

        const auto* svc = owner->services();
        if (is_say && self && inv.override_text && svc &&
            svc->init_game_std_string && svc->destroy_game_std_string) {
            alignas(8) uint8_t replacement[24]{};
            if (svc->init_game_std_string(replacement, inv.override_text->data(), inv.override_text->size())) {
                auto* field = static_cast<uint8_t*>(self) + owner->vn_say_text_offset();
                alignas(8) uint8_t saved[24]{};
                std::memcpy(saved, field, sizeof(saved));
                std::memcpy(field, replacement, sizeof(replacement));
                orig(self, vn_scene, finish_cb);
                svc->destroy_game_std_string(field);
                std::memcpy(field, saved, sizeof(saved));
                return;
            }
        }
    }

    orig(self, vn_scene, finish_cb);
}

void on_overlay_button_click_trampoline(void* user_data) {
    auto* act = static_cast<ButtonAction*>(user_data);
    if (!act || !act->fn) return;
    auto fn_copy = act->fn;
    fn_copy();
}

/* Native ModBus thunks exported as "ark:story_vn" (ArkStoryVnAPI v1.1) */
uint64_t capi_register_vn_interceptor(const char* mod_id,
                                      const char* command_filter,
                                      ArkNativeVnCommandFn cb,
                                      void* user_data) {
    auto* owner = g_ext.load(std::memory_order_acquire);
    if (!owner || !mod_id || !cb) return 0;
    return owner->register_native_vn_command_interceptor_c(
        mod_id, command_filter ? command_filter : "*", cb, user_data);
}

bool capi_unregister_vn_interceptor(uint64_t handle) {
    auto* owner = g_ext.load(std::memory_order_acquire);
    return owner ? owner->unregister_native_vn_command_interceptor(handle) : false;
}

bool capi_register_dialogue_override(const char* mod_id,
                                     const char* match_key,
                                     const char* replacement_utf8) {
    auto* owner = g_ext.load(std::memory_order_acquire);
    if (!owner || !mod_id || !match_key || !replacement_utf8) return false;
    return owner->register_dialogue_override(mod_id, match_key, replacement_utf8);
}

void capi_clear_mod_extensions(const char* mod_id) {
    auto* owner = g_ext.load(std::memory_order_acquire);
    if (owner && mod_id) owner->unregister_mod(mod_id);
}

bool capi_set_var(const char* key, const char* value) {
    auto* owner = g_ext.load(std::memory_order_acquire);
    if (!owner || !key || !value) return false;
    return owner->set_var(key, value);
}

bool capi_get_var(const char* key, char* out_buf, size_t out_cap) {
    auto* owner = g_ext.load(std::memory_order_acquire);
    if (!owner || !key || !out_buf || out_cap == 0) return false;
    const auto val = owner->get_var(key);
    if (!val.has_value()) return false;
    const size_t n = std::min(val->size(), out_cap - 1);
    std::memcpy(out_buf, val->data(), n);
    out_buf[n] = '\0';
    return true;
}

bool capi_set_post_game_return(const char* entry_id, int32_t segment_index) {
    auto* owner = g_ext.load(std::memory_order_acquire);
    if (!owner || !entry_id) return false;
    return owner->set_post_game_return(entry_id, segment_index);
}

void capi_clear_post_game_return(void) {
    if (auto* owner = g_ext.load(std::memory_order_acquire)) {
        owner->clear_post_game_return();
    }
}

bool capi_get_status(ArkStoryVnStatus* out_status) {
    auto* owner = g_ext.load(std::memory_order_acquire);
    if (!owner || !out_status) return false;
    *out_status = owner->native_vn_status();
    return true;
}

bool capi_mount_vn_asset(const char* mod_id, const char* asset_name,
                         const char* host_file_path, int32_t priority) {
    auto* owner = g_ext.load(std::memory_order_acquire);
    if (!owner || !mod_id || !asset_name || !host_file_path) return false;
    return owner->mount_native_vn_asset(mod_id, asset_name, host_file_path, priority);
}

bool capi_mount_vn_script(const char* mod_id, const char* script_name,
                          const char* host_file_path, int32_t priority) {
    auto* owner = g_ext.load(std::memory_order_acquire);
    if (!owner || !mod_id || !script_name || !host_file_path) return false;
    return owner->mount_native_vn_script(mod_id, script_name, host_file_path, priority);
}

bool capi_register_vn_script_override(const char* mod_id, const char* target_script_name,
                                      const char* replacement_vfs_path) {
    auto* owner = g_ext.load(std::memory_order_acquire);
    if (!owner || !mod_id || !target_script_name || !replacement_vfs_path) return false;
    return owner->register_native_vn_script_override(mod_id, target_script_name, replacement_vfs_path);
}

const ArkModMetadata kMetadata = {
    "ark.story",
    "Ark Story Mode & Native VN Extension",
    "1.0.0",
    ARK_CAP_VFS_OVERLAY | ARK_CAP_HUD_OVERLAY | ARK_CAP_STORY_SCRIPT |
        ARK_CAP_AUDIO_CONTROL | ARK_CAP_SONG_SELECT | ARK_CAP_NATIVE_HOOK,
    0,
};

} // namespace

StandaloneStoryExtension* active_extension() noexcept {
    return g_ext.load(std::memory_order_acquire);
}

void StandaloneStoryExtension::log(ArkLogLevel level, std::string_view msg) const {
    sdk_.log(level, "Story", msg);
}

std::string StandaloneStoryExtension::progress_storage_key(std::string_view entry_id) {
    return "completed." + std::string(entry_id);
}

void* StandaloneStoryExtension::scene_key_for_handle(uint64_t root_handle) const {
    if (root_handle == kInvalidNodeHandle) return nullptr;
    if (ui_tree_ && ui_tree_->raw_node_of) {
        if (void* raw = ui_tree_->raw_node_of(root_handle)) return raw;
    }
    return reinterpret_cast<void*>(static_cast<uintptr_t>(root_handle));
}

const ArkLiveArtAPI* StandaloneStoryExtension::live_art_api() {
    if (live_art_) return live_art_;
    live_art_ = sdk_.import_api<ArkLiveArtAPI>(ARK_LIVE_ART_API_MOD_ID, ARK_LIVE_ART_API_NAME,
                                               ARK_LIVE_ART_API_VERSION);
    return live_art_;
}

std::optional<std::string> StandaloneStoryExtension::storage_get_str(std::string_view bucket,
                                                                     std::string_view key) const {
    if (!services_ || !services_->storage_get_string) return std::nullopt;
    const std::string b(bucket);
    const std::string k(key);
    char stack_buf[512]{};
    size_t len = 0;
    if (!services_->storage_get_string(b.c_str(), k.c_str(), stack_buf, sizeof(stack_buf), &len)) {
        return std::nullopt;
    }
    if (len < sizeof(stack_buf)) {
        return std::string(stack_buf, len);
    }
    std::string out(len + 1, '\0');
    size_t len2 = 0;
    if (!services_->storage_get_string(b.c_str(), k.c_str(), out.data(), out.size(), &len2)) {
        return std::nullopt;
    }
    out.resize(std::min(len2, out.size() - 1));
    return out;
}

bool StandaloneStoryExtension::init(const ArkModContext* ctx, const ArkHostAPI* host) {
    if (!sdk_.bind(ctx, host) || !sdk_.lifecycle() || !sdk_.lua()) return false;

    gameplay_ = sdk_.import_api<ArkGameplayAPI>(ARK_GAMEPLAY_API_MOD_ID, ARK_GAMEPLAY_API_NAME,
                                                ARK_GAMEPLAY_API_VERSION);
    ui_tree_ = sdk_.import_api<ArkUiTreeAPI>(ARK_UI_TREE_API_MOD_ID, ARK_UI_TREE_API_NAME,
                                             ARK_UI_TREE_API_VERSION);
    gfx_ = sdk_.import_api<ArkGraphicsMediaAPI>(ARK_GRAPHICS_MEDIA_API_MOD_ID, ARK_GRAPHICS_MEDIA_API_NAME,
                                                ARK_GRAPHICS_MEDIA_API_VERSION);
    live_art_ = sdk_.import_api<ArkLiveArtAPI>(ARK_LIVE_ART_API_MOD_ID, ARK_LIVE_ART_API_NAME,
                                               ARK_LIVE_ART_API_VERSION);
    services_ = sdk_.import_api<ArkRuntimeServicesAPI>(ARK_RUNTIME_SERVICES_API_MOD_ID,
                                                       ARK_RUNTIME_SERVICES_API_NAME,
                                                       ARK_RUNTIME_SERVICES_API_VERSION);

    const std::string_view cache = sdk_.cache_dir();
    if (!cache.empty()) {
        vn_script_cache_dir_ = std::string(cache) + "/story_vn_scripts";
        std::error_code ec;
        std::filesystem::create_directories(vn_script_cache_dir_, ec);
    }

    if (sdk_.binding() && sdk_.binding()->query_struct_offset) {
        size_t off = 0;
        if (sdk_.binding()->query_struct_offset(sdk_.ctx(), "StorySeams.StoryEntryIdOffset", &off)) {
            story_entry_id_offset_ = off;
        }
        if (sdk_.binding()->query_struct_offset(sdk_.ctx(), "StoryVnCommandSeams.VnSayTextOffset", &off)) {
            vn_say_text_offset_ = off;
        }
        if (sdk_.binding()->query_struct_offset(sdk_.ctx(), "StoryVnCommandSeams.VnPlayGameSongIdOffset", &off)) {
            vn_play_game_song_id_offset_ = off;
        }
    }

    g_ext.store(this, std::memory_order_release);

    if (sdk_.hook() && sdk_.hook()->get_rtti_class_count && sdk_.hook()->get_rtti_class_count(sdk_.ctx()) > 0) {
        installed_ = install_tier1_vtables();
        const bool safe = sdk_.is_safe_mode();
        if (installed_ && !safe) {
            (void)install_native_vn_commands();
        }
        if (!safe && sdk_.hook()->is_inline_hooking_available && sdk_.hook()->is_inline_hooking_available()) {
            (void)bind_progress_gates();
        }
    }

    if (services_ && services_->registry_add_host_capabilities) {
        std::vector<const char*> dyn_caps;
        if (installed_) dyn_caps.push_back("story");
        if (hooked_vn_cmd_count_ == kVnCommandClasses.size()) {
            dyn_caps.push_back("story_native_vn_commands");
        }
        if (!dyn_caps.empty()) {
            (void)services_->registry_add_host_capabilities(dyn_caps.data(), dyn_caps.size());
        }
    }

    g_exported_story_api = {};
    g_exported_story_api.api_version = ARK_STORY_VN_API_VERSION;
    g_exported_story_api.struct_size = sizeof(ArkStoryVnAPI);
    g_exported_story_api.register_vn_command_interceptor = &capi_register_vn_interceptor;
    g_exported_story_api.unregister_vn_command_interceptor = &capi_unregister_vn_interceptor;
    g_exported_story_api.register_dialogue_override = &capi_register_dialogue_override;
    g_exported_story_api.clear_mod_story_extensions = &capi_clear_mod_extensions;
    g_exported_story_api.set_var = &capi_set_var;
    g_exported_story_api.get_var = &capi_get_var;
    g_exported_story_api.set_post_game_return_entry = &capi_set_post_game_return;
    g_exported_story_api.clear_post_game_return = &capi_clear_post_game_return;
    g_exported_story_api.get_status = &capi_get_status;
    g_exported_story_api.mount_native_vn_asset = &capi_mount_vn_asset;
    g_exported_story_api.mount_native_vn_script = &capi_mount_vn_script;
    g_exported_story_api.register_vn_script_override = &capi_register_vn_script_override;
    api_export_ = sdk_.export_api(ARK_STORY_VN_API_NAME, ARK_STORY_VN_API_VERSION,
                                  &g_exported_story_api, sizeof(ArkStoryVnAPI));

    subs_.add(sdk_.on_scene_enter(&StandaloneStoryExtension::on_scene_enter_cb, this));
    subs_.add(sdk_.on_scene_exit(&StandaloneStoryExtension::on_scene_exit_cb, this));
    subs_.add(sdk_.on_binary_event(ARK_EVENT_TOPIC_MOD_UNLOADED,
                                   &StandaloneStoryExtension::on_mod_unloaded_cb, this));
    subs_.add(sdk_.on_binary_event(ARK_GAMEPLAY_TOPIC_CHART_READY,
                                   &StandaloneStoryExtension::on_chart_ready_cb, this));
    subs_.add(sdk_.on_binary_event(ARK_GAMEPLAY_TOPIC_EXIT,
                                   &StandaloneStoryExtension::on_gameplay_exit_cb, this));

    if (!register_story_lua_bridge(sdk_.ctx(), sdk_.lua(), this)) {
        shutdown();
        return false;
    }
    return true;
}

bool StandaloneStoryExtension::install_tier1_vtables() {
    if (installed_) return true;
    const auto* hk = sdk_.hook();
    if (!sdk_.bound() || !hk || !hk->resolve_rtti_class || !hk->hook_vtable_slot ||
        !hk->is_vtable_hooking_available || !hk->is_vtable_hooking_available()) {
        return false;
    }

    size_t ss_expected = 170, ss_slot = 162;
    size_t vn_expected = 163, vn_slot = 162;
    size_t sc_expected = 3, sc_slot = 2;
    if (sdk_.binding() && sdk_.binding()->query_vtable_slot) {
        (void)sdk_.binding()->query_vtable_slot(sdk_.ctx(), "StorySeams.StorySceneExpectedSlots", &ss_expected);
        (void)sdk_.binding()->query_vtable_slot(sdk_.ctx(), "StorySeams.StorySceneOpenEntrySlot", &ss_slot);
        (void)sdk_.binding()->query_vtable_slot(sdk_.ctx(), "StorySeams.VNSceneExpectedSlots", &vn_expected);
        (void)sdk_.binding()->query_vtable_slot(sdk_.ctx(), "StorySeams.VNSceneInitWithScriptSlot", &vn_slot);
        (void)sdk_.binding()->query_vtable_slot(sdk_.ctx(), "StorySeams.VNScriptExpectedSlots", &sc_expected);
        (void)sdk_.binding()->query_vtable_slot(sdk_.ctx(), "StorySeams.VNScriptLoadSlot", &sc_slot);
    }

    size_t hooked = 0;
    ArkRttiClassInfo info{};

    if (hk->resolve_rtti_class(sdk_.ctx(), "StorySceneV2", &info) && info.vtable_addr &&
        info.vfunc_count >= ss_expected && ss_slot < info.vfunc_count) {
        auto** vt = reinterpret_cast<void**>(info.vtable_addr);
        story_select_hook_ = sdk_.hook_vtable(&vt[ss_slot], reinterpret_cast<void*>(&hooked_story_select_entry), 0);
        if (story_select_hook_) {
            g_next_story_select.store(story_select_hook_.next_fn_slot(), std::memory_order_release);
            ++hooked;
        }
    }

    info = {};
    if (hk->resolve_rtti_class(sdk_.ctx(), "VNScene", &info) && info.vtable_addr &&
        info.vfunc_count >= vn_expected && vn_slot < info.vfunc_count) {
        auto** vt = reinterpret_cast<void**>(info.vtable_addr);
        vn_init_hook_ = sdk_.hook_vtable(&vt[vn_slot], reinterpret_cast<void*>(&hooked_vn_scene_init), 0);
        if (vn_init_hook_) {
            g_next_vn_init.store(vn_init_hook_.next_fn_slot(), std::memory_order_release);
            ++hooked;
        }
    }

    info = {};
    if (hk->resolve_rtti_class(sdk_.ctx(), "VNScript", &info) && info.vtable_addr &&
        info.vfunc_count >= sc_expected && sc_slot < info.vfunc_count) {
        auto** vt = reinterpret_cast<void**>(info.vtable_addr);
        vn_script_hook_ = sdk_.hook_vtable(&vt[sc_slot], reinterpret_cast<void*>(&hooked_vn_script_load), 0);
        if (vn_script_hook_) {
            g_next_vn_script_load.store(vn_script_hook_.next_fn_slot(), std::memory_order_release);
            ++hooked;
        }
    }

    installed_ = (hooked > 0);
    if (installed_) {
        log(ARK_LOG_INFO,
            "Installed " + std::to_string(hooked) + " Story/VN VTable hooks via C-ABI");
    }
    return installed_;
}

size_t StandaloneStoryExtension::install_native_vn_commands() {
    if (hooked_vn_cmd_count_ > 0) return hooked_vn_cmd_count_;
    const auto* hk = sdk_.hook();
    const auto* bd = sdk_.binding();
    if (!sdk_.bound() || !hk || !bd || !bd->has_verified_binding_profile || !bd->has_verified_binding_profile() ||
        !hk->is_vtable_hooking_available || !hk->is_vtable_hooking_available() ||
        !hk->resolve_rtti_class || !hk->is_rtti_derived_from || !hk->hook_vtable_slot) {
        return 0;
    }

    size_t expected_slots = 3;
    size_t execute_slot = 2;
    if (bd->query_vtable_slot) {
        (void)bd->query_vtable_slot(sdk_.ctx(), "StoryVnCommandSeams.VnCommandExpectedSlots", &expected_slots);
        (void)bd->query_vtable_slot(sdk_.ctx(), "StoryVnCommandSeams.VnCommandExecuteSlot", &execute_slot);
    }

    size_t hooked = 0;
    for (const char* cls_name : kVnCommandClasses) {
        ArkRttiClassInfo info{};
        if (!hk->resolve_rtti_class(sdk_.ctx(), cls_name, &info) || !info.vtable_addr ||
            info.vfunc_count != expected_slots || execute_slot >= info.vfunc_count ||
            !hk->is_rtti_derived_from(sdk_.ctx(), cls_name, "VNScriptElement")) {
            continue;
        }
        auto** vt = reinterpret_cast<void**>(info.vtable_addr);
        void** slot_addr = &vt[execute_slot];
        auto reg = sdk_.hook_vtable(slot_addr, reinterpret_cast<void*>(&hooked_vn_command_execute), 100);
        if (reg) {
            g_vn_cmd_table.insert(info.vtable_addr,
                                  info.typeinfo_addr,
                                  reg.next_fn_slot(),
                                  reinterpret_cast<VnCmdExecuteFn>(reg.original_fn()),
                                  cls_name);
            vn_cmd_hooks_.push_back(std::move(reg));
            ++hooked;
        }
    }

    hooked_vn_cmd_count_ = static_cast<uint32_t>(hooked);
    if (hooked > 0) {
        log(ARK_LOG_INFO,
            "Hooked " + std::to_string(hooked) + "/17 native VNScript* command classes via C-ABI");
    }
    return hooked;
}

void StandaloneStoryExtension::uninstall_hooks() {
    story_select_hook_.reset();
    vn_init_hook_.reset();
    vn_script_hook_.reset();
    vn_cmd_hooks_.clear();
    hooked_vn_cmd_count_ = 0;
    g_vn_cmd_table.clear();
    g_next_story_select.store(nullptr, std::memory_order_release);
    g_next_vn_init.store(nullptr, std::memory_order_release);
    g_next_vn_script_load.store(nullptr, std::memory_order_release);
    installed_ = false;
}

void StandaloneStoryExtension::shutdown() {
    clear_browser_custom_overlay();
    clear_native_extensions();
    clear_playback_overlay();
    clear_playback_media();
    uninstall_hooks();

    std::vector<ArkLuaCallbackRef> to_release;
    {
        std::lock_guard lock(mutex_);
        for (const auto& [_, cmd] : commands_) {
            if (cmd.cb_ref != ARK_INVALID_LUA_CALLBACK_REF) to_release.push_back(cmd.cb_ref);
        }
        for (const auto& e : vn_interceptors_) {
            if (e.lua_cb != ARK_INVALID_LUA_CALLBACK_REF) to_release.push_back(e.lua_cb);
        }
        for (const auto& s : seg_subs_) {
            if (s.cb_ref != ARK_INVALID_LUA_CALLBACK_REF) to_release.push_back(s.cb_ref);
        }
        active_browser_ = nullptr;
        browser_root_ = kInvalidNodeHandle;
        active_vn_ = nullptr;
        vn_root_ = kInvalidNodeHandle;
        browser_ = {};
        playback_ = {};
        routes_.clear();
        acts_.clear();
        entries_.clear();
        commands_.clear();
        completed_cache_.clear();
        vn_interceptors_.clear();
        dialogue_overrides_.clear();
        vars_.clear();
        vn_live_art_handles_.clear();
        native_command_scene_ = nullptr;
        native_entry_id_.clear();
        native_cmd_counter_ = 0;
        next_segment_.reset();
        game_return_.reset();
        seg_subs_.clear();
    }

    if (sdk_.bound()) {
        if (sdk_.lua() && sdk_.lua()->lua_release_callback) {
            for (const auto ref : to_release) {
                sdk_.lua()->lua_release_callback(sdk_.ctx(), ref);
            }
        }
        unregister_story_lua_bridge(sdk_.ctx(), sdk_.lua());
    }
    subs_.clear();
    api_export_.reset();

    StandaloneStoryExtension* expected = this;
    g_ext.compare_exchange_strong(expected, nullptr, std::memory_order_acq_rel);
    gameplay_ = nullptr;
    ui_tree_ = nullptr;
    gfx_ = nullptr;
    live_art_ = nullptr;
    services_ = nullptr;
    sdk_.reset();
}

void StandaloneStoryExtension::on_scene_enter_cb(const ArkSceneEventInfo* ev, void* ud) {
    auto* self = static_cast<StandaloneStoryExtension*>(ud);
    if (!self || !ev || !ev->scene_name) return;
    const uint64_t handle = ev->root_node_handle;
    const std::string_view name(ev->scene_name);
    void* scene_key = self->scene_key_for_handle(handle);
    if (!scene_key) return;
    if (name == "SongSelectScene") self->cancel_unfinished_gameplay_return();
    if (name == "NormalGameResultScene") (void)self->on_gameplay_returned(handle);
    if (name == "StorySceneV2") self->attach_browser_scene(scene_key, handle);
    if (name == "VNScene") self->attach_vn_scene(scene_key, handle);
}

void StandaloneStoryExtension::on_scene_exit_cb(const ArkSceneEventInfo* ev, void* ud) {
    auto* self = static_cast<StandaloneStoryExtension*>(ud);
    if (!self || !ev || !ev->scene_name) return;
    const uint64_t handle = ev->root_node_handle;
    const std::string_view name(ev->scene_name);
    if (name == "StorySceneV2") {
        void* key = self->scene_key_for_handle(handle);
        {
            std::lock_guard lock(self->mutex_);
            if (self->browser_root_ == handle) key = self->active_browser_;
        }
        self->detach_browser_scene(key);
    } else if (name == "VNScene") {
        void* key = self->scene_key_for_handle(handle);
        {
            std::lock_guard lock(self->mutex_);
            if (self->vn_root_ == handle) key = self->active_vn_;
        }
        self->detach_vn_scene(key);
    } else if (name == "NormalGameResultScene" || name == "CourseGameResultScene" ||
               name == "WorldGameResultScene") {
        self->detach_results_scene(handle);
    }
}

void StandaloneStoryExtension::on_mod_unloaded_cb(const ArkModBinaryEvent* ev, void* ud) {
    auto* self = static_cast<StandaloneStoryExtension*>(ud);
    if (!self || !ev || !ev->payload_data || ev->type_tag != ARK_EVENT_TAG_MOD_UNLOADED ||
        ev->struct_size < sizeof(ArkModUnloadedEvent)) return;
    const auto* payload = static_cast<const ArkModUnloadedEvent*>(ev->payload_data);
    const std::string mod_id = read_fixed_cstr(payload->mod_id, sizeof(payload->mod_id));
    if (!mod_id.empty()) self->unregister_mod(mod_id);
}

void StandaloneStoryExtension::on_chart_ready_cb(const ArkModBinaryEvent* ev, void* ud) {
    auto* self = static_cast<StandaloneStoryExtension*>(ud);
    if (!self || !ev || !ev->payload_data || ev->type_tag != ARK_GAMEPLAY_TAG_CHART_READY ||
        ev->struct_size < sizeof(ArkGameplayChartReadyEvent)) return;
    const auto* payload = static_cast<const ArkGameplayChartReadyEvent*>(ev->payload_data);
    void* scene_token = payload->root_node_handle != kInvalidNodeHandle
                            ? reinterpret_cast<void*>(static_cast<uintptr_t>(payload->root_node_handle))
                            : reinterpret_cast<void*>(static_cast<uintptr_t>(1));
    const std::string song_id = read_fixed_cstr(payload->song_id, sizeof(payload->song_id));
    self->on_gameplay_enter(scene_token, song_id, payload->difficulty);
}

void StandaloneStoryExtension::on_gameplay_exit_cb(const ArkModBinaryEvent* ev, void* ud) {
    auto* self = static_cast<StandaloneStoryExtension*>(ud);
    if (!self || !ev || !ev->payload_data || ev->type_tag != ARK_GAMEPLAY_TAG_EXIT ||
        ev->struct_size < sizeof(ArkGameplayExitEvent)) return;
    const auto* payload = static_cast<const ArkGameplayExitEvent*>(ev->payload_data);
    if (!payload->has_final_state) return;
    void* scene_token = payload->root_node_handle != kInvalidNodeHandle
                            ? reinterpret_cast<void*>(static_cast<uintptr_t>(payload->root_node_handle))
                            : reinterpret_cast<void*>(static_cast<uintptr_t>(1));
    self->on_gameplay_exit(scene_token, payload->final_state.finished != 0);
}

std::vector<StorySegment> StandaloneStoryExtension::parse_vn_script(std::string_view script_text) {
    std::vector<StorySegment> segments;
    std::string cur_bg;
    std::string cur_bgm;
    std::string cur_chara;
    std::string cur_speaker;
    std::vector<StoryChoiceSpec> pending_choices;

    std::istringstream iss{std::string(script_text)};
    std::string raw_line;
    while (std::getline(iss, raw_line)) {
        const std::string line = trim_sv(raw_line);
        if (line.empty() || line.starts_with("#") || line.starts_with("//")) continue;

        if (line[0] == '@') {
            const auto tokens = split_ws(std::string_view(line).substr(1));
            if (tokens.empty()) continue;
            const std::string& cmd = tokens[0];
            const std::string rest = (line.size() > 1 + cmd.size())
                                         ? trim_sv(std::string_view(line).substr(1 + cmd.size()))
                                         : std::string{};
            if (cmd == "bg") {
                cur_bg = rest;
            } else if (cmd == "bgm") {
                cur_bgm = rest;
            } else if (cmd == "chara") {
                cur_chara = rest;
            } else if (cmd == "speaker") {
                cur_speaker = rest;
            } else if (cmd == "choice") {
                const auto parts = split_char(rest, '|');
                if (parts.size() >= 2) {
                    StoryChoiceSpec ch;
                    ch.id = parts[0];
                    ch.label = parts[1];
                    if (parts.size() >= 3 && !parts[2].empty()) {
                        if (parts[2].starts_with("song:")) {
                            const auto sp = split_char(std::string_view(parts[2]).substr(5), ':');
                            if (!sp.empty()) ch.launch_song_id = sp[0];
                            if (sp.size() >= 2) {
                                if (auto parsed = parse_story_index(sp[1])) ch.launch_difficulty = *parsed;
                            }
                        } else {
                            if (auto parsed = parse_story_index(parts[2])) ch.next_segment_index = *parsed;
                        }
                    }
                    if (!segments.empty()) {
                        segments.back().choices.push_back(std::move(ch));
                    } else {
                        pending_choices.push_back(std::move(ch));
                    }
                }
            } else {
                StorySegment seg;
                seg.index = static_cast<int32_t>(segments.size());
                seg.speaker = cur_speaker;
                seg.background = cur_bg;
                seg.bgm = cur_bgm;
                seg.character_sprite = cur_chara;
                seg.command = cmd;
                for (size_t i = 1; i < tokens.size(); ++i) {
                    seg.command_args.push_back(tokens[i]);
                }
                if (!pending_choices.empty()) {
                    seg.choices = std::move(pending_choices);
                    pending_choices.clear();
                }
                segments.push_back(std::move(seg));
            }
            continue;
        }

        StorySegment seg;
        seg.index = static_cast<int32_t>(segments.size());
        seg.background = cur_bg;
        seg.bgm = cur_bgm;
        seg.character_sprite = cur_chara;
        const size_t colon = line.find(':');
        if (colon != std::string::npos && colon > 0 && colon < 32 &&
            line.find(' ', 0) > colon) {
            seg.speaker = trim_sv(std::string_view(line).substr(0, colon));
            seg.text = trim_sv(std::string_view(line).substr(colon + 1));
            cur_speaker = seg.speaker;
        } else {
            seg.speaker = cur_speaker;
            seg.text = line;
        }
        if (!pending_choices.empty()) {
            seg.choices = std::move(pending_choices);
            pending_choices.clear();
        }
        segments.push_back(std::move(seg));
    }
    return segments;
}

uint64_t StandaloneStoryExtension::add_overlay_button(
    uint64_t parent, float x, float y, float width, float height, int32_t z,
    std::function<void()> action,
    std::vector<std::unique_ptr<ButtonAction>>& action_store) {
    if (!ui_tree_ || !ui_tree_->create_native_button_handle) return kInvalidNodeHandle;
    auto holder = std::make_unique<ButtonAction>();
    holder->fn = std::move(action);
    ButtonAction* raw_ptr = holder.get();
    const uint64_t button = ui_tree_->create_native_button_handle(
        kStoryOverlayOwner, parent,
        "img/1080/ark_mod_manager/btn_primary.png",
        "img/1080/ark_mod_manager/btn_primary_pressed.png",
        z, &on_overlay_button_click_trampoline, raw_ptr);
    if (button != kInvalidNodeHandle) {
        action_store.push_back(std::move(holder));
        if (ui_tree_->size_handle_sprite) (void)ui_tree_->size_handle_sprite(button, width, height);
        if (ui_tree_->set_handle_position) (void)ui_tree_->set_handle_position(button, x, y);
    }
    return button;
}

void StandaloneStoryExtension::clear_browser_custom_overlay() {
    if (ui_tree_ && ui_tree_->remove_handle_node) {
        for (const uint64_t h : browser_overlay_nodes_) {
            (void)ui_tree_->remove_handle_node(h);
        }
    }
    browser_overlay_nodes_.clear();
    browser_btn_actions_.clear();
}

void StandaloneStoryExtension::render_browser_custom_overlay() {
    clear_browser_custom_overlay();
    if (!ui_tree_ || !ui_tree_->create_label || !ui_tree_->set_handle_position || playback_state().active) return;
    const uint64_t root = browser_root_handle();
    if (root == kInvalidNodeHandle) return;

    struct BrowserRow { std::string label; std::string entry_id; };
    std::vector<BrowserRow> rows;
    for (const auto& route : list_routes()) {
        for (const auto& act : list_acts(route.id)) {
            for (const auto& entry : list_entries(act.id)) {
                const std::string title = entry.title.empty() ? entry.id : entry.title;
                const std::string chapter = act.title.empty() ? act.id : act.title;
                rows.push_back({chapter + " / " + title, entry.id});
            }
        }
    }
    if (rows.empty()) return;

    constexpr size_t kRowsPerPage = 5;
    browser_page_ = std::min(browser_page_, (rows.size() - 1) / kRowsPerPage);
    ArkUiVisibleRect vis{0.0f, 0.0f, 1280.0f, 720.0f};
    if (ui_tree_->get_visible_rect) (void)ui_tree_->get_visible_rect(&vis);
    const float width = std::clamp(vis.width * 0.31f, 220.0f, 420.0f);
    const float row_height = std::clamp(vis.height * 0.052f, 32.0f, 54.0f);
    const float x = vis.origin_x + width * 0.5f + 18.0f;
    const float top = vis.origin_y + vis.height * 0.84f;

    auto label = [&](std::string_view value, float lx, float ly) {
        const std::string s(value);
        const auto h = ui_tree_->create_label(kStoryOverlayOwner, root, s.c_str(), 0.72f, 823);
        if (h == kInvalidNodeHandle) return;
        (void)ui_tree_->set_handle_position(h, lx, ly);
        browser_overlay_nodes_.push_back(h);
    };
    auto button = [&](std::string_view value, float bx, float by, float bw, std::function<void()> click) {
        const auto h = add_overlay_button(root, bx, by, bw, row_height, 822, std::move(click), browser_btn_actions_);
        if (h != kInvalidNodeHandle) browser_overlay_nodes_.push_back(h);
        label(value, bx, by);
    };

    label("Custom stories", x, top);
    const size_t first = browser_page_ * kRowsPerPage;
    for (size_t i = first; i < std::min(first + kRowsPerPage, rows.size()); ++i) {
        auto& row = rows[i];
        const float y = top - row_height * static_cast<float>(i - first + 1);
        if (!is_entry_unlocked(row.entry_id)) {
            label("Locked: " + row.label, x, y);
            continue;
        }
        if (is_entry_completed(row.entry_id)) row.label += " (complete)";
        button(row.label, x, y, width, [this, id = row.entry_id] {
            std::string error;
            if (!start_entry(id, &error)) log(ARK_LOG_WARN, error);
        });
    }
    const float nav_y = top - row_height * static_cast<float>(kRowsPerPage + 1);
    if (browser_page_ > 0) {
        button("Previous", x - width * 0.25f, nav_y, width * 0.44f, [this] {
            if (browser_page_ > 0) --browser_page_;
            render_browser_custom_overlay();
        });
    }
    if (first + kRowsPerPage < rows.size()) {
        button("Next", x + width * 0.25f, nav_y, width * 0.44f, [this] {
            ++browser_page_;
            render_browser_custom_overlay();
        });
    }
}

uint64_t StandaloneStoryExtension::playback_parent() const {
    if (results_root_ != kInvalidNodeHandle) return results_root_;
    std::lock_guard lock(mutex_);
    return browser_root_;
}

void StandaloneStoryExtension::clear_playback_overlay() {
    if (ui_tree_ && ui_tree_->remove_handle_node) {
        for (const auto node : playback_overlay_nodes_) (void)ui_tree_->remove_handle_node(node);
    }
    playback_overlay_nodes_.clear();
    playback_btn_actions_.clear();
}

void StandaloneStoryExtension::clear_playback_media() {
    std::unordered_map<std::string, uint64_t> art;
    {
        std::lock_guard lock(mutex_);
        art.swap(vn_live_art_handles_);
    }
    if (const auto* la = live_art_api(); la && la->destroy_instance) {
        for (const auto& [_, handle] : art) (void)la->destroy_instance(kStoryOverlayOwner, handle);
    }
    if (ui_tree_ && ui_tree_->remove_handle_node && video_node_ != kInvalidNodeHandle) {
        (void)ui_tree_->remove_handle_node(video_node_);
    }
    video_node_ = kInvalidNodeHandle;
    if (services_ && services_->audio_stop_sfx_file && !story_bgm_.empty()) {
        (void)services_->audio_stop_sfx_file(story_bgm_.c_str());
    }
    story_bgm_.clear();
    story_shader_.clear();
}

void StandaloneStoryExtension::render_playback_overlay(const StoryPlaybackState& snap) {
    clear_playback_overlay();
    if (!ui_tree_) return;
    if (!snap.active) {
        clear_playback_media();
        render_browser_custom_overlay();
        return;
    }
    const uint64_t parent = playback_parent();
    if (parent == kInvalidNodeHandle) return;
    clear_browser_custom_overlay();

    ArkUiVisibleRect vis{0.0f, 0.0f, 1280.0f, 720.0f};
    if (ui_tree_->get_visible_rect) (void)ui_tree_->get_visible_rect(&vis);
    const float x = vis.origin_x + vis.width * 0.5f;
    const float y = vis.origin_y + vis.height * 0.17f;
    const float width = vis.width * 0.82f;
    const float row = vis.height * 0.058f;

    auto position = [&](uint64_t node, float px, float py) {
        if (node == kInvalidNodeHandle) return;
        if (ui_tree_->set_handle_position) (void)ui_tree_->set_handle_position(node, px, py);
        playback_overlay_nodes_.push_back(node);
    };
    auto label = [&](std::string_view value, float lx, float ly, float scale) {
        if (!ui_tree_->create_label) return;
        const std::string s(value);
        position(ui_tree_->create_label(kStoryOverlayOwner, parent, s.c_str(), scale, 916), lx, ly);
    };
    auto button = [&](std::string_view value, float bx, float by, float bw, std::function<void()> click) {
        position(add_overlay_button(parent, bx, by, bw, row, 915, std::move(click), playback_btn_actions_), bx, by);
        label(value, bx, by, 0.8f);
    };

    if (!snap.background.empty() && ui_tree_->create_sprite_handle) {
        const auto bg = ui_tree_->create_sprite_handle(kStoryOverlayOwner, parent, snap.background.c_str(), 890);
        if (bg != kInvalidNodeHandle) {
            if (ui_tree_->size_handle_sprite) (void)ui_tree_->size_handle_sprite(bg, vis.width, vis.height);
            if (gfx_ && gfx_->apply_shader_to_handle && !story_shader_.empty()) {
                (void)gfx_->apply_shader_to_handle(bg, story_shader_.c_str());
            }
            position(bg, x, vis.origin_y + vis.height * 0.5f);
        }
    }
    if (!snap.character_sprite.empty() && ui_tree_->create_sprite_handle) {
        position(ui_tree_->create_sprite_handle(kStoryOverlayOwner, parent, snap.character_sprite.c_str(), 895),
                 x, vis.origin_y + vis.height * 0.56f);
    }
    if (ui_tree_->create_draw_node && ui_tree_->draw_solid_rect) {
        const auto panel = ui_tree_->create_draw_node(kStoryOverlayOwner, parent, 910);
        if (panel != kInvalidNodeHandle) {
            (void)ui_tree_->draw_solid_rect(panel, x - width * 0.5f, y - row, width, row * 3.2f, 14, 18, 36, 238);
            playback_overlay_nodes_.push_back(panel);
        }
    }
    if (!snap.speaker.empty()) label(snap.speaker, x, y + row * 1.65f, 0.85f);
    if (!snap.text.empty()) label(snap.text, x, y + row * 0.68f, 0.95f);
    button("Close", x - width * 0.35f, y - row * 0.32f, width * 0.23f, [this] { stop_playback(); });
    if (snap.choices.empty()) {
        button("Continue", x + width * 0.35f, y - row * 0.32f, width * 0.23f, [this] {
            std::string error;
            if (!advance_segment(&error)) log(ARK_LOG_WARN, error);
        });
    } else {
        const float choice_step = std::min(row * 1.25f,
            vis.height * 0.53f / static_cast<float>(snap.choices.size()));
        for (size_t i = 0; i < snap.choices.size(); ++i) {
            const auto& choice = snap.choices[i];
            button(choice.label, x, y + row * 2.4f + choice_step * static_cast<float>(i + 1), width * 0.55f,
                   [this, id = choice.id] {
                       std::string error;
                       if (!choose_branch(id, &error)) log(ARK_LOG_WARN, error);
                   });
        }
    }

    if (services_ && services_->audio_stop_sfx_file && services_->audio_play_sfx_file && snap.bgm != story_bgm_) {
        const auto previous = std::exchange(story_bgm_, {});
        if (!previous.empty()) (void)services_->audio_stop_sfx_file(previous.c_str());
        if (!snap.bgm.empty() && services_->audio_play_sfx_file(snap.bgm.c_str(), true, 1.0f)) {
            story_bgm_ = snap.bgm;
        }
    }
}

void StandaloneStoryExtension::attach_browser_scene(void* scene_ptr, uint64_t root_handle) {
    {
        std::lock_guard lock(mutex_);
        active_browser_ = scene_ptr;
        browser_root_ = root_handle;
        browser_.active = (scene_ptr != nullptr);
    }
    if (!scene_ptr) return;
    cancel_unfinished_gameplay_return();
    const auto snap = playback_state();
    if (snap.active) render_playback_overlay(snap);
    else render_browser_custom_overlay();
}

void StandaloneStoryExtension::detach_browser_scene(void* scene_ptr) {
    {
        std::lock_guard lock(mutex_);
        if (scene_ptr && active_browser_ != scene_ptr) return;
        active_browser_ = nullptr;
        browser_root_ = kInvalidNodeHandle;
        browser_.active = false;
    }
    clear_browser_custom_overlay();
    clear_story_graph_overlay();
    if (results_root_ == kInvalidNodeHandle) {
        clear_playback_overlay();
        clear_playback_media();
    }
}

bool StandaloneStoryExtension::is_browser_active() const {
    std::lock_guard lock(mutex_);
    return active_browser_ != nullptr;
}

uint64_t StandaloneStoryExtension::browser_root_handle() const {
    std::lock_guard lock(mutex_);
    return browser_root_;
}

void StandaloneStoryExtension::attach_vn_scene(void* scene_ptr, uint64_t root_handle) {
    std::lock_guard lock(mutex_);
    active_vn_ = scene_ptr;
    vn_root_ = root_handle;
    playback_.native_vn_active = (scene_ptr != nullptr);
    if (native_command_scene_ != scene_ptr) {
        native_command_scene_ = scene_ptr;
        native_cmd_counter_ = 0;
        native_entry_id_.clear();
    }
}

void StandaloneStoryExtension::detach_vn_scene(void* scene_ptr) {
    std::lock_guard lock(mutex_);
    if (scene_ptr && active_vn_ != scene_ptr) return;
    active_vn_ = nullptr;
    vn_root_ = kInvalidNodeHandle;
    playback_.native_vn_active = false;
    if (!scene_ptr || native_command_scene_ == scene_ptr) {
        native_command_scene_ = nullptr;
        native_entry_id_.clear();
    }
}

bool StandaloneStoryExtension::is_vn_active() const {
    std::lock_guard lock(mutex_);
    return active_vn_ != nullptr || playback_.active;
}

uint64_t StandaloneStoryExtension::vn_root_handle() const {
    std::lock_guard lock(mutex_);
    return vn_root_;
}

bool StandaloneStoryExtension::register_route(StoryRouteSpec spec, std::string* out_error) {
    if (spec.id.empty() || spec.owner_mod_id.empty()) {
        if (out_error) *out_error = "story route requires non-empty id and owner_mod_id";
        return false;
    }
    if (spec.id.starts_with("ark:")) {
        if (out_error) *out_error = "cannot overwrite built-in story route namespace 'ark:'";
        return false;
    }
    {
        std::lock_guard lock(mutex_);
        routes_[spec.id] = spec;
    }
    if (services_ && services_->registry_register_descriptor) {
        const std::string reg_id = spec.id.find(':') != std::string::npos
                                       ? spec.id
                                       : (spec.owner_mod_id + ":" + spec.id);
        ArkRegistryDescriptorSpec desc{};
        desc.description = spec.title.c_str();
        desc.access_tier = 0;
        (void)services_->registry_register_descriptor(
            spec.owner_mod_id.c_str(), "story_route", reg_id.c_str(), &desc, true, nullptr, 0);
    }
    return true;
}

bool StandaloneStoryExtension::register_act(StoryActSpec spec, std::string* out_error) {
    if (spec.id.empty() || spec.route_id.empty() || spec.owner_mod_id.empty()) {
        if (out_error) *out_error = "story act requires non-empty id, route_id, and owner_mod_id";
        return false;
    }
    std::lock_guard lock(mutex_);
    if (routes_.find(spec.route_id) == routes_.end()) {
        if (out_error) *out_error = "unknown story route_id: " + spec.route_id;
        return false;
    }
    acts_[spec.id] = std::move(spec);
    return true;
}

bool StandaloneStoryExtension::register_entry(StoryEntrySpec spec, std::string* out_error) {
    if (spec.id.empty() || spec.act_id.empty() || spec.owner_mod_id.empty()) {
        if (out_error) *out_error = "story entry requires non-empty id, act_id, and owner_mod_id";
        return false;
    }
    if (spec.segments.empty() && !spec.script_text.empty()) {
        spec.segments = parse_vn_script(spec.script_text);
    }
    {
        std::lock_guard lock(mutex_);
        auto act_it = acts_.find(spec.act_id);
        if (act_it == acts_.end()) {
            if (out_error) *out_error = "unknown story act_id: " + spec.act_id;
            return false;
        }
        if (spec.route_id.empty()) spec.route_id = act_it->second.route_id;
        entries_[spec.id] = spec;
    }
    if (services_ && services_->registry_register_descriptor) {
        const std::string reg_id = spec.id.find(':') != std::string::npos
                                       ? spec.id
                                       : (spec.owner_mod_id + ":" + spec.id);
        const std::array<ArkRegistryAttrPair, 2> attrs = {{
            {"act_id", spec.act_id.c_str()},
            {"route_id", spec.route_id.c_str()},
        }};
        ArkRegistryDescriptorSpec desc{};
        desc.description = spec.title.c_str();
        desc.access_tier = 0;
        desc.attributes = attrs.data();
        desc.attribute_count = attrs.size();
        (void)services_->registry_register_descriptor(
            spec.owner_mod_id.c_str(), "story_entry", reg_id.c_str(), &desc, true, nullptr, 0);
    }
    return true;
}

bool StandaloneStoryExtension::register_lua_command(std::string mod_id,
                                                    std::string command_name,
                                                    ArkLuaCallbackRef cb_ref,
                                                    std::string* out_error) {
    if (mod_id.empty() || command_name.empty() || cb_ref == ARK_INVALID_LUA_CALLBACK_REF) {
        if (out_error) *out_error = "story command requires mod_id, command_name, and handler";
        return false;
    }
    ArkLuaCallbackRef old_ref = ARK_INVALID_LUA_CALLBACK_REF;
    {
        std::lock_guard lock(mutex_);
        if (auto it = commands_.find(command_name); it != commands_.end()) {
            old_ref = it->second.cb_ref;
        }
        commands_[command_name] = RegisteredLuaCommand{mod_id, cb_ref};
    }
    if (old_ref != ARK_INVALID_LUA_CALLBACK_REF && sdk_.bound() && sdk_.lua() && sdk_.lua()->lua_release_callback) {
        sdk_.lua()->lua_release_callback(sdk_.ctx(), old_ref);
    }
    if (services_ && services_->registry_register_descriptor) {
        const std::string reg_id = mod_id + ":" + command_name;
        const std::string desc_str = "Custom VNScript @" + command_name + " command";
        ArkRegistryDescriptorSpec desc{};
        desc.description = desc_str.c_str();
        desc.access_tier = 0;
        (void)services_->registry_register_descriptor(
            mod_id.c_str(), "story_command", reg_id.c_str(), &desc, true, nullptr, 0);
    }
    return true;
}

uint64_t StandaloneStoryExtension::register_native_vn_command_interceptor_c(
    std::string mod_id, std::string command_filter, ArkNativeVnCommandFn cb, void* user_data) {
    if (mod_id.empty() || !cb) return 0;
    std::lock_guard lock(mutex_);
    const uint64_t id = next_sub_id_++;
    vn_interceptors_.push_back(NativeVnInterceptorEntry{
        id, std::move(mod_id), command_filter.empty() ? "*" : std::move(command_filter),
        cb, user_data, ARK_INVALID_LUA_CALLBACK_REF
    });
    return id;
}

uint64_t StandaloneStoryExtension::register_native_vn_command_interceptor_lua(
    std::string mod_id, std::string command_filter, ArkLuaCallbackRef cb_ref) {
    if (mod_id.empty() || cb_ref == ARK_INVALID_LUA_CALLBACK_REF) return 0;
    std::lock_guard lock(mutex_);
    const uint64_t id = next_sub_id_++;
    vn_interceptors_.push_back(NativeVnInterceptorEntry{
        id, std::move(mod_id), command_filter.empty() ? "*" : std::move(command_filter),
        nullptr, nullptr, cb_ref
    });
    return id;
}

bool StandaloneStoryExtension::unregister_native_vn_command_interceptor(uint64_t handle, std::string_view mod_id) {
    if (handle == 0) return false;
    std::vector<ArkLuaCallbackRef> to_release;
    bool removed = false;
    {
        std::lock_guard lock(mutex_);
        const size_t before = vn_interceptors_.size();
        for (auto it = vn_interceptors_.begin(); it != vn_interceptors_.end();) {
            if (it->id == handle && (mod_id.empty() || it->mod_id == mod_id)) {
                if (it->lua_cb != ARK_INVALID_LUA_CALLBACK_REF) to_release.push_back(it->lua_cb);
                it = vn_interceptors_.erase(it);
            } else {
                ++it;
            }
        }
        removed = (vn_interceptors_.size() != before);
    }
    if (sdk_.bound() && sdk_.lua() && sdk_.lua()->lua_release_callback) {
        for (const auto ref : to_release) sdk_.lua()->lua_release_callback(sdk_.ctx(), ref);
    }
    return removed;
}

bool StandaloneStoryExtension::register_dialogue_override(std::string mod_id,
                                                          std::string match_key,
                                                          std::string replacement_utf8) {
    if (mod_id.empty() || match_key.empty()) return false;
    std::lock_guard lock(mutex_);
    auto& overrides = dialogue_overrides_[std::move(match_key)];
    std::erase_if(overrides, [&](const auto& entry) { return entry.mod_id == mod_id; });
    overrides.push_back({std::move(mod_id), std::move(replacement_utf8)});
    return true;
}

bool StandaloneStoryExtension::set_var(std::string_view key, std::string_view value) {
    if (key.empty()) return false;
    std::lock_guard lock(mutex_);
    if (services_ && services_->storage_set_string && services_->storage_save) {
        const std::string k(key);
        const std::string v(value);
        const auto previous = storage_get_str(kStoryVarsBucket, key);
        if (!services_->storage_set_string(kStoryVarsBucket, k.c_str(), v.c_str())) return false;
        if (!services_->storage_save(kStoryVarsBucket)) {
            if (previous) {
                (void)services_->storage_set_string(kStoryVarsBucket, k.c_str(), previous->c_str());
            } else if (services_->storage_remove_key) {
                (void)services_->storage_remove_key(kStoryVarsBucket, k.c_str());
            }
            return false;
        }
    }
    vars_[std::string(key)] = std::string(value);
    return true;
}

std::optional<std::string> StandaloneStoryExtension::get_var(std::string_view key) const {
    if (key.empty()) return std::nullopt;
    {
        std::lock_guard lock(mutex_);
        if (auto it = vars_.find(std::string(key)); it != vars_.end()) {
            return it->second;
        }
    }
    return storage_get_str(kStoryVarsBucket, key);
}

std::unordered_map<std::string, std::string> StandaloneStoryExtension::list_vars() const {
    std::unordered_map<std::string, std::string> merged;
    if (services_ && services_->storage_list_entries) {
        auto visitor = [](const char* k, const char* v, void* ud) -> bool {
            auto* m = static_cast<std::unordered_map<std::string, std::string>*>(ud);
            if (k && v) (*m)[k] = v;
            return true;
        };
        (void)services_->storage_list_entries(kStoryVarsBucket, visitor, &merged);
    }
    std::lock_guard lock(mutex_);
    for (const auto& [k, v] : vars_) {
        merged[k] = v;
    }
    return merged;
}

bool StandaloneStoryExtension::eval_condition(std::string_view expr) const {
    const std::string s = trim_sv(expr);
    if (s.empty()) return false;
    if (const size_t eq = s.find("=="); eq != std::string::npos) {
        const std::string lhs = trim_sv(std::string_view(s).substr(0, eq));
        const std::string rhs = trim_sv(std::string_view(s).substr(eq + 2));
        return get_var(lhs).value_or("") == rhs;
    }
    if (const size_t ne = s.find("!="); ne != std::string::npos) {
        const std::string lhs = trim_sv(std::string_view(s).substr(0, ne));
        const std::string rhs = trim_sv(std::string_view(s).substr(ne + 2));
        return get_var(lhs).value_or("") != rhs;
    }
    if (s[0] == '!') {
        const std::string key = trim_sv(std::string_view(s).substr(1));
        const std::string val = get_var(key).value_or("");
        return val.empty() || val == "0" || val == "false";
    }
    const std::string val = get_var(s).value_or("");
    return !val.empty() && val != "0" && val != "false";
}

bool StandaloneStoryExtension::set_post_game_return(std::string_view entry_id, int32_t segment_index) {
    std::lock_guard lock(mutex_);
    const auto entry = entries_.find(std::string(entry_id));
    if (entry == entries_.end() || segment_index < 0 ||
        static_cast<size_t>(segment_index) >= std::max<size_t>(1, entry->second.segments.size())) {
        return false;
    }
    StoryGameReturn route;
    route.entry_id = entry->first;
    route.segment = segment_index;
    game_return_ = std::move(route);
    return true;
}

void StandaloneStoryExtension::clear_post_game_return() {
    std::lock_guard lock(mutex_);
    game_return_.reset();
}

bool StandaloneStoryExtension::launch_story_song(std::string_view song_id, int32_t difficulty, std::string* out_error) {
    {
        std::lock_guard lock(mutex_);
        if (auto& pending = game_return_) {
            pending->song_id = std::string(song_id);
            pending->difficulty = std::clamp(difficulty, 0, 4);
        }
    }
    if (!gameplay_ || (!gameplay_->launch_song_ex && !gameplay_->launch_song)) {
        clear_post_game_return();
        if (out_error) *out_error = "Song launch is unavailable";
        return false;
    }
    const std::string sid(song_id);
    bool launched = false;
    if (gameplay_->launch_song_ex) {
        ArkPlayLaunchOptions opts{};
        opts.game_mode = 0;
        char err_buf[256]{};
        launched = gameplay_->launch_song_ex(sid.c_str(), difficulty, &opts, err_buf, sizeof(err_buf));
        if (!launched && out_error && err_buf[0] != '\0') *out_error = err_buf;
    } else {
        launched = gameplay_->launch_song(sid.c_str(), difficulty, 0);
    }
    if (!launched) {
        clear_post_game_return();
        if (out_error && out_error->empty()) *out_error = "Failed to launch story song";
        return false;
    }
    return true;
}

void StandaloneStoryExtension::on_gameplay_enter(void* scene, std::string_view song_id, int32_t difficulty) {
    std::lock_guard lock(mutex_);
    auto& pending = game_return_;
    if (!pending || !scene || song_id.empty()) return;
    if (!pending->song_id.empty() &&
        (pending->song_id != song_id || pending->difficulty != difficulty)) {
        pending.reset();
        return;
    }
    pending->song_id = std::string(song_id);
    pending->difficulty = difficulty;
    pending->scene = scene;
    pending->finished = false;
}

void StandaloneStoryExtension::on_gameplay_exit(void* scene, bool finished) {
    std::lock_guard lock(mutex_);
    if (auto& pending = game_return_; scene && pending && pending->scene == scene) {
        pending->finished = finished;
    }
}

void StandaloneStoryExtension::cancel_unfinished_gameplay_return() {
    std::lock_guard lock(mutex_);
    auto& pending = game_return_;
    if (pending && pending->scene && !pending->finished) pending.reset();
}

bool StandaloneStoryExtension::on_gameplay_returned(uint64_t results_root) {
    std::optional<StoryGameReturn> route;
    {
        std::lock_guard lock(mutex_);
        auto& pending = game_return_;
        if (!pending || !pending->finished) return false;
        route.swap(pending);
    }

    results_root_ = results_root;
    std::string error;
    if (start_entry_at(route->entry_id, route->segment, &error)) return true;
    results_root_ = kInvalidNodeHandle;
    log(ARK_LOG_WARN, error);
    return false;
}

void StandaloneStoryExtension::detach_results_scene(uint64_t root) {
    if (root == kInvalidNodeHandle || results_root_ != root) return;
    results_root_ = kInvalidNodeHandle;
    clear_playback_overlay();
    clear_playback_media();
    {
        std::lock_guard lock(mutex_);
        playback_.active = false;
        playback_.waiting_choice = false;
        next_segment_.reset();
    }
    render_browser_custom_overlay();
}

ArkStoryVnStatus StandaloneStoryExtension::native_vn_status() const {
    std::lock_guard lock(mutex_);
    ArkStoryVnStatus st{};
    st.story_hooks_installed = installed_;
    st.hooked_vn_command_classes = hooked_vn_cmd_count_;
    st.browser_active = (active_browser_ != nullptr);
    st.native_vn_active = playback_.native_vn_active;
    st.custom_routes = static_cast<uint32_t>(routes_.size());
    st.custom_acts = static_cast<uint32_t>(acts_.size());
    st.custom_entries = static_cast<uint32_t>(entries_.size());
    for (const auto& [_, overrides] : dialogue_overrides_) {
        st.dialogue_overrides += static_cast<uint32_t>(overrides.size());
    }
    st.vn_interceptors = static_cast<uint32_t>(vn_interceptors_.size());
    st.variables_count = static_cast<uint32_t>(vars_.size());
    return st;
}

void StandaloneStoryExtension::unregister_mod(std::string_view mod_id) {
    if (mod_id.empty()) return;
    bool stopped = false;
    std::vector<ArkLuaCallbackRef> to_release;
    {
        std::lock_guard lock(mutex_);
        auto erase_map = [&](auto& m) {
            for (auto it = m.begin(); it != m.end();) {
                if (it->second.owner_mod_id == mod_id) it = m.erase(it);
                else ++it;
            }
        };
        erase_map(routes_);
        erase_map(acts_);
        erase_map(entries_);
        for (auto it = commands_.begin(); it != commands_.end();) {
            if (it->second.mod_id == mod_id) {
                if (it->second.cb_ref != ARK_INVALID_LUA_CALLBACK_REF) to_release.push_back(it->second.cb_ref);
                it = commands_.erase(it);
            } else {
                ++it;
            }
        }
        for (auto& [_, overrides] : dialogue_overrides_) {
            std::erase_if(overrides, [&](const auto& entry) { return entry.mod_id == mod_id; });
        }
        std::erase_if(dialogue_overrides_, [](const auto& entry) { return entry.second.empty(); });
        for (auto it = vn_interceptors_.begin(); it != vn_interceptors_.end();) {
            if (it->mod_id == mod_id) {
                if (it->lua_cb != ARK_INVALID_LUA_CALLBACK_REF) to_release.push_back(it->lua_cb);
                it = vn_interceptors_.erase(it);
            } else {
                ++it;
            }
        }
        for (auto it = seg_subs_.begin(); it != seg_subs_.end();) {
            if (it->mod_id == mod_id) {
                if (it->cb_ref != ARK_INVALID_LUA_CALLBACK_REF) to_release.push_back(it->cb_ref);
                it = seg_subs_.erase(it);
            } else {
                ++it;
            }
        }
        stopped = playback_.active && !entries_.contains(playback_.entry_id);
        if (game_return_ && !entries_.contains(game_return_->entry_id)) {
            game_return_.reset();
        }
    }
    if (sdk_.bound() && sdk_.lua() && sdk_.lua()->lua_release_callback) {
        for (const auto ref : to_release) sdk_.lua()->lua_release_callback(sdk_.ctx(), ref);
    }
    cleanup_native_extensions_for_mod(mod_id);
    if (stopped) stop_playback();
    else render_browser_custom_overlay();
}

std::vector<StoryRouteSpec> StandaloneStoryExtension::list_routes() const {
    std::lock_guard lock(mutex_);
    std::vector<StoryRouteSpec> out;
    out.reserve(routes_.size());
    for (const auto& [_, r] : routes_) out.push_back(r);
    std::sort(out.begin(), out.end(), [](const auto& a, const auto& b) {
        if (a.order != b.order) return a.order < b.order;
        return a.id < b.id;
    });
    return out;
}

std::vector<StoryActSpec> StandaloneStoryExtension::list_acts(std::string_view route_id) const {
    std::lock_guard lock(mutex_);
    std::vector<StoryActSpec> out;
    for (const auto& [_, a] : acts_) {
        if (!route_id.empty() && a.route_id != route_id) continue;
        out.push_back(a);
    }
    std::sort(out.begin(), out.end(), [](const auto& a, const auto& b) {
        if (a.order != b.order) return a.order < b.order;
        return a.id < b.id;
    });
    return out;
}

std::vector<StoryEntrySpec> StandaloneStoryExtension::list_entries(std::string_view act_id) const {
    std::lock_guard lock(mutex_);
    std::vector<StoryEntrySpec> out;
    for (const auto& [_, e] : entries_) {
        if (!act_id.empty() && e.act_id != act_id) continue;
        out.push_back(e);
    }
    std::sort(out.begin(), out.end(), [](const auto& a, const auto& b) { return a.id < b.id; });
    return out;
}

std::optional<StoryEntrySpec> StandaloneStoryExtension::get_entry(std::string_view entry_id) const {
    std::lock_guard lock(mutex_);
    auto it = entries_.find(std::string(entry_id));
    if (it == entries_.end()) return std::nullopt;
    return it->second;
}

bool StandaloneStoryExtension::is_entry_completed(std::string_view entry_id) const {
    {
        std::lock_guard lock(mutex_);
        if (completed_cache_.count(std::string(entry_id)) > 0) return true;
    }
    if (services_ && services_->storage_get_bool) {
        const std::string key = progress_storage_key(entry_id);
        bool val = false;
        if (services_->storage_get_bool(kStoryProgressBucket, key.c_str(), &val)) return val;
    }
    return false;
}

bool StandaloneStoryExtension::mark_entry_completed(std::string_view entry_id, bool completed, std::string* out_error) {
    {
        std::lock_guard lock(mutex_);
        if (entries_.find(std::string(entry_id)) == entries_.end()) {
            if (out_error) {
                *out_error = "Story entry '" + std::string(entry_id) +
                             "' is not a registered custom story entry (official story mutation prohibited)";
            }
            return false;
        }
        if (completed) completed_cache_.insert(std::string(entry_id));
        else completed_cache_.erase(std::string(entry_id));
    }
    if (services_ && services_->storage_set_bool && services_->storage_save) {
        const std::string key = progress_storage_key(entry_id);
        (void)services_->storage_set_bool(kStoryProgressBucket, key.c_str(), completed);
        (void)services_->storage_save(kStoryProgressBucket);
    }
    return true;
}

bool StandaloneStoryExtension::is_entry_unlocked(std::string_view entry_id, std::string* out_missing_prereq) const {
    std::vector<std::string> prereqs;
    {
        std::lock_guard lock(mutex_);
        auto it = entries_.find(std::string(entry_id));
        if (it == entries_.end()) {
            if (out_missing_prereq) *out_missing_prereq = "unregistered story entry";
            return false;
        }
        prereqs = it->second.prerequisites;
    }
    for (const auto& pre : prereqs) {
        if (!is_entry_completed(pre)) {
            if (out_missing_prereq) *out_missing_prereq = pre;
            return false;
        }
    }
    return true;
}

bool StandaloneStoryExtension::select_route(std::string_view route_id) {
    std::lock_guard lock(mutex_);
    if (routes_.find(std::string(route_id)) == routes_.end()) return false;
    browser_.route_id = std::string(route_id);
    return true;
}

bool StandaloneStoryExtension::select_act(std::string_view act_id) {
    std::lock_guard lock(mutex_);
    auto it = acts_.find(std::string(act_id));
    if (it == acts_.end()) return false;
    browser_.act_id = std::string(act_id);
    browser_.route_id = it->second.route_id;
    return true;
}

bool StandaloneStoryExtension::select_entry(std::string_view entry_id) {
    std::lock_guard lock(mutex_);
    auto it = entries_.find(std::string(entry_id));
    if (it == entries_.end()) return false;
    browser_.entry_id = std::string(entry_id);
    browser_.act_id = it->second.act_id;
    browser_.route_id = it->second.route_id;
    return true;
}

StoryBrowserState StandaloneStoryExtension::browser_state() const {
    std::lock_guard lock(mutex_);
    return browser_;
}

bool StandaloneStoryExtension::apply_segment_locked(const StoryEntrySpec& entry, int32_t seg_index, std::string* out_error) {
    if (seg_index < 0 || static_cast<size_t>(seg_index) >= entry.segments.size()) {
        if (out_error) *out_error = "segment index out of range";
        return false;
    }
    const auto& seg = entry.segments[static_cast<size_t>(seg_index)];
    playback_.active = true;
    playback_.entry_id = entry.id;
    playback_.segment_index = seg_index;
    playback_.segment_count = static_cast<int32_t>(entry.segments.size());
    playback_.speaker = seg.speaker;
    playback_.text = seg.text;
    playback_.background = seg.background;
    playback_.bgm = seg.bgm;
    playback_.character_sprite = seg.character_sprite;
    playback_.choices = seg.choices;
    playback_.waiting_choice = !seg.choices.empty();
    playback_.completed = false;
    return true;
}

bool StandaloneStoryExtension::execute_builtin_command(const StoryEntrySpec& entry,
                                                       const StorySegment& seg,
                                                       StoryPlaybackState& snap,
                                                       std::string* out_error) {
    const auto& args = seg.command_args;
    if (seg.command == "play" && !args.empty()) {
        const int32_t difficulty = args.size() >= 2 ? parse_story_index(args[1]).value_or(2) : 2;
        const int32_t return_index = args.size() >= 4 ? parse_story_index(args[3]).value_or(-1) : 0;
        if (args.size() >= 3 && !set_post_game_return(args[2], return_index)) {
            if (out_error) *out_error = "Invalid story return entry or segment";
            return false;
        }
        if (!launch_story_song(args[0], difficulty, out_error)) return false;
        if (args.size() >= 3) {
            std::lock_guard lock(mutex_);
            playback_.active = false;
            playback_.waiting_choice = false;
            snap = playback_;
        }
    } else if (seg.command == "set" && args.size() >= 2) {
        std::string value = args[1];
        for (size_t i = 2; i < args.size(); ++i) value += " " + args[i];
        if (!set_var(args[0], value)) {
            if (out_error) *out_error = "Failed to save story variable: " + args[0];
            return false;
        }
    } else if (seg.command == "if" && args.size() >= 3 && args[args.size() - 2] == "goto") {
        std::string expression = args.front();
        for (size_t i = 1; i + 2 < args.size(); ++i) expression += " " + args[i];
        if (eval_condition(expression)) {
            const auto target = parse_story_index(args.back());
            if (!target || *target < 0 || static_cast<size_t>(*target) >= entry.segments.size()) {
                if (out_error) *out_error = "Story conditional target is out of range";
                return false;
            }
            std::lock_guard lock(mutex_);
            next_segment_ = *target;
        }
    } else if (seg.command == "live_art" && args.size() >= 2) {
        const auto* la = live_art_api();
        if (!la) return true;
        const auto& operation = args[0];
        const auto& id = args[1];
        uint64_t current = 0;
        {
            std::lock_guard lock(mutex_);
            if (auto it = vn_live_art_handles_.find(id); it != vn_live_art_handles_.end()) {
                current = it->second;
                if (operation == "destroy") vn_live_art_handles_.erase(it);
            }
        }
        if (operation == "show" && ui_tree_ && args.size() >= 3 && la->spawn_layered) {
            const auto parent = playback_parent();
            if (parent == kInvalidNodeHandle) return true;
            ArkUiVisibleRect vis{0.0f, 0.0f, 1280.0f, 720.0f};
            if (ui_tree_->get_visible_rect) (void)ui_tree_->get_visible_rect(&vis);

            ArkLiveArtSimplePart part{};
            part.id = "body";
            part.texture = args[2].c_str();
            part.breath_amp_y = 4.0f;

            std::vector<ArkLiveArtSimpleExpr> exprs;
            for (size_t i = 3; i + 1 < args.size(); i += 2) {
                ArkLiveArtSimpleExpr ex{};
                ex.name = args[i].c_str();
                ex.part_id = "body";
                ex.texture = args[i + 1].c_str();
                exprs.push_back(ex);
            }

            ArkLiveArtSimpleSpawnSpec spec{};
            spec.x = vis.origin_x + vis.width * 0.5f;
            spec.y = vis.origin_y + vis.height * 0.56f;
            spec.scale_x = 1.0f;
            spec.scale_y = 1.0f;
            spec.z_order = 896;
            spec.parts = &part;
            spec.part_count = 1;
            spec.expressions = exprs.empty() ? nullptr : exprs.data();
            spec.expression_count = exprs.size();

            if (const uint64_t art = la->spawn_layered(kStoryOverlayOwner, parent, &spec)) {
                if (current && la->destroy_instance) (void)la->destroy_instance(kStoryOverlayOwner, current);
                std::lock_guard lock(mutex_);
                vn_live_art_handles_[id] = art;
            }
        } else if (current && operation == "expr" && args.size() >= 3 && la->set_expression) {
            (void)la->set_expression(current, args[2].c_str());
        } else if (current && operation == "motion" && args.size() >= 3 && la->trigger_motion) {
            (void)la->trigger_motion(current, args[2].c_str(), 1.0f);
        } else if (current && operation == "destroy" && la->destroy_instance) {
            (void)la->destroy_instance(kStoryOverlayOwner, current);
        }
    } else if (seg.command == "shader" && !args.empty()) {
        if (args[0] == "clear") story_shader_.clear();
        else if (args[0] == "apply" && args.size() >= 2) story_shader_ = args[1];
    } else if (seg.command == "video" && gfx_ && gfx_->play_video_on_node && ui_tree_ && !args.empty()) {
        if (video_node_ != kInvalidNodeHandle && ui_tree_->remove_handle_node) {
            (void)ui_tree_->remove_handle_node(video_node_);
        }
        video_node_ = kInvalidNodeHandle;
        if (args[0] != "stop") {
            const int32_t offset = args.size() >= 2 ? parse_story_index(args[1]).value_or(0) : 0;
            video_node_ = gfx_->play_video_on_node(
                kStoryOverlayOwner, playback_parent(), args[0].c_str(), std::max(0, offset), 900);
        }
    } else if ((seg.command == "voice" || seg.command == "sfx") &&
               services_ && services_->audio_play_sfx_file && !args.empty()) {
        (void)services_->audio_play_sfx_file(args[0].c_str(), false, 1.0f);
    } else if (seg.command == "bgm_play" && !args.empty()) {
        snap.bgm = args[0];
        std::lock_guard lock(mutex_);
        playback_.bgm = snap.bgm;
    }
    return true;
}

void StandaloneStoryExtension::notify_segment_listeners(const StoryPlaybackState& snap) {
    if (!sdk_.bound() || !sdk_.lua() || !sdk_.lua()->lua_invoke_callback) return;
    std::vector<ArkLuaCallbackRef> cbs;
    {
        std::lock_guard lock(mutex_);
        cbs.reserve(seg_subs_.size());
        for (const auto& s : seg_subs_) {
            if (s.cb_ref != ARK_INVALID_LUA_CALLBACK_REF) cbs.push_back(s.cb_ref);
        }
    }
    struct SetupCtx {
        const ArkHostLuaBridgeAPI* lua;
        const StoryPlaybackState* snap;
    };
    SetupCtx sc{sdk_.lua(), &snap};
    auto setup = [](ArkLuaCallContext* call, void* ud) {
        auto* s = static_cast<SetupCtx*>(ud);
        push_story_playback_arg(call, s->lua, *s->snap);
    };
    for (const auto ref : cbs) {
        (void)sdk_.lua()->lua_invoke_callback(sdk_.ctx(), ref, setup, &sc);
    }
}

bool StandaloneStoryExtension::start_entry(std::string_view entry_id, std::string* out_error) {
    return start_entry_at(entry_id, 0, out_error);
}

bool StandaloneStoryExtension::start_entry_at(std::string_view entry_id, int32_t index, std::string* out_error) {
    std::string missing;
    if (!is_entry_unlocked(entry_id, &missing)) {
        if (out_error) *out_error = "Story entry locked; missing prerequisite: " + missing;
        return false;
    }
    const auto entry = get_entry(entry_id);
    if (!entry || !select_entry(entry_id)) return false;
    clear_playback_media();
    if (!entry->segments.empty()) return present_segment(*entry, index, out_error);

    StoryPlaybackState snap;
    snap.entry_id = entry->id;
    snap.completed = true;
    {
        std::lock_guard lock(mutex_);
        snap.native_vn_active = playback_.native_vn_active;
        playback_ = snap;
        next_segment_.reset();
    }
    (void)mark_entry_completed(entry->id, true);
    const bool launched = entry->launch_song_id.empty() ||
        launch_story_song(entry->launch_song_id, entry->launch_difficulty, out_error);
    render_playback_overlay(snap);
    notify_segment_listeners(snap);
    return launched;
}

bool StandaloneStoryExtension::present_segment(const StoryEntrySpec& entry, int32_t index, std::string* out_error) {
    const size_t max_hops = entry.segments.size() + 1;
    for (size_t hop = 0; hop < max_hops; ++hop) {
        StoryPlaybackState snap;
        ArkLuaCallbackRef cmd_ref = ARK_INVALID_LUA_CALLBACK_REF;
        {
            std::lock_guard lock(mutex_);
            if (!apply_segment_locked(entry, index, out_error)) return false;
            const auto& command = entry.segments[static_cast<size_t>(index)].command;
            if (auto it = commands_.find(command); it != commands_.end()) {
                cmd_ref = it->second.cb_ref;
            }
            next_segment_.reset();
            snap = playback_;
        }
        const auto& seg = entry.segments[static_cast<size_t>(index)];
        bool skip_segment = false;
        if (services_ && services_->hooks_dispatch_observers && services_->hooks_run_modifiers) {
            StoryScriptHookContext hctx{entry.id, index, snap.speaker, snap.text, snap.background,
                                        snap.bgm, seg.command, seg.command_args, false};
            (void)services_->hooks_dispatch_observers("ark:story.script", "story_script", &hctx);
            (void)services_->hooks_run_modifiers("ark:story.script", "story_script", &hctx);
            snap.speaker = std::move(hctx.speaker);
            snap.text = std::move(hctx.text);
            snap.background = std::move(hctx.background);
            snap.bgm = std::move(hctx.bgm);
            skip_segment = hctx.skip_segment;
        }
        if (skip_segment) {
            ++index;
            if (static_cast<size_t>(index) >= entry.segments.size()) {
                {
                    std::lock_guard lock(mutex_);
                    playback_.active = false;
                    playback_.waiting_choice = false;
                    playback_.completed = true;
                    snap = playback_;
                }
                (void)mark_entry_completed(entry.id, true);
                const bool launched = entry.launch_song_id.empty() ||
                                      launch_story_song(entry.launch_song_id, entry.launch_difficulty, out_error);
                render_playback_overlay(snap);
                notify_segment_listeners(snap);
                return launched;
            }
            continue;
        }

        const bool has_custom = (cmd_ref != ARK_INVALID_LUA_CALLBACK_REF);
        if (has_custom && sdk_.bound() && sdk_.lua() && sdk_.lua()->lua_invoke_callback_ex) {
            StoryCommandContext cctx{entry.id, index, seg.command, seg.command_args, &snap};
            struct CmdInvokeCtx {
                const ArkHostLuaBridgeAPI* lua;
                StoryCommandContext* cctx;
            };
            CmdInvokeCtx ic{sdk_.lua(), &cctx};
            auto setup = [](ArkLuaCallContext* call, void* ud) {
                auto* c = static_cast<CmdInvokeCtx*>(ud);
                push_story_command_ctx_arg(call, c->lua, *c->cctx);
            };
            auto handle = [](ArkLuaCallContext* call, const ArkValue* results, size_t count, void* ud) {
                auto* c = static_cast<CmdInvokeCtx*>(ud);
                if (count > 0 && results) {
                    apply_story_command_result(call, c->lua, results[0], c->cctx->playback);
                }
            };
            (void)sdk_.lua()->lua_invoke_callback_ex(sdk_.ctx(), cmd_ref, setup, &ic, handle, &ic);
        }

        {
            std::lock_guard lock(mutex_);
            if (!playback_.active || playback_.entry_id != entry.id || playback_.segment_index != index) return true;
            playback_ = snap;
        }
        const bool ok = has_custom || seg.command.empty() ||
                        execute_builtin_command(entry, seg, snap, out_error);
        render_playback_overlay(snap);
        notify_segment_listeners(snap);
        return ok;
    }
    return false;
}

bool StandaloneStoryExtension::advance_segment(std::string* out_error) {
    StoryEntrySpec entry;
    StoryPlaybackState snap;
    int32_t index = 0;
    {
        std::lock_guard lock(mutex_);
        if (!playback_.active || playback_.waiting_choice) {
            if (out_error) {
                *out_error = playback_.waiting_choice ? "Story playback is waiting for a branch choice"
                                                      : "No active story playback";
            }
            return false;
        }
        const auto it = entries_.find(playback_.entry_id);
        if (it == entries_.end()) {
            if (out_error) *out_error = "Active story entry no longer exists";
            return false;
        }
        entry = it->second;
        index = next_segment_.value_or(playback_.segment_index + 1);
        if (index >= playback_.segment_count) {
            playback_.active = false;
            playback_.completed = true;
            snap = playback_;
        }
    }

    if (!snap.completed) return present_segment(entry, index, out_error);

    (void)mark_entry_completed(entry.id, true);
    const bool launched = entry.launch_song_id.empty() ||
        launch_story_song(entry.launch_song_id, entry.launch_difficulty, out_error);
    render_playback_overlay(snap);
    notify_segment_listeners(snap);
    return launched;
}

bool StandaloneStoryExtension::choose_branch(std::string_view choice_id, std::string* out_error) {
    StoryChoiceSpec picked;
    StoryEntrySpec entry;
    bool found = false;
    {
        std::lock_guard lock(mutex_);
        if (!playback_.active || !playback_.waiting_choice) {
            if (out_error) *out_error = "Story playback is not waiting for a choice";
            return false;
        }
        for (const auto& ch : playback_.choices) {
            if (ch.id == choice_id) {
                picked = ch;
                found = true;
                break;
            }
        }
        if (!found) {
            if (out_error) *out_error = "Unknown story choice_id: " + std::string(choice_id);
            return false;
        }
        auto it = entries_.find(playback_.entry_id);
        if (it == entries_.end()) return false;
        entry = it->second;
        if (picked.launch_song_id.empty()) {
            if (picked.next_segment_index >= playback_.segment_count) {
                if (out_error) *out_error = "Story choice target is out of range";
                return false;
            }
            playback_.waiting_choice = false;
            if (picked.next_segment_index >= 0) next_segment_ = picked.next_segment_index;
        }
    }

    if (!picked.launch_song_id.empty()) {
        if (!launch_story_song(picked.launch_song_id, picked.launch_difficulty, out_error)) return false;
        (void)mark_entry_completed(entry.id, true);
        StoryPlaybackState snap;
        {
            std::lock_guard lock(mutex_);
            playback_.active = false;
            playback_.completed = true;
            playback_.waiting_choice = false;
            snap = playback_;
        }
        render_playback_overlay(snap);
        notify_segment_listeners(snap);
        return true;
    }
    return advance_segment(out_error);
}

void StandaloneStoryExtension::stop_playback() {
    clear_playback_overlay();
    clear_playback_media();
    {
        std::lock_guard lock(mutex_);
        playback_.active = false;
        playback_.waiting_choice = false;
        next_segment_.reset();
        game_return_.reset();
    }
    render_browser_custom_overlay();
}

StoryPlaybackState StandaloneStoryExtension::playback_state() const {
    std::lock_guard lock(mutex_);
    return playback_;
}

uint64_t StandaloneStoryExtension::add_segment_lua_listener(std::string mod_id, ArkLuaCallbackRef cb_ref) {
    if (cb_ref == ARK_INVALID_LUA_CALLBACK_REF) return 0;
    std::lock_guard lock(mutex_);
    const uint64_t id = next_sub_id_++;
    seg_subs_.push_back(SegSub{id, std::move(mod_id), cb_ref});
    return id;
}

void StandaloneStoryExtension::on_native_story_entry_selected(std::string_view entry_id) {
    std::lock_guard lock(mutex_);
    if (!entry_id.empty()) {
        browser_.entry_id = std::string(entry_id);
    }
}

void StandaloneStoryExtension::on_native_vn_init(std::string_view entry_id, std::string_view script_name, void* scene) {
    StoryPlaybackState snap;
    {
        std::lock_guard lock(mutex_);
        playback_.native_vn_active = true;
        native_command_scene_ = scene;
        native_entry_id_ = std::string(entry_id);
        native_cmd_counter_ = 0;
        if (!playback_.active) playback_.entry_id = std::string(entry_id);
        if (!script_name.empty()) playback_.script_path = "app-data/story/vn/" + std::string(script_name);
        snap = playback_;
    }
    notify_segment_listeners(snap);
}

void StandaloneStoryExtension::on_native_vn_script_loaded(std::string_view script_path) {
    std::lock_guard lock(mutex_);
    if (!script_path.empty()) {
        playback_.script_path = std::string(script_path);
    }
}

void StandaloneStoryExtension::dispatch_native_vn_command(NativeVnCommandInvocation& inv) {
    struct MatchedInterceptor {
        ArkNativeVnCommandFn c_cb = nullptr;
        void* c_ud = nullptr;
        ArkLuaCallbackRef lua_cb = ARK_INVALID_LUA_CALLBACK_REF;
    };
    std::vector<MatchedInterceptor> matched;
    {
        std::lock_guard lock(mutex_);
        if (native_command_scene_ != inv.vn_scene_ptr || !playback_.native_vn_active) return;
        inv.entry_id = native_entry_id_;
        inv.command_index = native_cmd_counter_;
        if (native_cmd_counter_ < std::numeric_limits<int32_t>::max()) ++native_cmd_counter_;

        if (inv.command_type == "VNScriptSay" || inv.command_type == "VNScriptSayLegacy") {
            const std::string indexed_key = inv.entry_id + ":" + std::to_string(inv.command_index);
            auto it = dialogue_overrides_.find(indexed_key);
            if (it == dialogue_overrides_.end()) it = dialogue_overrides_.find(inv.text_or_arg);
            if (it != dialogue_overrides_.end() && !it->second.empty()) {
                inv.override_text = it->second.back().replacement;
            }
        }

        for (const auto& entry : vn_interceptors_) {
            if (entry.filter == "*" || entry.filter.empty() || entry.filter == inv.command_type) {
                matched.push_back(MatchedInterceptor{entry.c_cb, entry.c_ud, entry.lua_cb});
            }
        }
    }

    for (const auto& m : matched) {
        if (m.c_cb) {
            std::array<char, 2048> ov_buf{};
            ArkNativeVnCommandEvent ev{};
            ev.command_type = inv.command_type.c_str();
            ev.entry_id = inv.entry_id.c_str();
            ev.text_or_arg = inv.text_or_arg.c_str();
            ev.command_index = inv.command_index;
            ev.override_text_buf = ov_buf.data();
            ev.override_text_cap = ov_buf.size();
            ev.text_overridden = false;
            m.c_cb(&ev, m.c_ud);
            if (ev.text_overridden) {
                ov_buf.back() = '\0';
                inv.override_text = std::string(ov_buf.data());
            }
        } else if (m.lua_cb != ARK_INVALID_LUA_CALLBACK_REF && sdk_.bound() && sdk_.lua() &&
                   sdk_.lua()->lua_invoke_callback_ex) {
            struct LuaInvCtx {
                const ArkHostLuaBridgeAPI* lua;
                NativeVnCommandInvocation* inv;
            };
            LuaInvCtx lic{sdk_.lua(), &inv};
            auto setup = [](ArkLuaCallContext* call, void* ud) {
                auto* l = static_cast<LuaInvCtx*>(ud);
                push_native_vn_inv_arg(call, l->lua, *l->inv);
            };
            auto handle = [](ArkLuaCallContext* call, const ArkValue* results, size_t count, void* ud) {
                auto* l = static_cast<LuaInvCtx*>(ud);
                if (count > 0 && results) {
                    apply_native_vn_inv_result(call, l->lua, results[0], *l->inv);
                }
            };
            (void)sdk_.lua()->lua_invoke_callback_ex(sdk_.ctx(), m.lua_cb, setup, &lic, handle, &lic);
        }
    }
}

} // namespace ark_story_ext

ARK_SDK_PLUGIN_EXPORT uint32_t ark_mod_min_api_version(void) {
    return ARK_API_VERSION_PACKED;
}

ARK_SDK_PLUGIN_EXPORT bool ark_mod_init(const ArkModContext* ctx,
                                        const ArkHostAPI* host,
                                        const ArkModMetadata** out_meta) {
    if (!ctx || !host || !out_meta) return false;
    *out_meta = &ark_story_ext::kMetadata;
    auto ext = std::make_unique<ark_story_ext::StandaloneStoryExtension>();
    if (!ext->init(ctx, host)) return false;
    ark_story_ext::g_owned_ext = std::move(ext);
    return true;
}

ARK_SDK_PLUGIN_EXPORT void ark_mod_shutdown(void) {
    if (ark_story_ext::g_owned_ext) {
        ark_story_ext::g_owned_ext->shutdown();
        ark_story_ext::g_owned_ext.reset();
    }
}
