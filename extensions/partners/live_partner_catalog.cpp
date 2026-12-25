#include "live_partner_catalog.hpp"
#include "ark_extension_lifetime.hpp"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <filesystem>
#include <type_traits>

namespace ark_partners_ext {
namespace {

constexpr const char* kMergedCatalogScope = "partner_catalog.merged";

using GetCharacterManagerFn = void* (*)();
using SetOwnedCharactersFn = void (*)(void*, const void*);
using InitCharacterFn = bool (*)(void*, int32_t);
using SetCharacterSkillIdFn = void (*)(void*, const void*);
using UpdateCharacterUiFn = void (*)(void*);

// Verified Arcaea 7.3.x Character struct offsets (identical on Android 7.3.1/7.3.1c and iOS 7.3.1):
constexpr size_t kCharOverOffset = 0xAC;
constexpr size_t kCharFragOffset = 0xB0;
constexpr size_t kCharProgOffset = 0xB4;
constexpr size_t kCharLevelOffset = 0xC0;
constexpr size_t kCharAbilityOffset = 0xD0;

// Verified CharacterAbilityDescriptionOnly flags (Arcaea 7.3.x):
// `eto_uncap` constructs CharacterAbilityDescriptionOnly (0 gameplay interference) with
// +0x38 (world_mode_only) = 1 and +0x3a (disabled_in_linkplay) = 1. Clearing both makes
// CharacterAbility::getTriggerState return Triggered (1) in all play modes so the native
// gameplay start skill banner (`CutinEffectLayer`) and `PartnerSelectDialog` SKILL ACTIVE work natively.
constexpr size_t kAbilityWorldOnlyOffset = 0x38;
constexpr size_t kAbilityNoLinkPlayOffset = 0x3A;
constexpr const char* kNativeShellSkillId = "eto_uncap";

// Verified PartnerSelectDialog (v2.1, Arcaea 7.3.x) field offsets:
#if defined(__APPLE__) && defined(__MACH__)
constexpr size_t kDialogCurrentCharOffset = 0x2D0;
constexpr size_t kDialogNameLabelOffset = 0x3C0;
constexpr size_t kDialogSecondNameLabelOffset = 0x3C8;
constexpr size_t kDialogSkillDescLabelOffset = 0x4B0;
constexpr size_t kDialogIllustLabelOffset = 0x528;
#else
constexpr size_t kDialogCurrentCharOffset = 0x310;
constexpr size_t kDialogNameLabelOffset = 0x438;
constexpr size_t kDialogSecondNameLabelOffset = 0x440;
constexpr size_t kDialogSkillDescLabelOffset = 0x528;
constexpr size_t kDialogIllustLabelOffset = 0x5A0;
#endif

bool partner_has_shell_skill(const StoredPartnerRecord& rec) noexcept {
    if (!rec.skill_description.empty()) return true;
    for (const auto& b : rec.skill_bindings) {
        if (b.enabled) return true;
    }
    return false;
}

// Read-only libc++ std::vector<int32_t> ABI layout (`{begin, end, end_cap}` on
// Android/iOS 64-bit libc++). Passed ONLY to CharacterManager::setOwnedCharacters,
// which takes `const std::vector<int32_t>&` and iterates [begin, end) without
// mutating capacity or freeing the caller-owned buffer.
struct GameInt32VectorView {
    const int32_t* begin = nullptr;
    const int32_t* end = nullptr;
    const int32_t* end_cap = nullptr;
};
static_assert(sizeof(GameInt32VectorView) == 3 * sizeof(void*));
static_assert(std::is_standard_layout_v<GameInt32VectorView>);

ark::sdk::ExtensionCallGate<LivePartnerCatalog> g_active_catalog;
std::atomic<void* const*> g_next_init_char{nullptr};
std::atomic<void* const*> g_next_set_owned_chars{nullptr};
std::atomic<void* const*> g_next_set_char_skill_id{nullptr};
std::atomic<void* const*> g_next_update_char_ui{nullptr};

template <typename Fn>
Fn load_chained_fn(const std::atomic<void* const*>& slot_atomic) noexcept {
    void* const* slot = slot_atomic.load(std::memory_order_acquire);
    if (!slot) return nullptr;
    return reinterpret_cast<Fn>(
        reinterpret_cast<const std::atomic<void*>*>(slot)->load(std::memory_order_acquire));
}

JsonValue build_native_character_entry(const StoredPartnerRecord& rec, const PartnerGlobalToggles& toggles) {
    JsonValue obj = JsonValue::object();
    obj.obj_val["character_id"] = JsonValue::integer(rec.native_id);
    obj.obj_val["base_character"] = JsonValue::boolean(true);
    obj.obj_val["name"] = JsonValue::string(rec.name.empty() ? rec.id : rec.name);
    obj.obj_val["char_type"] = JsonValue::integer(rec.char_type);
    obj.obj_val["is_available"] = JsonValue::boolean(true);
    obj.obj_val["is_previewable"] = JsonValue::boolean(true);
    obj.obj_val["base_frag"] = JsonValue::number(rec.frag_stat);
    obj.obj_val["base_prog"] = JsonValue::number(rec.step_stat);
    obj.obj_val["base_over"] = JsonValue::number(rec.over_stat);
    obj.obj_val["max_frag"] = JsonValue::number(rec.frag_stat);
    obj.obj_val["max_prog"] = JsonValue::number(rec.step_stat);
    obj.obj_val["max_over"] = JsonValue::number(rec.over_stat);
    // Register a no-op native shell skill (`CharacterAbilityDescriptionOnly`) whenever the
    // custom partner defines or binds a skill so PartnerSelectDialog shows SKILL ACTIVE and
    // GameplayScene displays the authentic startup skill banner; actual skill logic stays in mods.
    obj.obj_val["skill_id"] = JsonValue::string(partner_has_shell_skill(rec) ? kNativeShellSkillId : "");
    obj.obj_val["skill_unlock_level"] = JsonValue::integer(0);
    obj.obj_val["version_from"] = JsonValue::string("0.0.0");
    obj.obj_val["uncap_version_from"] = JsonValue::string("0.0.0");
    obj.obj_val["uncap_cores"] = JsonValue::array();

    JsonValue search = JsonValue::array();
    if (!rec.name.empty()) search.arr_val.push_back(JsonValue::string(rec.name));
    if (!rec.title.empty()) search.arr_val.push_back(JsonValue::string(rec.title));
    if (rec.id != rec.name) search.arr_val.push_back(JsonValue::string(rec.id));
    obj.obj_val["search_strings"] = std::move(search);

    const bool use_spine = toggles.spine_enabled && rec.dynamic_art.enabled &&
                           rec.dynamic_art.backend == "spine" &&
                           !rec.dynamic_art.spine_model_rel.empty() &&
                           !rec.dynamic_art.spine_atlas_rel.empty();
    if (use_spine) {
        const std::string nid = std::to_string(rec.native_id);
        const std::string model_name = std::filesystem::path(rec.dynamic_art.spine_model_rel).filename().string();
        const std::string atlas_name = std::filesystem::path(rec.dynamic_art.spine_atlas_rel).filename().string();
        const bool has_uncap_spine = !rec.dynamic_art.spine_model_uncap_rel.empty() &&
                                     !rec.dynamic_art.spine_atlas_uncap_rel.empty();
        obj.obj_val["use_spine_model"] = JsonValue::integer(has_uncap_spine ? 3 : 1);
        obj.obj_val["spine_model_path"] = JsonValue::string("models/char/" + nid + "/" + model_name);
        obj.obj_val["spine_atlas_path"] = JsonValue::string("models/char/" + nid + "/" + atlas_name);
        if (has_uncap_spine) {
            const std::string um = std::filesystem::path(rec.dynamic_art.spine_model_uncap_rel).filename().string();
            const std::string ua = std::filesystem::path(rec.dynamic_art.spine_atlas_uncap_rel).filename().string();
            obj.obj_val["spine_model_path_uncap"] = JsonValue::string("models/char/" + nid + "u/" + um);
            obj.obj_val["spine_atlas_path_uncap"] = JsonValue::string("models/char/" + nid + "u/" + ua);
        }
        JsonValue anims = JsonValue::object();
        anims.obj_val["idle"] = JsonValue::string(rec.dynamic_art.anim_idle.empty() ? "idle" : rec.dynamic_art.anim_idle);
        anims.obj_val["greeting"] = JsonValue::string(rec.dynamic_art.anim_greeting.empty() ? "greeting" : rec.dynamic_art.anim_greeting);
        anims.obj_val["result_clear"] = JsonValue::string(rec.dynamic_art.anim_result_clear.empty() ? "result_clear" : rec.dynamic_art.anim_result_clear);
        anims.obj_val["result_fail"] = JsonValue::string(rec.dynamic_art.anim_result_fail.empty() ? "result_fail" : rec.dynamic_art.anim_result_fail);
        obj.obj_val["spine_animations"] = std::move(anims);
    }

    return obj;
}

void mount_dir_safe_assets(const ark::sdk::HostClient& sdk,
                           const std::string& scope,
                           const std::filesystem::path& host_dir,
                           const std::string& vfs_prefix) {
    if (!sdk.vfs() || !sdk.vfs()->mount_file_scoped) return;
    std::error_code ec;
    if (!std::filesystem::is_directory(host_dir, ec)) return;
    for (const auto& entry : std::filesystem::directory_iterator(host_dir, ec)) {
        if (ec) break;
        if (!entry.is_regular_file()) continue;
        const std::string fname = entry.path().filename().string();
        if (PartnerStore::is_forbidden_executable_ext(fname)) continue;
        const std::string vpath = vfs_prefix + "/" + fname;
        const std::string hpath = entry.path().string();
        (void)sdk.vfs()->mount_file_scoped(sdk.ctx(), scope.c_str(), 265, vpath.c_str(), hpath.c_str());
    }
}

} // namespace

void LivePartnerCatalog::bind(const ark::sdk::HostClient* sdk,
                              const ArkRuntimeServicesAPI* services,
                              const ArkUiTreeAPI* ui_tree,
                              PartnerStore* store,
                              SkillDescResolver skill_desc_resolver) {
    unbind();
    {
        std::lock_guard lock(mutex_);
        ability_to_partner_id_.clear();
        sdk_ = sdk;
        services_ = services;
        ui_tree_ = ui_tree;
        store_ = store;
        skill_desc_resolver_ = std::move(skill_desc_resolver);
        fn_get_char_mgr_ = 0;
        fn_set_owned_chars_ = 0;
        fn_init_char_ = 0;
        fn_set_char_skill_id_ = 0;
        fn_update_char_ui_ = 0;
        off_owned_ids_ = 0;
        off_all_chars_ = 24;
        off_selected_char_ = 0x58;
        off_char_id_ = 12;
        off_char_over_ = kCharOverOffset;
        off_char_frag_ = kCharFragOffset;
        off_char_prog_ = kCharProgOffset;
        off_char_level_ = kCharLevelOffset;
        off_char_ability_ = kCharAbilityOffset;
        off_ability_world_only_ = kAbilityWorldOnlyOffset;
        off_ability_no_link_play_ = kAbilityNoLinkPlayOffset;
        off_dialog_current_char_ = kDialogCurrentCharOffset;
        off_dialog_name_label_ = kDialogNameLabelOffset;
        off_dialog_second_name_label_ = kDialogSecondNameLabelOffset;
        off_dialog_skill_desc_label_ = kDialogSkillDescLabelOffset;
        off_dialog_illust_label_ = kDialogIllustLabelOffset;

        if (sdk_ && sdk_->binding() && sdk_->binding()->query_struct_offset) {
            auto query_off = [&](size_t& dst, std::initializer_list<const char*> keys) {
                for (const char* k : keys) {
                    size_t off = 0;
                    if (sdk_->binding()->query_struct_offset(sdk_->ctx(), k, &off)) {
                        dst = off;
                        return;
                    }
                }
            };
            query_off(off_owned_ids_, {"CommunityMode.CharacterManagerOwnedIdsOffset", "CharacterManagerOwnedIdsOffset"});
            query_off(off_all_chars_, {"CommunityMode.CharacterManagerAllCharsOffset", "CharacterManagerAllCharsOffset"});
            query_off(off_selected_char_, {"CommunityMode.CharacterManagerSelectedCharOffset", "CharacterManagerSelectedCharOffset"});
            query_off(off_char_id_, {"CommunityMode.CharacterIdOffset", "CharacterIdOffset"});
            query_off(off_char_over_, {"CommunityMode.CharacterOverOffset"});
            query_off(off_char_frag_, {"CommunityMode.CharacterFragOffset"});
            query_off(off_char_prog_, {"CommunityMode.CharacterProgOffset"});
            query_off(off_char_level_, {"CommunityMode.CharacterLevelOffset"});
            query_off(off_char_ability_, {"CommunityMode.CharacterAbilityOffset"});
            query_off(off_ability_world_only_, {"CommunityMode.AbilityWorldOnlyOffset"});
            query_off(off_ability_no_link_play_, {"CommunityMode.AbilityNoLinkPlayOffset"});
            query_off(off_dialog_current_char_, {"PartnerSelectDialog.CurrentCharOffset"});
            query_off(off_dialog_name_label_, {"PartnerSelectDialog.NameLabelOffset"});
            query_off(off_dialog_second_name_label_, {"PartnerSelectDialog.SecondNameLabelOffset"});
            query_off(off_dialog_skill_desc_label_, {"PartnerSelectDialog.SkillDescLabelOffset"});
            query_off(off_dialog_illust_label_, {"PartnerSelectDialog.IllustLabelOffset"});
        }
    }

    g_active_catalog.publish(this);

    std::lock_guard lock(mutex_);
    if (sdk_ && sdk_->binding() && sdk_->binding()->query_symbol) {
        ArkVerifiedSymbolInfo sym{};
        if (sdk_->binding()->query_symbol(sdk_->ctx(), "CommunityMode::getCharacterManager", &sym) && sym.verified) {
            fn_get_char_mgr_ = sym.resolved_addr;
        }
        sym = {};
        if (sdk_->binding()->query_symbol(sdk_->ctx(), "CommunityMode::setOwnedCharacters", &sym) && sym.verified) {
            fn_set_owned_chars_ = sym.resolved_addr;
            if (sym.has_prologue && sdk_->hook()) {
                set_owned_chars_hook_ = sdk_->hook_inline(
                    sym.rva, /*is_rva=*/true, sym.expected_prologue,
                    reinterpret_cast<void*>(&LivePartnerCatalog::detour_set_owned_characters), 0);
                if (set_owned_chars_hook_) {
                    g_next_set_owned_chars.store(set_owned_chars_hook_.next_fn_slot(), std::memory_order_release);
                    sdk_->log(ARK_LOG_INFO, "PartnerCatalog",
                              "Installed CommunityMode::setOwnedCharacters hook (custom partners never lock)");
                }
            }
        }
        sym = {};
        if (sdk_->binding()->query_symbol(sdk_->ctx(), "CommunityMode::initCharacter", &sym) && sym.verified) {
            fn_init_char_ = sym.resolved_addr;
            if (sym.has_prologue && sdk_->hook()) {
                init_char_hook_ = sdk_->hook_inline(
                    sym.rva, /*is_rva=*/true, sym.expected_prologue,
                    reinterpret_cast<void*>(&LivePartnerCatalog::detour_init_character), 0);
                if (init_char_hook_) {
                    g_next_init_char.store(init_char_hook_.next_fn_slot(), std::memory_order_release);
                    sdk_->log(ARK_LOG_INFO, "PartnerCatalog",
                              "Installed CommunityMode::initCharacter inline hook for native custom partner slots (150..199)");
                } else {
                    sdk_->log(ARK_LOG_WARN, "PartnerCatalog",
                              "Failed to hook CommunityMode::initCharacter; custom partners may not appear in native selector");
                }
            }
        }
        sym = {};
        if (sdk_->binding()->query_symbol(sdk_->ctx(), "CommunityMode::setCharacterSkillId", &sym) && sym.verified) {
            fn_set_char_skill_id_ = sym.resolved_addr;
            if (sym.has_prologue && sdk_->hook()) {
                set_char_skill_id_hook_ = sdk_->hook_inline(
                    sym.rva, /*is_rva=*/true, sym.expected_prologue,
                    reinterpret_cast<void*>(&LivePartnerCatalog::detour_set_character_skill_id), 0);
                if (set_char_skill_id_hook_) {
                    g_next_set_char_skill_id.store(set_char_skill_id_hook_.next_fn_slot(), std::memory_order_release);
                }
            }
        }
        sym = {};
        if (sdk_->binding()->query_symbol(sdk_->ctx(), "CommunityMode::updateCharacterUi", &sym) && sym.verified) {
            fn_update_char_ui_ = sym.resolved_addr;
            if (sym.has_prologue && sdk_->hook()) {
                update_char_ui_hook_ = sdk_->hook_inline(
                    sym.rva, /*is_rva=*/true, sym.expected_prologue,
                    reinterpret_cast<void*>(&LivePartnerCatalog::detour_update_character_ui), 0);
                if (update_char_ui_hook_) {
                    g_next_update_char_ui.store(update_char_ui_hook_.next_fn_slot(), std::memory_order_release);
                    sdk_->log(ARK_LOG_INFO, "PartnerCatalog",
                              "Installed CommunityMode::updateCharacterUi hook for authentic vanilla PartnerSelectDialog labels");
                }
            }
        }
    }
}

void LivePartnerCatalog::unbind() {
    unmount_all();
    ark::sdk::ScopedNativeHook old_init;
    ark::sdk::ScopedNativeHook old_set_owned;
    ark::sdk::ScopedNativeHook old_set_skill;
    ark::sdk::ScopedNativeHook old_update_ui;
    {
        std::lock_guard lock(mutex_);
        old_init = std::move(init_char_hook_);
        old_set_owned = std::move(set_owned_chars_hook_);
        old_set_skill = std::move(set_char_skill_id_hook_);
        old_update_ui = std::move(update_char_ui_hook_);
    }
    // Unhook before closing & draining the gate so in-flight detours finish cleanly
    // and any late racing call still forwards to the retired next-slot target.
    old_init.reset();
    old_set_owned.reset();
    old_set_skill.reset();
    old_update_ui.reset();
    g_active_catalog.close_and_wait();

    std::lock_guard lock(mutex_);
    ability_to_partner_id_.clear();
    skill_desc_resolver_ = {};
    if (services_ && ARK_API_HAS_FIELD(services_, ArkRuntimeServicesAPI, isolation_set_custom_partner_active) &&
        services_->isolation_set_custom_partner_active) {
        (void)services_->isolation_set_custom_partner_active(false, -1);
    }
    sdk_ = nullptr;
    services_ = nullptr;
    ui_tree_ = nullptr;
    store_ = nullptr;
    fn_get_char_mgr_ = 0;
    fn_set_owned_chars_ = 0;
    fn_init_char_ = 0;
    fn_set_char_skill_id_ = 0;
    fn_update_char_ui_ = 0;
    gl_ready_ = false;
    user_data_ready_ = false;
    pending_catalog_merge_ = false;
    pending_char_mgr_sync_ = false;
    cached_orig_json_.clear();
    last_dialog_raw_ = nullptr;
    last_dialog_patched_cid_ = -1;
    last_dialog_patched_rev_ = 0;
    has_dialog_name_base_y_ = false;
    dialog_name_base_y_ = 0.0f;
}

void LivePartnerCatalog::configure_character_instance_locked(void* character_self,
                                                             const StoredPartnerRecord& rec) {
    if (!character_self) return;
#if defined(__ANDROID__) || defined(__APPLE__)
    auto* base = static_cast<uint8_t*>(character_self);
    const float over_v = rec.over_stat;
    const float frag_v = rec.frag_stat;
    const float prog_v = rec.step_stat;
    const int32_t lvl = 20;
    std::memcpy(base + off_char_over_, &over_v, sizeof(over_v));
    std::memcpy(base + off_char_frag_, &frag_v, sizeof(frag_v));
    std::memcpy(base + off_char_prog_, &prog_v, sizeof(prog_v));
    std::memcpy(base + off_char_level_, &lvl, sizeof(lvl));

    void* ability = nullptr;
    std::memcpy(&ability, base + off_char_ability_, sizeof(ability));
    const bool want_shell = partner_has_shell_skill(rec);
    auto set_skill_fn = set_char_skill_id_hook_
                            ? set_char_skill_id_hook_.next<SetCharacterSkillIdFn>()
                            : reinterpret_cast<SetCharacterSkillIdFn>(fn_set_char_skill_id_);
    auto call_set_skill_id = [&](std::string_view skill_id) -> bool {
        if (!set_skill_fn || !services_ ||
            !services_->init_game_std_string || !services_->destroy_game_std_string) {
            return false;
        }
        alignas(8) uint8_t game_skill_str[24]{};
        const char* data = skill_id.empty() ? "" : skill_id.data();
        if (!services_->init_game_std_string(game_skill_str, data, skill_id.size())) {
            return false;
        }
        set_skill_fn(character_self, game_skill_str);
        (void)services_->destroy_game_std_string(game_skill_str);
        return true;
    };
    if (want_shell && !ability && set_skill_fn) {
        if (call_set_skill_id(kNativeShellSkillId)) {
            std::memcpy(&ability, base + off_char_ability_, sizeof(ability));
        }
    } else if (!want_shell && ability && set_skill_fn) {
        ability_to_partner_id_.erase(ability);
        if (call_set_skill_id("")) {
            ability = nullptr;
        }
    }
    if (want_shell && ability) {
        auto* ab = static_cast<uint8_t*>(ability);
        ab[off_ability_world_only_] = 0;
        ab[off_ability_no_link_play_] = 0;
        ability_to_partner_id_[ability] = rec.id;
    }
#else
    (void)rec;
#endif
}

void LivePartnerCatalog::configure_all_custom_characters_locked(void* char_mgr,
                                                                const std::vector<StoredPartnerRecord>& partners) {
    if (!char_mgr || partners.empty()) return;
    std::unordered_map<int32_t, const StoredPartnerRecord*> by_nid;
    by_nid.reserve(partners.size());
    for (const auto& rec : partners) {
        if (rec.native_id >= kPartnerNativeIdMin && rec.native_id <= kPartnerNativeIdMax) {
            by_nid[rec.native_id] = &rec;
        }
    }
    if (by_nid.empty()) return;
    const auto* all_base = static_cast<const uint8_t*>(char_mgr) + off_all_chars_;
    void* const* all_begin = nullptr;
    void* const* all_end = nullptr;
    std::memcpy(&all_begin, all_base + 0, sizeof(all_begin));
    std::memcpy(&all_end, all_base + sizeof(void*), sizeof(all_end));
    if (!all_begin || !all_end || all_end < all_begin) return;
    const size_t n = static_cast<size_t>(all_end - all_begin);
    if (n == 0 || n > 4096) return;
    for (size_t i = 0; i < n; ++i) {
        void* ch = all_begin[i];
        if (!ch) continue;
        int32_t cid = -1;
        std::memcpy(&cid, static_cast<const uint8_t*>(ch) + off_char_id_, sizeof(cid));
        if (auto it = by_nid.find(cid); it != by_nid.end()) {
            configure_character_instance_locked(ch, *it->second);
        }
    }
}

bool LivePartnerCatalog::detour_init_character(void* character_self, int32_t character_id) {
    if (auto self = g_active_catalog.acquire()) {
        return self->handle_init_character(character_self, character_id);
    }
    if (auto orig = load_chained_fn<InitCharacterFn>(g_next_init_char)) {
        return orig(character_self, character_id);
    }
    return false;
}

bool LivePartnerCatalog::handle_init_character(void* character_self, int32_t character_id) {
    InitCharacterFn orig = nullptr;
    const ark::sdk::HostClient* sdk = nullptr;
    PartnerStore* store = nullptr;
    bool allow_custom = false;
    {
        std::lock_guard lock(mutex_);
        orig = init_char_hook_.next<InitCharacterFn>();
        sdk = sdk_;
        store = store_;
        allow_custom = native_catalog_allowed_;
    }
    const bool orig_ok = orig ? orig(character_self, character_id) : false;
    if (orig_ok) return true;
    if (!character_self || character_id < kPartnerNativeIdMin || character_id > kPartnerNativeIdMax) {
        return false;
    }
    if (!allow_custom || !sdk || !store || !store->is_open()) return false;
    const auto toggles = store->global_toggles();
    if (!is_injection_allowed(sdk->sandbox_mode(), sdk->network_mode(), toggles.native_catalog_enabled)) {
        return false;
    }
    const auto rec = store->find_by_native_id(character_id);
    if (!rec) return false;
    {
        std::lock_guard lock(mutex_);
        configure_character_instance_locked(character_self, *rec);
    }
    // Original CommunityMode::initCharacter already set character_id (+0x0c), invoked
    // initCharacterFilenames(self) (resolving our VFS-mounted char/1080/<id>.png & char/<id>_icon.png),
    // and cleared special_flag (+0x120) before rejecting id >= 103. Returning true lets
    // Character::create(id) keep this genuine native Character object in CharacterManager::all_characters!
    sdk->log(ARK_LOG_INFO, "PartnerCatalog",
             "Materialized native Character slot #" + std::to_string(character_id) +
                 " for custom partner '" + rec->id + "' (" + rec->name + ")");
    return true;
}

void LivePartnerCatalog::detour_set_owned_characters(void* char_mgr, const void* ids_vec_ptr) {
    if (auto self = g_active_catalog.acquire()) {
        self->handle_set_owned_characters(char_mgr, ids_vec_ptr);
        return;
    }
    if (auto orig = load_chained_fn<SetOwnedCharactersFn>(g_next_set_owned_chars)) {
        orig(char_mgr, ids_vec_ptr);
    }
}

void LivePartnerCatalog::handle_set_owned_characters(void* char_mgr, const void* ids_vec_ptr) {
    static thread_local bool in_detour = false;
    SetOwnedCharactersFn orig = nullptr;
    const ark::sdk::HostClient* sdk = nullptr;
    PartnerStore* store = nullptr;
    bool allow_custom = false;
    size_t all_off = 24;
    size_t cid_off = 12;
    {
        std::lock_guard lock(mutex_);
        orig = set_owned_chars_hook_.next<SetOwnedCharactersFn>();
        sdk = sdk_;
        store = store_;
        allow_custom = native_catalog_allowed_;
        all_off = off_all_chars_;
        cid_off = off_char_id_;
    }
    if (!orig) return;
    if (in_detour || !char_mgr || !ids_vec_ptr || !sdk || !store || !store->is_open()) {
        orig(char_mgr, ids_vec_ptr);
        return;
    }
    const auto toggles = store->global_toggles();
    if (!is_injection_allowed(sdk->sandbox_mode(), sdk->network_mode(), toggles.native_catalog_enabled)) {
        orig(char_mgr, ids_vec_ptr);
        return;
    }
    if (!allow_custom && !catalog_mounted_) {
        orig(char_mgr, ids_vec_ptr);
        return;
    }

    // Read incoming std::vector<int32_t> safely (libc++ ABI: begin, end, cap) and always keep
    // materialized custom partners (150..199) unlocked — both in Offline and Community mode!
    const int32_t* in_begin = nullptr;
    const int32_t* in_end = nullptr;
    std::memcpy(&in_begin, static_cast<const uint8_t*>(ids_vec_ptr) + 0, sizeof(in_begin));
    std::memcpy(&in_end, static_cast<const uint8_t*>(ids_vec_ptr) + sizeof(void*), sizeof(in_end));
    if ((in_begin || in_end) && (!in_begin || !in_end || in_end < in_begin || (in_end - in_begin) > 4096)) {
        orig(char_mgr, ids_vec_ptr);
        return;
    }

    std::unordered_set<int32_t> loaded_ids;
    {
        const auto* all_base = static_cast<const uint8_t*>(char_mgr) + all_off;
        void* const* all_begin = nullptr;
        void* const* all_end = nullptr;
        std::memcpy(&all_begin, all_base + 0, sizeof(all_begin));
        std::memcpy(&all_end, all_base + sizeof(void*), sizeof(all_end));
        if (all_begin && all_end && all_end >= all_begin && static_cast<size_t>(all_end - all_begin) <= 4096) {
            for (auto p = all_begin; p != all_end; ++p) {
                if (!*p) continue;
                int32_t cid = -1;
                std::memcpy(&cid, static_cast<const uint8_t*>(*p) + cid_off, sizeof(cid));
                loaded_ids.insert(cid);
            }
        }
    }

    std::vector<int32_t> merged;
    if (in_begin && in_end) merged.assign(in_begin, in_end);
    const auto partners = store->list();
    bool appended = false;
    {
        std::lock_guard lock(mutex_);
        configure_all_custom_characters_locked(char_mgr, partners);
        for (const auto& rec : partners) {
            if (rec.native_id < kPartnerNativeIdMin || rec.native_id > kPartnerNativeIdMax) continue;
            if (!loaded_ids.contains(rec.native_id)) continue;
            if (std::find(merged.begin(), merged.end(), rec.native_id) == merged.end()) {
                merged.push_back(rec.native_id);
                added_owned_ids_.insert(rec.native_id);
                appended = true;
            }
        }
    }

    in_detour = true;
    struct DetourReset {
        bool& flag;
        ~DetourReset() { flag = false; }
    } reset{in_detour};
    const GameInt32VectorView merged_view{
        merged.data(),
        merged.data() + merged.size(),
        merged.data() + merged.size(),
    };
    orig(char_mgr, appended ? static_cast<const void*>(&merged_view) : ids_vec_ptr);
}

void LivePartnerCatalog::detour_set_character_skill_id(void* character_self, const void* skill_id_str_ptr) {
    if (auto self = g_active_catalog.acquire()) {
        self->handle_set_character_skill_id(character_self, skill_id_str_ptr);
        return;
    }
    if (auto orig = load_chained_fn<SetCharacterSkillIdFn>(g_next_set_char_skill_id)) {
        orig(character_self, skill_id_str_ptr);
    }
}

void LivePartnerCatalog::handle_set_character_skill_id(void* character_self, const void* skill_id_str_ptr) {
    SetCharacterSkillIdFn orig = nullptr;
    size_t cid_off = 12;
    {
        std::lock_guard lock(mutex_);
        orig = set_char_skill_id_hook_.next<SetCharacterSkillIdFn>();
        cid_off = off_char_id_;
    }
    if (!orig) return;
    orig(character_self, skill_id_str_ptr);
    if (!character_self) return;
    int32_t cid = -1;
    std::memcpy(&cid, static_cast<const uint8_t*>(character_self) + cid_off, sizeof(cid));
    if (cid < kPartnerNativeIdMin || cid > kPartnerNativeIdMax) return;
#if defined(__ANDROID__) || defined(__APPLE__)
    std::lock_guard lock(mutex_);
    if (!store_ || !store_->is_open()) return;
    const auto rec = store_->find_by_native_id(cid);
    if (!rec) return;
    void* ability = nullptr;
    std::memcpy(&ability, static_cast<const uint8_t*>(character_self) + off_char_ability_, sizeof(ability));
    if (ability) {
        auto* ab = static_cast<uint8_t*>(ability);
        ab[off_ability_world_only_] = 0;
        ab[off_ability_no_link_play_] = 0;
        ability_to_partner_id_[ability] = rec->id;
    }
#endif
}

void LivePartnerCatalog::detour_update_character_ui(void* dialog_self) {
    if (auto self = g_active_catalog.acquire()) {
        self->handle_update_character_ui(dialog_self);
        return;
    }
    if (auto orig = load_chained_fn<UpdateCharacterUiFn>(g_next_update_char_ui)) {
        orig(dialog_self);
    }
}

void LivePartnerCatalog::handle_update_character_ui(void* dialog_self) {
    UpdateCharacterUiFn orig = nullptr;
    const ArkUiTreeAPI* ui = nullptr;
    PartnerStore* store = nullptr;
    SkillDescResolver skill_resolver;
    size_t cid_off = 12;
    {
        std::lock_guard lock(mutex_);
        orig = update_char_ui_hook_.next<UpdateCharacterUiFn>();
        ui = ui_tree_;
        store = store_;
        skill_resolver = skill_desc_resolver_;
        cid_off = off_char_id_;
    }
    if (!orig) return;
    if (!dialog_self) {
        orig(dialog_self);
        return;
    }

#if defined(__ANDROID__) || defined(__APPLE__)
    auto is_valid_ptr = [](const void* p) noexcept -> bool {
        const auto addr = reinterpret_cast<uintptr_t>(p);
        return addr >= 0x10000u && (addr & (alignof(void*) - 1u)) == 0u;
    };

    // Before calling orig(), ensure the custom Character has up-to-date Lv. 20 / stats / shell skill
    // so Arcaea's own updateCharacterUi natively populates Lv. 20, OVER/STEP/FRAG, exp bar, and SKILL ACTIVE!
    size_t d_cur_off = kDialogCurrentCharOffset;
    size_t d_name_off = kDialogNameLabelOffset;
    size_t d_second_off = kDialogSecondNameLabelOffset;
    size_t d_skill_off = kDialogSkillDescLabelOffset;
    size_t d_illust_off = kDialogIllustLabelOffset;
    {
        std::lock_guard lock(mutex_);
        d_cur_off = off_dialog_current_char_;
        d_name_off = off_dialog_name_label_;
        d_second_off = off_dialog_second_name_label_;
        d_skill_off = off_dialog_skill_desc_label_;
        d_illust_off = off_dialog_illust_label_;
    }
    std::optional<StoredPartnerRecord> custom_rec;
    void* cur_ch = nullptr;
    std::memcpy(&cur_ch, static_cast<const uint8_t*>(dialog_self) + d_cur_off, sizeof(cur_ch));
    if (is_valid_ptr(cur_ch) && store && store->is_open()) {
        int32_t cid = -1;
        std::memcpy(&cid, static_cast<const uint8_t*>(cur_ch) + cid_off, sizeof(cid));
        if (cid >= kPartnerNativeIdMin && cid <= kPartnerNativeIdMax) {
            custom_rec = store->find_by_native_id(cid);
            if (custom_rec) {
                std::lock_guard lock(mutex_);
                configure_character_instance_locked(cur_ch, *custom_rec);
            }
        }
    }

    orig(dialog_self);

    if (!custom_rec || !ui || !ui->wrap_borrowed_node || !ui->set_handle_text) return;

    auto set_raw_label = [&](size_t offset, const std::string& text) {
        void* raw_lbl = nullptr;
        std::memcpy(&raw_lbl, static_cast<const uint8_t*>(dialog_self) + offset, sizeof(raw_lbl));
        if (!is_valid_ptr(raw_lbl)) return;
        if (ui->inspect_node) {
            ArkUiNodeInfo check{};
            if (!ui->inspect_node(raw_lbl, &check)) return;
        }
        const uint64_t h = ui->wrap_borrowed_node(raw_lbl, dialog_self);
        if (h != 0) {
            (void)ui->set_handle_text(h, text.c_str());
        }
    };

    const std::string display_name = custom_rec->name.empty() ? custom_rec->id : custom_rec->name;
    set_raw_label(d_name_off, display_name);
    set_raw_label(d_second_off, custom_rec->title);
    // When custom_rec->title is non-empty, nudge name_label +8px to match vanilla's
    // two-line top-right header positioning (updateCharacterUi uses -119 vs -127).
    if (!custom_rec->title.empty() && ui->inspect_node && ui->set_handle_position) {
        void* raw_name = nullptr;
        std::memcpy(&raw_name, static_cast<const uint8_t*>(dialog_self) + d_name_off, sizeof(raw_name));
        if (is_valid_ptr(raw_name)) {
            ArkUiNodeInfo ni{};
            if (ui->inspect_node(raw_name, &ni)) {
                const uint64_t h = ui->wrap_borrowed_node(raw_name, dialog_self);
                if (h != 0) (void)ui->set_handle_position(h, ni.x, ni.y + 8.0f);
            }
        }
    }

    std::string skill_desc = skill_resolver ? skill_resolver(*custom_rec) : custom_rec->skill_description;
    if (skill_desc.empty() && !custom_rec->flavor_quote.empty()) {
        skill_desc = custom_rec->flavor_quote;
    }
    set_raw_label(d_skill_off, skill_desc.empty() ? "-" : skill_desc);
    set_raw_label(d_illust_off, "");
#else
    (void)ui;
    (void)store;
    (void)skill_resolver;
    (void)cid_off;
    orig(dialog_self);
#endif
}

void LivePartnerCatalog::sync_partner_select_dialog_ui(void* dialog_self) {
    if (!dialog_self) return;
#if defined(__ANDROID__) || defined(__APPLE__)
    const ArkUiTreeAPI* ui = nullptr;
    PartnerStore* store = nullptr;
    SkillDescResolver skill_resolver;
    uintptr_t get_mgr_va = 0;
    size_t all_off = 24;
    size_t cid_off = 12;
    size_t d_cur_off = kDialogCurrentCharOffset;
    size_t d_name_off = kDialogNameLabelOffset;
    size_t d_second_off = kDialogSecondNameLabelOffset;
    size_t d_skill_off = kDialogSkillDescLabelOffset;
    size_t d_illust_off = kDialogIllustLabelOffset;
    {
        std::lock_guard lock(mutex_);
        ui = ui_tree_;
        store = store_;
        skill_resolver = skill_desc_resolver_;
        get_mgr_va = fn_get_char_mgr_;
        all_off = off_all_chars_;
        cid_off = off_char_id_;
        d_cur_off = off_dialog_current_char_;
        d_name_off = off_dialog_name_label_;
        d_second_off = off_dialog_second_name_label_;
        d_skill_off = off_dialog_skill_desc_label_;
        d_illust_off = off_dialog_illust_label_;
    }
    if (!ui || !ui->inspect_node || !ui->wrap_borrowed_node || !ui->set_handle_text ||
        !store || !store->is_open()) {
        return;
    }

    // `PartnerSelectDialog` is an outer wrapper; the Character* & Label* fields live on its
    // `PartnerSelectDialogASide` child! Resolve & verify RTTI before reading ANY field offset.
    void* aside = nullptr;
    {
        ArkUiNodeInfo dinfo{};
        if (ui->inspect_node(dialog_self, &dinfo) &&
            std::strstr(dinfo.rtti_class, "PartnerSelectDialogASide") != nullptr) {
            aside = dialog_self;
        } else if (ui->find_by_rtti) {
            void* found = ui->find_by_rtti(dialog_self, "PartnerSelectDialogASide", 6);
            ArkUiNodeInfo ainfo{};
            if (found && ui->inspect_node(found, &ainfo) &&
                std::strstr(ainfo.rtti_class, "PartnerSelectDialogASide") != nullptr) {
                aside = found;
            }
        }
    }
    if (!aside) return;

    auto is_valid_ptr = [](const void* p) noexcept -> bool {
        const auto addr = reinterpret_cast<uintptr_t>(p);
        return addr >= 0x10000u && (addr & (alignof(void*) - 1u)) == 0u;
    };

    void* cur_ch = nullptr;
    std::memcpy(&cur_ch, static_cast<const uint8_t*>(aside) + d_cur_off, sizeof(cur_ch));
    if (!is_valid_ptr(cur_ch)) return;

    // Verify `cur_ch` is a genuine live Character* inside CharacterManager::all_characters
    // before dereferencing `cur_ch + cid_off` (prevents any uninitialized/dangling field crash).
    bool verified_char = false;
    if (get_mgr_va != 0) {
        auto get_mgr = reinterpret_cast<GetCharacterManagerFn>(get_mgr_va);
        if (void* mgr = get_mgr()) {
            void** vec_begin = nullptr;
            void** vec_end = nullptr;
            std::memcpy(&vec_begin, static_cast<const uint8_t*>(mgr) + all_off, sizeof(vec_begin));
            std::memcpy(&vec_end, static_cast<const uint8_t*>(mgr) + all_off + sizeof(void*), sizeof(vec_end));
            if (is_valid_ptr(vec_begin) && is_valid_ptr(vec_end) && vec_end >= vec_begin &&
                static_cast<size_t>(vec_end - vec_begin) <= 4096u) {
                for (void** it = vec_begin; it != vec_end; ++it) {
                    if (*it == cur_ch) {
                        verified_char = true;
                        break;
                    }
                }
            }
        }
    }
    if (!verified_char) return;

    int32_t cid = -1;
    std::memcpy(&cid, static_cast<const uint8_t*>(cur_ch) + cid_off, sizeof(cid));

    auto read_raw_label_ptr = [&](size_t offset) -> void* {
        void* p = nullptr;
        std::memcpy(&p, static_cast<const uint8_t*>(aside) + offset, sizeof(p));
        if (!is_valid_ptr(p)) return nullptr;
        ArkUiNodeInfo check{};
        if (!ui->inspect_node(p, &check)) return nullptr;
        return p;
    };

    if (cid < kPartnerNativeIdMin || cid > kPartnerNativeIdMax) {
        std::lock_guard lock(mutex_);
        if (last_dialog_raw_ == aside && last_dialog_patched_cid_ >= kPartnerNativeIdMin &&
            has_dialog_name_base_y_ && ui->set_handle_position) {
            if (void* raw_name = read_raw_label_ptr(d_name_off)) {
                ArkUiNodeInfo ni{};
                if (ui->inspect_node(raw_name, &ni)) {
                    const uint64_t h = ui->wrap_borrowed_node(raw_name, aside);
                    if (h != 0) (void)ui->set_handle_position(h, ni.x, dialog_name_base_y_);
                }
            }
        }
        last_dialog_patched_cid_ = cid;
        return;
    }

    const auto rec = store->find_by_native_id(cid);
    if (!rec) return;

    {
        std::lock_guard lock(mutex_);
        configure_character_instance_locked(cur_ch, *rec);
    }

    const std::string display_name = rec->name.empty() ? rec->id : rec->name;
    std::string skill_desc = skill_resolver ? skill_resolver(*rec) : rec->skill_description;
    if (skill_desc.empty() && !rec->flavor_quote.empty()) {
        skill_desc = rec->flavor_quote;
    }
    const std::string expected_skill = skill_desc.empty() ? "-" : skill_desc;

    auto get_raw_label_text = [&](void* raw_lbl) -> std::string {
        if (!raw_lbl || !ui->get_handle_text) return {};
        const uint64_t h = ui->wrap_borrowed_node(raw_lbl, aside);
        if (h == 0) return {};
        char buf[512]{};
        size_t len = 0;
        if (!ui->get_handle_text(h, buf, sizeof(buf), &len)) return {};
        return std::string(buf);
    };

    void* raw_name = read_raw_label_ptr(d_name_off);
    void* raw_skill = read_raw_label_ptr(d_skill_off);
    const bool text_stale = (raw_name && get_raw_label_text(raw_name) != display_name) ||
                            (raw_skill && get_raw_label_text(raw_skill) != expected_skill);

    bool need_patch = text_stale;
    float base_y = 0.0f;
    bool have_base_y = false;
    {
        std::lock_guard lock(mutex_);
        if (last_dialog_raw_ != aside) {
            last_dialog_raw_ = aside;
            last_dialog_patched_cid_ = -1;
            last_dialog_patched_rev_ = 0;
            has_dialog_name_base_y_ = false;
            dialog_name_base_y_ = 0.0f;
            need_patch = true;
        }
        if (last_dialog_patched_cid_ != cid || last_dialog_patched_rev_ != rec->revision) {
            need_patch = true;
        }
        if (!has_dialog_name_base_y_ && raw_name) {
            ArkUiNodeInfo ni{};
            if (ui->inspect_node(raw_name, &ni)) {
                dialog_name_base_y_ = ni.y;
                has_dialog_name_base_y_ = true;
            }
        }
        base_y = dialog_name_base_y_;
        have_base_y = has_dialog_name_base_y_;
        if (need_patch) {
            last_dialog_patched_cid_ = cid;
            last_dialog_patched_rev_ = rec->revision;
        }
    }
    if (!need_patch) return;

    auto set_raw_label = [&](size_t offset, const std::string& text) {
        void* raw_lbl = read_raw_label_ptr(offset);
        if (!raw_lbl) return;
        const uint64_t h = ui->wrap_borrowed_node(raw_lbl, aside);
        if (h != 0) (void)ui->set_handle_text(h, text.c_str());
    };

    set_raw_label(d_name_off, display_name);
    set_raw_label(d_second_off, rec->title);
    if (have_base_y && raw_name && ui->set_handle_position) {
        ArkUiNodeInfo ni{};
        if (ui->inspect_node(raw_name, &ni)) {
            const uint64_t h = ui->wrap_borrowed_node(raw_name, aside);
            if (h != 0) {
                (void)ui->set_handle_position(h, ni.x, base_y + (rec->title.empty() ? 0.0f : 8.0f));
            }
        }
    }
    set_raw_label(d_skill_off, expected_skill);
    set_raw_label(d_illust_off, "");
#endif
}

std::optional<std::string> LivePartnerCatalog::resolve_ability_description(const void* ability_ptr) const {
    if (!ability_ptr) return std::nullopt;
    std::string partner_id;
    PartnerStore* store = nullptr;
    SkillDescResolver resolver;
    {
        std::lock_guard lock(mutex_);
        auto it = ability_to_partner_id_.find(ability_ptr);
        if (it == ability_to_partner_id_.end()) return std::nullopt;
        partner_id = it->second;
        store = store_;
        resolver = skill_desc_resolver_;
    }
    if (!store || !store->is_open()) return std::nullopt;
    const auto rec = store->get(partner_id);
    if (!rec) return std::nullopt;
    std::string desc = resolver ? resolver(*rec) : rec->skill_description;
    if (desc.empty()) desc = rec->flavor_quote;
    if (desc.empty()) return std::nullopt;
    return desc;
}

bool LivePartnerCatalog::is_injection_allowed(ArkSandboxMode sandbox,
                                              ArkNetworkMode network,
                                              bool native_catalog_toggle) noexcept {
    if (!native_catalog_toggle) return false;
    return sandbox == ARK_SANDBOX_OFFLINE ||
           network == ARK_NET_MODE_OFFLINE ||
           network == ARK_NET_MODE_COMMUNITY;
}

bool LivePartnerCatalog::synthesize_characters_json(std::string_view original_json,
                                                    const std::vector<StoredPartnerRecord>& partners,
                                                    const PartnerGlobalToggles& toggles,
                                                    std::string& out_merged_json,
                                                    std::string* out_err) {
    // Strip optional UTF-8 BOM and surrounding whitespace.
    if (original_json.size() >= 3 &&
        static_cast<unsigned char>(original_json[0]) == 0xEF &&
        static_cast<unsigned char>(original_json[1]) == 0xBB &&
        static_cast<unsigned char>(original_json[2]) == 0xBF) {
        original_json.remove_prefix(3);
    }
    while (!original_json.empty() &&
           (original_json.front() == ' ' || original_json.front() == '\t' ||
            original_json.front() == '\r' || original_json.front() == '\n')) {
        original_json.remove_prefix(1);
    }
    while (!original_json.empty() &&
           (original_json.back() == ' ' || original_json.back() == '\t' ||
            original_json.back() == '\r' || original_json.back() == '\n')) {
        original_json.remove_suffix(1);
    }

    if (original_json.empty()) {
        original_json = "[]";
    }
    if (original_json.front() != '[' || original_json.back() != ']') {
        if (out_err) *out_err = "original char/characters.json is not a top-level JSON array";
        return false;
    }

    // Check if the original array is empty (only whitespace between '[' and ']').
    std::string_view inner = original_json.substr(1, original_json.size() - 2);
    while (!inner.empty() &&
           (inner.front() == ' ' || inner.front() == '\t' ||
            inner.front() == '\r' || inner.front() == '\n')) {
        inner.remove_prefix(1);
    }
    const bool orig_empty = inner.empty();

    std::string merged;
    merged.reserve(original_json.size() + partners.size() * 384 + 64);
    merged.append(original_json.substr(0, original_json.size() - 1));

    bool need_comma = !orig_empty;
    for (const auto& rec : partners) {
        if (rec.native_id < kPartnerNativeIdMin || rec.native_id > kPartnerNativeIdMax) continue;
        if (need_comma) merged.push_back(',');
        need_comma = true;
        merged.push_back('\n');
        merged.append(json_serialize(build_native_character_entry(rec, toggles)));
    }
    merged.push_back('\n');
    merged.push_back(']');

    // Validate the synthesized JSON before returning so we never corrupt native loading.
    JsonValue verify;
    std::string perr;
    if (!json_parse(merged, verify, &perr) || !verify.is_array()) {
        if (out_err) *out_err = "synthesized characters.json failed validation: " + perr;
        return false;
    }
    out_merged_json = std::move(merged);
    return true;
}

bool LivePartnerCatalog::set_catalog_guard_locked(bool active) {
    catalog_guard_requested_ = active;
    return services_ && ARK_API_HAS_FIELD(services_, ArkRuntimeServicesAPI, isolation_set_partner_catalog_active) &&
           services_->isolation_set_partner_catalog_active && services_->isolation_set_partner_catalog_active(active);
}

void LivePartnerCatalog::unmount_all() {
    std::unique_lock lock(mutex_);
    native_catalog_allowed_ = false;
    // Do not disarm profile protection until the native selector has stopped
    // exposing our slots. Unmounting VFS files alone leaves its cache intact.
    if (!added_owned_ids_.empty()) {
        (void)sync_native_character_manager_locked(lock, {});
    }
    if (catalog_guard_requested_ && added_owned_ids_.empty() && set_native_selection_locked(-1)) {
        (void)set_catalog_guard_locked(false);
    }
    offline_partner_ui_patch_.reset();
    if (sdk_ && sdk_->bound() && sdk_->vfs() && sdk_->vfs()->unmount_scoped) {
        for (const auto& scope : mounted_scopes_) {
            sdk_->vfs()->unmount_scoped(sdk_->ctx(), scope.c_str());
        }
    }
    mounted_scopes_.clear();
    catalog_mounted_ = false;
    pending_catalog_merge_ = false;
    pending_char_mgr_sync_ = false;
    injected_count_ = 0;
    if (services_ && services_->vfs_purge_game_path_cache) {
        services_->vfs_purge_game_path_cache();
    }
}

void LivePartnerCatalog::on_gl_scene_ready(std::string_view scene_name,
                                           bool user_data_ready,
                                           ArkSandboxMode sandbox,
                                           ArkNetworkMode network) {
    bool should_retry_merge = false;
    bool should_sync_mgr = false;
    std::vector<StoredPartnerRecord> partners;
    {
        std::lock_guard lock(mutex_);
        gl_ready_ = true;
        // StartScene::init runs before GameManager::user_data (+0x78) is constructed.
        // Only mark user_data_ready_ once we are past StartScene AND UserData/CharacterManager is live!
        if (user_data_ready && scene_name != "StartScene") {
            user_data_ready_ = true;
        }
        should_retry_merge = pending_catalog_merge_;
        if (!should_retry_merge && user_data_ready_ && catalog_mounted_ && native_catalog_allowed_ &&
            store_ && store_->is_open() &&
            (pending_char_mgr_sync_ || scene_name == "MainMenuScene" || scene_name == "PartnerSelectDialog")) {
            should_sync_mgr = true;
            partners = store_->list();
        }
    }
    if (should_retry_merge) {
        (void)rebuild_and_mount(sandbox, network);
    } else if (should_sync_mgr) {
        std::unique_lock lock(mutex_);
        if (sync_native_character_manager_locked(lock, partners)) {
            pending_char_mgr_sync_ = false;
        }
    }
}

bool LivePartnerCatalog::sync_native_character_manager_locked(
    std::unique_lock<std::mutex>& lock,
    const std::vector<StoredPartnerRecord>& partners) {
    if (!gl_ready_ || !user_data_ready_ || !fn_get_char_mgr_ ||
        (!set_owned_chars_hook_ && !fn_set_owned_chars_)) {
        return false;
    }
    SetOwnedCharactersFn set_owned_fn = set_owned_chars_hook_
                                            ? set_owned_chars_hook_.next<SetOwnedCharactersFn>()
                                            : reinterpret_cast<SetOwnedCharactersFn>(fn_set_owned_chars_);
    if (!set_owned_fn) return false;
    void* char_mgr = reinterpret_cast<GetCharacterManagerFn>(fn_get_char_mgr_)();
    if (!char_mgr) return false;

    // Keep custom Character runtime stats (Lv. 20, frag/step/over) & shell skill synchronized.
    configure_all_custom_characters_locked(char_mgr, partners);

    // Inspect CharacterManager's loaded `all_characters` vector so we ONLY add custom native IDs
    // into `owned_ids` when CharacterManager actually materialized their Character objects from
    // the merged `char/characters.json`. Never inject an unknown ID into `owned_ids`!
    std::unordered_set<int32_t> loaded_ids;
    {
        const auto* all_base = static_cast<const uint8_t*>(char_mgr) + off_all_chars_;
        void* const* all_begin = nullptr;
        void* const* all_end = nullptr;
        std::memcpy(&all_begin, all_base + 0, sizeof(all_begin));
        std::memcpy(&all_end, all_base + sizeof(void*), sizeof(all_end));
        if (all_begin && all_end && all_end >= all_begin) {
            const size_t n = static_cast<size_t>(all_end - all_begin);
            if (n > 0 && n <= 4096) {
                for (size_t i = 0; i < n; ++i) {
                    const void* ch = all_begin[i];
                    if (!ch) continue;
                    int32_t cid = -1;
                    std::memcpy(&cid, static_cast<const uint8_t*>(ch) + off_char_id_, sizeof(cid));
                    loaded_ids.insert(cid);
                }
            }
        }
    }
    if (loaded_ids.empty()) return false;

    // Read current owned_ids std::vector<int32_t> safely on Android/iOS libc++ ABI
    // (3 pointers: begin, end, cap at char_mgr + off_owned_ids_).
    const auto* base = static_cast<const uint8_t*>(char_mgr) + off_owned_ids_;
    const int32_t* begin_ptr = nullptr;
    const int32_t* end_ptr = nullptr;
    std::memcpy(&begin_ptr, base + 0, sizeof(begin_ptr));
    std::memcpy(&end_ptr, base + sizeof(void*), sizeof(end_ptr));

    std::vector<int32_t> merged_ids;
    if (begin_ptr || end_ptr) {
        if (!begin_ptr || !end_ptr || end_ptr < begin_ptr) return false;
        const size_t count = static_cast<size_t>(end_ptr - begin_ptr);
        if (count > 4096) return false;
        merged_ids.assign(begin_ptr, end_ptr);
    }
    std::unordered_set<int32_t> wanted;
    for (const auto& rec : partners) {
        if (rec.native_id < kPartnerNativeIdMin || rec.native_id > kPartnerNativeIdMax) continue;
        if (loaded_ids.contains(rec.native_id)) wanted.insert(rec.native_id);
    }
    bool changed = std::erase_if(merged_ids, [&](int32_t id) {
        return added_owned_ids_.contains(id) && !wanted.contains(id);
    }) != 0;
    std::erase_if(added_owned_ids_, [&](int32_t id) { return !wanted.contains(id); });
    for (const auto& rec : partners) {
        if (!wanted.contains(rec.native_id)) continue;
        if (std::find(merged_ids.begin(), merged_ids.end(), rec.native_id) == merged_ids.end()) {
            merged_ids.push_back(rec.native_id);
            added_owned_ids_.insert(rec.native_id);
            changed = true;
        }
    }
    if (changed) {
        const GameInt32VectorView merged_view{
            merged_ids.data(),
            merged_ids.data() + merged_ids.size(),
            merged_ids.data() + merged_ids.size(),
        };
        const size_t all_count = loaded_ids.size();
        const size_t owned_count = merged_ids.size();
        lock.unlock();
        set_owned_fn(char_mgr, &merged_view);
        lock.lock();
        if (sdk_) {
            sdk_->log(ARK_LOG_INFO, "PartnerCatalog",
                      "Synced native CharacterManager owned_ids (all_chars=" + std::to_string(all_count) +
                          ", owned=" + std::to_string(owned_count) + ")");
        }
    }
    return partners.empty() || !wanted.empty();
}

bool LivePartnerCatalog::restore_native_selection() {
    std::lock_guard lock(mutex_);
    return !catalog_guard_requested_ || set_native_selection_locked(-1);
}

bool LivePartnerCatalog::select_native_partner(int32_t native_id) {
    std::lock_guard lock(mutex_);
    if (native_id < 0 || !catalog_mounted_ || !native_catalog_allowed_) return false;
    return set_native_selection_locked(native_id);
}

bool LivePartnerCatalog::set_native_selection_locked(int32_t native_id) {
    // Restore the last official selection only while a custom slot is still selected.
    const bool restore = native_id < 0;
    if (!gl_ready_ || !user_data_ready_ || !fn_get_char_mgr_) return restore;
    void* mgr = reinterpret_cast<GetCharacterManagerFn>(fn_get_char_mgr_)();
    if (!mgr) return false;
    auto* base = static_cast<uint8_t*>(mgr);
    const auto id_of = [&](const void* ch) {
        int32_t id = -1;
        if (ch) std::memcpy(&id, static_cast<const uint8_t*>(ch) + off_char_id_, sizeof(id));
        return id;
    };
    void* selected = nullptr;
    std::memcpy(&selected, base + off_selected_char_, sizeof(selected));
    const auto current = id_of(selected);
    if (restore && (current < kPartnerNativeIdMin || current > kPartnerNativeIdMax)) return true;
    const auto wanted = restore ? previous_official_id_ : native_id;
    void* const* begin = nullptr;
    void* const* end = nullptr;
    std::memcpy(&begin, base + off_all_chars_, sizeof(begin));
    std::memcpy(&end, base + off_all_chars_ + sizeof(void*), sizeof(end));
    if (!begin || !end || end <= begin || end - begin > 4096) return false;
    void* target = nullptr;
    for (auto p = begin; p != end; ++p) {
        const auto id = id_of(*p);
        if (id == wanted) { target = *p; break; }
        if (restore && id == 0) target = *p;
    }
    if (!target) return false;
    if (current >= 0 && current < kPartnerNativeIdMin) previous_official_id_ = current;
    std::memcpy(base + off_selected_char_, &target, sizeof(target));
    return true;
}

int32_t LivePartnerCatalog::get_native_selected_partner() const {
    std::lock_guard lock(mutex_);
    if (!gl_ready_ || !user_data_ready_ || !fn_get_char_mgr_) return -1;
    void* char_mgr = reinterpret_cast<GetCharacterManagerFn>(fn_get_char_mgr_)();
    if (!char_mgr) return -1;
    const void* sel_ch = nullptr;
    std::memcpy(&sel_ch, static_cast<const uint8_t*>(char_mgr) + off_selected_char_, sizeof(sel_ch));
    if (!sel_ch) return -1;
    int32_t cid = -1;
    std::memcpy(&cid, static_cast<const uint8_t*>(sel_ch) + off_char_id_, sizeof(cid));
    return cid;
}

bool LivePartnerCatalog::rebuild_and_mount(ArkSandboxMode sandbox, ArkNetworkMode network) {
    PartnerGlobalToggles toggles{};
    std::vector<StoredPartnerRecord> partners;
    std::filesystem::path store_root;
    std::string cached_orig;
    bool is_live_game = false;
    {
        std::lock_guard lock(mutex_);
        if (!store_ || !store_->is_open()) return false;
        toggles = store_->global_toggles();
        partners = store_->list();
        store_root = store_->root_dir();
        cached_orig = cached_orig_json_;
        const bool has_rtti = sdk_ && sdk_->bound() && sdk_->hook() &&
                              sdk_->hook()->get_rtti_class_count &&
                              sdk_->hook()->get_rtti_class_count(sdk_->ctx()) > 0;
        is_live_game = (fn_get_char_mgr_ != 0) || has_rtti;
#if defined(__ANDROID__) || defined(__APPLE__)
        // Missing profile bindings on a device cannot be treated as a test host.
        is_live_game = true;
#endif
    }

    if (!is_injection_allowed(sandbox, network, toggles.native_catalog_enabled) || partners.empty()) {
        unmount_all();
        return false;
    }

    // Read original char/characters.json via VFS raw reader (two-pass sizing).
    // CRITICAL FAIL-CLOSED INVARIANT: In a live game binary, NEVER overwrite `char/characters.json`
    // with an empty base "[]" if FileUtils is not ready yet — wiping official characters causes
    // an immediate crash when MainMenuScene loads the player's partner!
    // Once read successfully, cache a clean disk copy at `_merged/original_characters.json` so
    // subsequent launches can mount the merged catalog at boot t=0 before StartScene even runs.
    const auto orig_cache_path = store_root / "_merged" / "original_characters.json";
    std::string orig_json;
    bool have_real_orig = false;
    bool refreshed_from_vfs = false;
    if (services_ && ARK_API_HAS_FIELD(services_, ArkRuntimeServicesAPI, vfs_read_original_string) &&
        services_->vfs_read_original_string) {
        for (const char* cand : {"char/characters.json", "assets/char/characters.json"}) {
            size_t need_len = 0;
            if (services_->vfs_read_original_string(cand, nullptr, 0, &need_len) && need_len > 16) {
                std::string buf(need_len + 1, '\0');
                size_t got = 0;
                if (services_->vfs_read_original_string(cand, buf.data(), buf.size(), &got) && got > 16) {
                    buf.resize(got);
                    if (buf.find("character_id") != std::string::npos) {
                        orig_json = std::move(buf);
                        have_real_orig = true;
                        refreshed_from_vfs = true;
                        break;
                    }
                }
            }
        }
    }
    if (!have_real_orig && !cached_orig.empty()) {
        orig_json = std::move(cached_orig);
        have_real_orig = true;
    }
    if (!have_real_orig) {
        std::string disk_orig;
        if (PartnerStore::read_text_file(orig_cache_path, disk_orig) &&
            disk_orig.size() > 1000 && disk_orig.find("character_id") != std::string::npos) {
            orig_json = std::move(disk_orig);
            have_real_orig = true;
        }
    }
    if (refreshed_from_vfs && orig_json.size() > 1000) {
        (void)PartnerStore::atomic_write_file(orig_cache_path, orig_json);
    }

    bool protected_catalog = false;
    {
        std::lock_guard lock(mutex_);
        protected_catalog = set_catalog_guard_locked(true) || !is_live_game;
        native_catalog_allowed_ = protected_catalog;
    }
    // Keep local art accessible on unsupported builds, but expose no native
    // character slots without a verified HTTP send guard.
    const bool can_mount_merged_json = protected_catalog && (have_real_orig || !is_live_game);
    std::string merged_json;
    const auto merged_path = store_root / "_merged" / "characters.json";
    bool wrote_merged_json = false;
    if (can_mount_merged_json) {
        if (!synthesize_characters_json(have_real_orig ? orig_json : "[]", partners, toggles, merged_json)) {
            return false;
        }
        if (!PartnerStore::atomic_write_file(merged_path, merged_json)) {
            return false;
        }
        wrote_merged_json = true;
    }

    std::unique_lock lock(mutex_);
    if (!sdk_ || !sdk_->bound()) return false;
    if (have_real_orig && cached_orig_json_.empty()) {
        cached_orig_json_ = orig_json;
    }

    // Clear previous scopes cleanly before remounting.
    if (sdk_->vfs() && sdk_->vfs()->unmount_scoped) {
        for (const auto& scope : mounted_scopes_) {
            sdk_->vfs()->unmount_scoped(sdk_->ctx(), scope.c_str());
        }
    }
    mounted_scopes_.clear();

    if (sdk_->vfs() && sdk_->vfs()->mount_file_scoped) {
        if (wrote_merged_json) {
            const std::string merged_str = merged_path.string();
            if (sdk_->vfs()->mount_file_scoped(sdk_->ctx(), kMergedCatalogScope, 270,
                                               "char/characters.json", merged_str.c_str())) {
                mounted_scopes_.insert(kMergedCatalogScope);
            }
        }

        // Always mount isolated custom partner assets (10000..19999) so Partner Studio previews
        // and native textures resolve immediately without ever touching official characters.
        for (const auto& rec : partners) {
            if (rec.native_id < kPartnerNativeIdMin || rec.native_id > kPartnerNativeIdMax) continue;
            const std::string nid = std::to_string(rec.native_id);
            const std::string scope = "partner_native." + nid;

            auto mount_if_exists = [&](const std::string& vpath, const std::filesystem::path& hpath) {
                std::error_code ec;
                if (hpath.empty() || !std::filesystem::is_regular_file(hpath, ec)) return;
                const std::string hs = hpath.string();
                (void)sdk_->vfs()->mount_file_scoped(sdk_->ctx(), scope.c_str(), 265, vpath.c_str(), hs.c_str());
            };

            const auto standing_p = store_->resolve_asset_path(rec, rec.standing_art);
            const auto awakened_p = rec.awakened_art.empty()
                                        ? standing_p
                                        : store_->resolve_asset_path(rec, rec.awakened_art);
            const auto primary_p = (rec.awakened && !awakened_p.empty()) ? awakened_p : standing_p;
            const auto icon_p = rec.icon.empty()
                                    ? primary_p
                                    : store_->resolve_asset_path(rec, rec.icon);

            if (!primary_p.empty()) {
                mount_if_exists("char/1080/" + nid + ".png", primary_p);
                mount_if_exists("char/" + nid + ".png", primary_p);
                mount_if_exists("char/1080/" + nid + "o.png", primary_p);
                mount_if_exists("char/" + nid + "o.png", primary_p);
            }
            if (!awakened_p.empty()) {
                mount_if_exists("char/1080/" + nid + "u.png", awakened_p);
                mount_if_exists("char/" + nid + "u.png", awakened_p);
            }
            if (!icon_p.empty()) {
                mount_if_exists("char/" + nid + "_icon.png", icon_p);
                mount_if_exists("char/1080/" + nid + "_icon.png", icon_p);
                mount_if_exists("char/" + nid + "u_icon.png", icon_p);
                mount_if_exists("char/1080/" + nid + "u_icon.png", icon_p);
                mount_if_exists("char/" + nid + "o_icon.png", icon_p);
                mount_if_exists("char/1080/" + nid + "o_icon.png", icon_p);
            }

            const auto pdir = store_->partner_dir(rec.id);
            if (!pdir.empty()) {
                mount_dir_safe_assets(*sdk_, scope, pdir / "spine", "models/char/" + nid);
                mount_dir_safe_assets(*sdk_, scope, pdir / "spine_uncap", "models/char/" + nid + "u");
                mount_dir_safe_assets(*sdk_, scope, pdir / "voices", "voice/char_" + nid);
            }
            mounted_scopes_.insert(scope);
        }
    }

    wrote_merged_json = wrote_merged_json && mounted_scopes_.contains(kMergedCatalogScope);
    if (wrote_merged_json) {
        if (!offline_partner_ui_patch_ && sdk_->binding() && sdk_->binding()->has_code_patch &&
            sdk_->binding()->has_code_patch(sdk_->ctx(), "CommunityMode.offline_partner_ui")) {
            offline_partner_ui_patch_ = sdk_->apply_code_patch("CommunityMode.offline_partner_ui");
        }
        if (user_data_ready_) {
            pending_char_mgr_sync_ = !sync_native_character_manager_locked(lock, partners);
        } else {
            pending_char_mgr_sync_ = true;
        }
        if (!sdk_ || !sdk_->bound()) return false;
        merged_json_path_ = merged_path.string();
        pending_catalog_merge_ = false;
        catalog_mounted_ = true;
        sdk_->log(ARK_LOG_INFO, "PartnerCatalog",
                  "Mounted merged char/characters.json (" + std::to_string(merged_json.size()) +
                      " bytes, custom=" + std::to_string(partners.size()) + ")");
    } else {
        // Defer char/characters.json merge until GL/FileUtils is ready; never corrupt official table!
        pending_catalog_merge_ = protected_catalog || !gl_ready_;
        catalog_mounted_ = false;
        sdk_->log(protected_catalog ? ARK_LOG_INFO : ARK_LOG_WARN, "PartnerCatalog",
                  protected_catalog ? "Deferred char/characters.json until FileUtils is ready"
                                    : "HTTP guard unavailable, using local partner assets only");
    }

    if (services_ && services_->vfs_purge_game_path_cache) {
        services_->vfs_purge_game_path_cache();
    }
    if (gl_ready_ && ui_tree_ && ARK_API_HAS_FIELD(ui_tree_, ArkUiTreeAPI, purge_unused_textures) &&
        ui_tree_->purge_unused_textures) {
        (void)ui_tree_->purge_unused_textures();
    }

    injected_count_ = static_cast<uint32_t>(partners.size());
    return wrote_merged_json;
}

void LivePartnerCatalog::update_isolation_guard(ArkSandboxMode sandbox,
                                                ArkNetworkMode network,
                                                std::string_view selected_custom_id) {
    std::lock_guard lock(mutex_);
    if (!services_ ||
        !ARK_API_HAS_FIELD(services_, ArkRuntimeServicesAPI, isolation_set_custom_partner_active) ||
        !services_->isolation_set_custom_partner_active) {
        return;
    }
    if (selected_custom_id.empty() || !store_ || !store_->is_open()) {
        (void)services_->isolation_set_custom_partner_active(false, -1);
        return;
    }
    const auto rec = store_->get(selected_custom_id);
    if (!rec || rec->native_id < kPartnerNativeIdMin) {
        (void)services_->isolation_set_custom_partner_active(false, -1);
        return;
    }
    // Always arm defense-in-depth HTTP character sync guard whenever a custom partner is active
    // AND native catalog is enabled (or in Offline/Community mode).
    const bool allow = is_injection_allowed(sandbox, network, store_->global_toggles().native_catalog_enabled);
    (void)services_->isolation_set_custom_partner_active(allow, allow ? rec->native_id : -1);
}

bool LivePartnerCatalog::is_catalog_mounted() const noexcept {
    std::lock_guard lock(mutex_);
    return catalog_mounted_;
}

bool LivePartnerCatalog::is_community_symbols_ready() const noexcept {
    std::lock_guard lock(mutex_);
    return fn_get_char_mgr_ != 0 && fn_set_owned_chars_ != 0;
}

bool LivePartnerCatalog::is_init_character_hooked() const noexcept {
    std::lock_guard lock(mutex_);
    return static_cast<bool>(init_char_hook_);
}

bool LivePartnerCatalog::is_update_character_ui_hooked() const noexcept {
    std::lock_guard lock(mutex_);
    return static_cast<bool>(update_char_ui_hook_);
}

uint32_t LivePartnerCatalog::injected_partner_count() const noexcept {
    std::lock_guard lock(mutex_);
    return injected_count_;
}

std::string LivePartnerCatalog::last_merged_json_path() const {
    std::lock_guard lock(mutex_);
    return merged_json_path_;
}

} // namespace ark_partners_ext
