/**
 * Standalone First-Party Custom Partners & Polymorphic CharacterAbility Extension (`ark.partners`).
 *
 * Compiles strictly against `sdk/c_api/` ONLY with zero links to any internal
 * ArkModLoader library. Exports ONLY the three frozen plugin entry symbols:
 * `ark_mod_min_api_version`, `ark_mod_init`, `ark_mod_shutdown`.
 */

#include "partners_engine.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <memory>
#include <type_traits>
#include <unordered_set>

namespace ark_partners_ext {
namespace {

constexpr size_t kMaxAbilityVtables = 256;
constexpr uint32_t kEaseInCubic = 4u;
constexpr uint32_t kEaseOutCubic = 5u;

// 24-byte trivially-copyable ABI mirror of Android/iOS 64-bit libc++ std::string
// return value (passed via ARM64 X8 indirect return buffer). Populated exclusively
// through host `services_->init_game_std_string` so heap ownership stays inside
// the game's allocator and never crosses DSO boundaries.
struct alignas(8) RawGameStdString {
    uint8_t bytes[24]{};
};
static_assert(sizeof(RawGameStdString) == 24);
static_assert(alignof(RawGameStdString) == 8);
static_assert(std::is_trivially_copyable_v<RawGameStdString>);

using GaugeTypeFn = int32_t (*)(void* self);
using GaugeVisualFn = int32_t (*)(void* self);
using ExtraLostFn = float (*)(void* self, void* a1, void* a2);
using DrainIntervalFn = float (*)(void* self);
using AbilityGetDescFn = RawGameStdString (*)(void* self);
using CutinOnEnterFn = void (*)(void* self);

struct VtableNextEntry {
    std::atomic<uintptr_t> vtable_vaddr{0};
    std::atomic<void* const*> next_slot{nullptr};
};

std::atomic<const ArkShadowVTableAPI*> g_shadow_vtable{nullptr};

uintptr_t resolve_canonical_vtable(const void* self) noexcept {
    if (!self) return 0u;
    if (const auto* sv = g_shadow_vtable.load(std::memory_order_acquire);
        sv && ARK_API_HAS_FIELD(sv, ArkShadowVTableAPI, canonical_vtable_of) && sv->canonical_vtable_of) {
        return sv->canonical_vtable_of(self);
    }
    uintptr_t vt = 0;
    std::memcpy(&vt, self, sizeof(vt));
    return vt;
}

struct VtableNextTable {
    std::array<VtableNextEntry, kMaxAbilityVtables> entries{};
    std::atomic<size_t> count{0};

    [[nodiscard]] bool has_capacity() const noexcept {
        return count.load(std::memory_order_relaxed) < kMaxAbilityVtables;
    }

    void add(uintptr_t vt, void* const* slot) noexcept {
        if (!vt || !slot) return;
        const size_t n = std::min(count.load(std::memory_order_acquire), kMaxAbilityVtables);
        for (size_t i = 0; i < n; ++i) {
            if (entries[i].vtable_vaddr.load(std::memory_order_acquire) == vt) {
                entries[i].next_slot.store(slot, std::memory_order_release);
                return;
            }
        }
        const size_t idx = count.load(std::memory_order_relaxed);
        if (idx >= kMaxAbilityVtables) return;
        entries[idx].next_slot.store(slot, std::memory_order_release);
        entries[idx].vtable_vaddr.store(vt, std::memory_order_release);
        count.store(idx + 1, std::memory_order_release);
    }

    template <typename Fn>
    Fn lookup(void* self) const noexcept {
        const uintptr_t vt = resolve_canonical_vtable(self);
        if (vt == 0) return nullptr;
        const size_t n = std::min(count.load(std::memory_order_acquire), kMaxAbilityVtables);
        for (size_t i = 0; i < n; ++i) {
            if (entries[i].vtable_vaddr.load(std::memory_order_acquire) == vt) {
                void* const* slot = entries[i].next_slot.load(std::memory_order_acquire);
                if (slot) {
                    return reinterpret_cast<Fn>(
                        reinterpret_cast<const std::atomic<void*>*>(slot)->load(std::memory_order_acquire));
                }
            }
        }
        return nullptr;
    }
};

ark::sdk::ExtensionCallGate<StandalonePartnersExtension> g_ext;
std::unique_ptr<StandalonePartnersExtension> g_owned_ext;
VtableNextTable g_next_gauge_type;
VtableNextTable g_next_gauge_visual;
VtableNextTable g_next_extra_lost;
VtableNextTable g_next_drain_interval;
VtableNextTable g_next_ability_desc;
VtableNextTable g_next_cutin_on_enter;

int32_t detour_gauge_type(void* self) {
    if (auto ext = g_ext.acquire()) {
        if (auto ov = ext->query_native_gauge_type()) return *ov;
    }
    if (auto fn = g_next_gauge_type.lookup<GaugeTypeFn>(self)) return fn(self);
    return 0;
}

int32_t detour_gauge_visual(void* self) {
    if (auto ext = g_ext.acquire()) {
        if (auto ov = ext->query_native_gauge_visual()) return *ov;
    }
    if (auto fn = g_next_gauge_visual.lookup<GaugeVisualFn>(self)) return fn(self);
    return 2;
}

float detour_extra_lost(void* self, void* a1, void* a2) {
    if (auto ext = g_ext.acquire()) {
        if (auto ov = ext->query_native_extra_lost_damage()) return *ov;
    }
    if (auto fn = g_next_extra_lost.lookup<ExtraLostFn>(self)) return fn(self, a1, a2);
    return 0.0f;
}

float detour_drain_interval(void* self) {
    if (auto ext = g_ext.acquire()) {
        if (auto ov = ext->query_native_drain_interval_sec()) return *ov;
    }
    if (auto fn = g_next_drain_interval.lookup<DrainIntervalFn>(self)) return fn(self);
    return -1.0f;
}

#if defined(__ANDROID__) || defined(__APPLE__)
RawGameStdString detour_ability_get_description(void* self) {
    if (auto ext = g_ext.acquire()) {
        if (auto desc = ext->query_native_ability_description(self)) {
            RawGameStdString out{};
            if (ext->init_game_std_string(out.bytes, *desc)) {
                return out;
            }
        }
    }
    if (auto fn = g_next_ability_desc.lookup<AbilityGetDescFn>(self)) return fn(self);
    return RawGameStdString{};
}
#endif

void detour_cutin_on_enter(void* self) {
    if (auto fn = g_next_cutin_on_enter.lookup<CutinOnEnterFn>(self)) {
        fn(self);
    }
    if (auto ext = g_ext.acquire()) {
        ext->on_native_skill_banner_shown();
    }
}

void copy_str(const std::string& src, char* dst, size_t cap) noexcept {
    if (!dst || cap == 0) return;
    const size_t n = std::min(src.size(), cap - 1);
    if (n > 0) std::memcpy(dst, src.data(), n);
    dst[n] = '\0';
}

size_t query_slot(const ark::sdk::HostClient& sdk, const char* key, size_t fallback) {
    size_t val = fallback;
    if (sdk.binding() && sdk.binding()->query_vtable_slot &&
        sdk.binding()->query_vtable_slot(sdk.ctx(), key, &val)) {
        return val;
    }
    return fallback;
}

// ============================================================================
// C-ABI ModBus Trampolines ("ark:partners" v1.0)
// ============================================================================

void capi_get_status(ArkPartnerServiceStatus* out) {
    if (!out) return;
    std::memset(out, 0, sizeof(*out));
    auto svc = g_ext.acquire();
    if (!svc) return;
    const auto st = svc->status();
    out->background_char_hooked = st.background_char_hooked ? 1 : 0;
    out->ability_vtable_hooked = st.ability_vtable_hooked ? 1 : 0;
    out->hooked_ability_subclasses = st.hooked_ability_subclasses;
    out->visual_overrides_count = st.visual_overrides_count;
    out->custom_partners_count = st.custom_partners_count;
    out->custom_skills_count = st.custom_skills_count;
    copy_str(st.selected_custom_partner, out->selected_custom_partner, sizeof(out->selected_custom_partner));
    copy_str(st.active_skill_id, out->active_skill_id, sizeof(out->active_skill_id));
}

int32_t capi_register_override(const char* mod, const ArkPartnerVisualOverride* spec) {
    auto svc = g_ext.acquire();
    if (!svc || !spec || spec->official_partner_id < 0) return 0;
    PartnerVisualOverride ov;
    ov.owner_mod_id = mod ? mod : "";
    ov.official_partner_id = spec->official_partner_id;
    if (spec->standing_art_path) ov.standing_art_path = spec->standing_art_path;
    if (spec->awakened_art_path) ov.awakened_art_path = spec->awakened_art_path;
    if (spec->icon_path) ov.icon_path = spec->icon_path;
    if (spec->cutin_image_path) ov.cutin_image_path = spec->cutin_image_path;
    if (spec->cutin_sfx_path) ov.cutin_sfx_path = spec->cutin_sfx_path;
    if (spec->display_name) ov.display_name = spec->display_name;
    if (spec->flavor_quote) ov.flavor_quote = spec->flavor_quote;
    return svc->register_override(std::move(ov)) ? 1 : 0;
}

int32_t capi_unregister_override(const char* mod, int32_t partner_id) {
    auto svc = g_ext.acquire();
    return (svc && svc->unregister_override(mod ? mod : "", partner_id)) ? 1 : 0;
}

int32_t capi_register_custom_partner(const char* mod, const ArkCustomPartnerSpec* spec) {
    auto svc = g_ext.acquire();
    if (!svc || !spec || !spec->id) return 0;
    CustomPartnerSpec p;
    p.owner_mod_id = mod ? mod : "";
    p.id = spec->id;
    if (spec->name) p.name = spec->name;
    if (spec->title) p.title = spec->title;
    if (spec->standing_art_path) p.standing_art_path = spec->standing_art_path;
    if (spec->awakened_art_path) p.awakened_art_path = spec->awakened_art_path;
    if (spec->icon_path) p.icon_path = spec->icon_path;
    if (spec->cutin_image_path) p.cutin_image_path = spec->cutin_image_path;
    if (spec->cutin_sfx_path) p.cutin_sfx_path = spec->cutin_sfx_path;
    if (spec->skill_id) p.skill_id = spec->skill_id;
    if (spec->skill_description) p.skill_description = spec->skill_description;
    p.awakened = spec->awakened != 0;
    p.frag_stat = spec->frag_stat;
    p.step_stat = spec->step_stat;
    p.over_stat = spec->over_stat;
    return svc->register_custom_partner(std::move(p)) ? 1 : 0;
}

int32_t capi_unregister_custom_partner(const char* mod, const char* pid) {
    auto svc = g_ext.acquire();
    return (svc && pid && svc->unregister_custom_partner(mod ? mod : "", pid)) ? 1 : 0;
}

int32_t capi_select_custom_partner(const char* pid) {
    auto svc = g_ext.acquire();
    return (svc && svc->select_custom_partner(pid ? pid : "")) ? 1 : 0;
}

int32_t capi_register_skill(const char* mod, const ArkCustomSkillSpec* spec,
                            ArkSkillJudgeFn on_judge, ArkSkillTickFn on_tick, void* ud) {
    auto svc = g_ext.acquire();
    if (!svc || !spec || !spec->id) return 0;
    CustomSkillSpec sk;
    sk.owner_mod_id = mod ? mod : "";
    sk.id = spec->id;
    if (spec->name) sk.name = spec->name;
    if (spec->description) sk.description = spec->description;
    sk.gauge_kind = static_cast<ArkPartnerGaugeKind>(spec->gauge_kind);
    sk.initial_hp = spec->initial_hp;
    sk.max_hp = spec->max_hp > 0.0f ? spec->max_hp : 100.0f;
    sk.clear_threshold = spec->clear_threshold;
    sk.fail_on_zero = spec->fail_on_zero != 0;
    sk.hide_lifebar = spec->hide_lifebar != 0;
    sk.max_pure_hp_delta = spec->max_pure_hp_delta;
    sk.pure_hp_delta = spec->pure_hp_delta;
    sk.far_hp_delta = spec->far_hp_delta;
    sk.lost_hp_delta = spec->lost_hp_delta;
    sk.drain_hp_per_sec = spec->drain_hp_per_sec;
    sk.world_step_multiplier = spec->world_step_multiplier > 0.0f ? spec->world_step_multiplier : 1.0f;
    sk.c_on_judge = on_judge;
    sk.c_on_tick = on_tick;
    sk.c_user_data = ud;
    return svc->register_skill(std::move(sk)) ? 1 : 0;
}

int32_t capi_unregister_skill(const char* mod, const char* sid) {
    auto svc = g_ext.acquire();
    return (svc && sid && svc->unregister_skill(mod ? mod : "", sid)) ? 1 : 0;
}

int32_t capi_set_active_skill(const char* sid) {
    auto svc = g_ext.acquire();
    return (svc && svc->set_active_skill(sid ? sid : "")) ? 1 : 0;
}

int32_t capi_trigger_cutin(const char* img, const char* cap, const char* sfx, float dur) {
    auto svc = g_ext.acquire();
    return (svc && svc->trigger_cutin(img ? img : "", cap ? cap : "", sfx ? sfx : "", dur)) ? 1 : 0;
}

void capi_unregister_mod(const char* mod) {
    auto svc = g_ext.acquire();
    if (svc && mod) svc->unregister_mod(mod);
}

void fill_c_display_info(const PartnerDisplayInfo& src, ArkPartnerDisplayInfo* out) noexcept {
    if (!out) return;
    std::memset(out, 0, sizeof(*out));
    out->valid = src.valid ? 1 : 0;
    out->is_custom = src.is_custom ? 1 : 0;
    out->stats_enabled = src.stats_enabled ? 1 : 0;
    out->official_partner_id = src.official_partner_id;
    out->frag_stat = src.stats_enabled ? src.frag_stat : 0.0f;
    out->step_stat = src.stats_enabled ? src.step_stat : 0.0f;
    out->over_stat = src.stats_enabled ? src.over_stat : 0.0f;
    copy_str(src.partner_id, out->partner_id, sizeof(out->partner_id));
    copy_str(src.display_name, out->display_name, sizeof(out->display_name));
    copy_str(src.flavor_quote, out->flavor_quote, sizeof(out->flavor_quote));
    copy_str(src.skill_description, out->skill_description, sizeof(out->skill_description));
}

float capi_get_active_world_step_multiplier(void) {
    auto svc = g_ext.acquire();
    return svc ? svc->active_world_step_multiplier() : 1.0f;
}

bool capi_get_display_override(int32_t official_partner_id, ArkPartnerDisplayInfo* out_info) {
    if (!out_info) return false;
    std::memset(out_info, 0, sizeof(*out_info));
    auto svc = g_ext.acquire();
    if (!svc) return false;
    const auto info = svc->resolve_display_override(official_partner_id);
    if (!info || !info->valid) return false;
    fill_c_display_info(*info, out_info);
    return true;
}

bool capi_get_selected_custom_display(ArkPartnerDisplayInfo* out_info) {
    if (!out_info) return false;
    std::memset(out_info, 0, sizeof(*out_info));
    auto svc = g_ext.acquire();
    if (!svc) return false;
    const auto info = svc->resolve_selected_custom_display();
    if (!info || !info->valid) return false;
    fill_c_display_info(*info, out_info);
    return true;
}

bool write_string_out(const std::string& src, char* out_buf, size_t out_cap, size_t* out_len) noexcept {
    if (out_len) *out_len = src.size();
    if (!out_buf || out_cap == 0) return true;
    if (out_cap <= src.size()) {
        copy_str(src, out_buf, out_cap);
        return false;
    }
    std::memcpy(out_buf, src.data(), src.size());
    out_buf[src.size()] = '\0';
    return true;
}

bool capi_create_partner_json(const char* partner_json, char* out_id_buf, size_t out_id_cap,
                              int32_t* out_native_id, char* out_err, size_t out_err_cap) {
    auto svc = g_ext.acquire();
    if (!svc || !partner_json) {
        copy_str("invalid argument", out_err, out_err_cap);
        return false;
    }
    std::string id, err;
    int32_t nid = 0;
    if (!svc->create_partner_json(partner_json, id, nid, &err)) {
        copy_str(err, out_err, out_err_cap);
        return false;
    }
    copy_str(id, out_id_buf, out_id_cap);
    if (out_native_id) *out_native_id = nid;
    return true;
}

bool capi_update_partner_json(const char* partner_id, const char* patch_json,
                              char* out_err, size_t out_err_cap) {
    auto svc = g_ext.acquire();
    if (!svc || !partner_id || !patch_json) {
        copy_str("invalid argument", out_err, out_err_cap);
        return false;
    }
    std::string err;
    if (!svc->update_partner_json(partner_id, patch_json, &err)) {
        copy_str(err, out_err, out_err_cap);
        return false;
    }
    return true;
}

bool capi_delete_partner(const char* partner_id, char* out_err, size_t out_err_cap) {
    auto svc = g_ext.acquire();
    if (!svc || !partner_id) {
        copy_str("invalid argument", out_err, out_err_cap);
        return false;
    }
    std::string err;
    if (!svc->delete_partner(partner_id, &err)) {
        copy_str(err, out_err, out_err_cap);
        return false;
    }
    return true;
}

bool capi_duplicate_partner(const char* source_partner_id, const char* new_name_or_null,
                            char* out_id_buf, size_t out_id_cap, int32_t* out_native_id,
                            char* out_err, size_t out_err_cap) {
    auto svc = g_ext.acquire();
    if (!svc || !source_partner_id) {
        copy_str("invalid argument", out_err, out_err_cap);
        return false;
    }
    std::string id, err;
    int32_t nid = 0;
    if (!svc->duplicate_partner(source_partner_id, new_name_or_null ? new_name_or_null : "", id, nid, &err)) {
        copy_str(err, out_err, out_err_cap);
        return false;
    }
    copy_str(id, out_id_buf, out_id_cap);
    if (out_native_id) *out_native_id = nid;
    return true;
}

bool capi_get_partner_json(const char* partner_id, char* out_json, size_t out_cap, size_t* out_len) {
    auto svc = g_ext.acquire();
    if (!svc || !partner_id) return false;
    std::string json;
    if (!svc->get_partner_json(partner_id, json)) return false;
    return write_string_out(json, out_json, out_cap, out_len);
}

bool capi_list_partners_json(char* out_json, size_t out_cap, size_t* out_len) {
    auto svc = g_ext.acquire();
    if (!svc) return false;
    return write_string_out(svc->list_partners_json(), out_json, out_cap, out_len);
}

bool capi_set_partner_asset(const char* partner_id, const char* asset_slot, const char* src_file_path,
                            char* out_rel_buf, size_t out_rel_cap, char* out_err, size_t out_err_cap) {
    auto svc = g_ext.acquire();
    if (!svc || !partner_id || !asset_slot || !src_file_path) {
        copy_str("invalid argument", out_err, out_err_cap);
        return false;
    }
    std::string rel, err;
    if (!svc->set_partner_asset(partner_id, asset_slot, src_file_path, rel, &err)) {
        copy_str(err, out_err, out_err_cap);
        return false;
    }
    copy_str(rel, out_rel_buf, out_rel_cap);
    return true;
}

bool capi_set_partner_transform(const char* partner_id, const char* scene_key,
                                const ArkPartnerTransformSpec* spec) {
    auto svc = g_ext.acquire();
    if (!svc || !partner_id || !spec) return false;
    if (spec->struct_size != 0 && spec->struct_size < sizeof(ArkPartnerTransformSpec)) return false;
    PartnerTransform tf{spec->offset_x, spec->offset_y, spec->scale, spec->rotation};
    return svc->set_partner_transform(partner_id, scene_key ? scene_key : "default", tf);
}

bool capi_get_partner_transform(const char* partner_id, const char* scene_key,
                                ArkPartnerTransformSpec* out_spec) {
    auto svc = g_ext.acquire();
    if (!svc || !partner_id || !out_spec) return false;
    const PartnerTransform tf = svc->get_partner_transform(partner_id, scene_key ? scene_key : "default");
    out_spec->struct_size = static_cast<uint32_t>(sizeof(ArkPartnerTransformSpec));
    out_spec->offset_x = tf.offset_x;
    out_spec->offset_y = tf.offset_y;
    out_spec->scale = tf.scale;
    out_spec->rotation = tf.rotation;
    return true;
}

bool capi_set_global_toggles(const ArkPartnerGlobalToggles* toggles) {
    auto svc = g_ext.acquire();
    if (!svc || !toggles) return false;
    if (toggles->struct_size != 0 && toggles->struct_size < sizeof(ArkPartnerGlobalToggles)) return false;
    PartnerGlobalToggles t{};
    t.spine_enabled = toggles->spine_enabled != 0;
    t.interaction_enabled = toggles->interaction_enabled != 0;
    t.voice_enabled = toggles->voice_enabled != 0;
    t.lip_sync_enabled = toggles->lip_sync_enabled != 0;
    t.native_catalog_enabled = toggles->native_catalog_enabled != 0;
    return svc->set_global_toggles(t);
}

bool capi_get_global_toggles(ArkPartnerGlobalToggles* out_toggles) {
    auto svc = g_ext.acquire();
    if (!svc || !out_toggles) return false;
    const PartnerGlobalToggles t = svc->get_global_toggles();
    std::memset(out_toggles, 0, sizeof(*out_toggles));
    out_toggles->struct_size = static_cast<uint32_t>(sizeof(ArkPartnerGlobalToggles));
    out_toggles->spine_enabled = t.spine_enabled ? 1u : 0u;
    out_toggles->interaction_enabled = t.interaction_enabled ? 1u : 0u;
    out_toggles->voice_enabled = t.voice_enabled ? 1u : 0u;
    out_toggles->lip_sync_enabled = t.lip_sync_enabled ? 1u : 0u;
    out_toggles->native_catalog_enabled = t.native_catalog_enabled ? 1u : 0u;
    return true;
}

bool capi_reload_native_catalog(void) {
    auto svc = g_ext.acquire();
    return svc && svc->reload_native_catalog();
}

bool capi_trigger_interaction(const char* partner_id_or_null, const char* zone_id_or_null,
                              const char* scene_name_or_null) {
    auto svc = g_ext.acquire();
    return svc && svc->trigger_interaction(partner_id_or_null ? partner_id_or_null : "",
                                           zone_id_or_null ? zone_id_or_null : "",
                                           scene_name_or_null ? scene_name_or_null : "");
}

bool capi_play_partner_voice(const char* partner_id_or_null, const char* voice_group) {
    auto svc = g_ext.acquire();
    return svc && voice_group && svc->play_partner_voice(partner_id_or_null ? partner_id_or_null : "", voice_group);
}

void capi_stop_partner_voice(void) {
    if (auto svc = g_ext.acquire()) svc->stop_partner_voice();
}

bool capi_begin_drag_calibration(const char* partner_id, const char* scene_key) {
    auto svc = g_ext.acquire();
    return svc && partner_id && svc->begin_drag_calibration(partner_id, scene_key ? scene_key : "");
}

bool capi_end_drag_calibration(bool commit) {
    auto svc = g_ext.acquire();
    return svc && svc->end_drag_calibration(commit);
}

bool capi_preview_partner_transform(const char* partner_id, const char* scene_key,
                                    const ArkPartnerTransformSpec* spec) {
    auto svc = g_ext.acquire();
    if (!svc || !partner_id || !spec) return false;
    if (spec->struct_size != 0 && spec->struct_size < sizeof(ArkPartnerTransformSpec)) return false;
    PartnerTransform tf{spec->offset_x, spec->offset_y, spec->scale, spec->rotation};
    return svc->preview_partner_transform(partner_id, scene_key ? scene_key : "", tf);
}

bool capi_register_skill_v2(const char* owner_mod_id, const ArkPartnerSkillV2Spec* spec) {
    auto svc = g_ext.acquire();
    return svc && spec && svc->register_skill_v2(owner_mod_id ? owner_mod_id : "", *spec);
}

bool capi_set_partner_skill_binding(const char* partner_id, const char* mod_id, const char* skill_id,
                                    bool enabled, const char* config_json_or_null,
                                    char* out_err, size_t out_err_cap) {
    auto svc = g_ext.acquire();
    if (!svc || !partner_id || !skill_id) {
        copy_str("invalid argument", out_err, out_err_cap);
        return false;
    }
    std::optional<std::string_view> cfg;
    if (config_json_or_null) cfg = std::string_view(config_json_or_null);
    std::string err;
    if (!svc->set_partner_skill_binding(partner_id, mod_id ? mod_id : "", skill_id, enabled, cfg, &err)) {
        copy_str(err, out_err, out_err_cap);
        return false;
    }
    return true;
}

bool capi_get_skill_mod_status_json(const char* mod_id, char* out_json, size_t out_cap, size_t* out_len) {
    auto svc = g_ext.acquire();
    if (!svc || !mod_id) return false;
    return write_string_out(svc->get_skill_mod_status_json(mod_id), out_json, out_cap, out_len);
}

bool capi_request_manager_consent(const char* mod_id) {
    auto svc = g_ext.acquire();
    return svc && mod_id && svc->request_manager_consent(mod_id);
}

bool capi_export_partner_archive(const char* partner_id, const char* dst_zip_path,
                                 char* out_report_json, size_t out_report_cap,
                                 char* out_err, size_t out_err_cap) {
    auto svc = g_ext.acquire();
    if (!svc || !partner_id || !dst_zip_path) {
        copy_str("invalid argument", out_err, out_err_cap);
        return false;
    }
    std::string report, err;
    if (!svc->export_partner_archive(partner_id, dst_zip_path, report, &err)) {
        copy_str(err, out_err, out_err_cap);
        return false;
    }
    copy_str(report, out_report_json, out_report_cap);
    return true;
}

bool capi_import_partner_archive(const char* src_zip_path, const char* conflict_policy,
                                 char* out_report_json, size_t out_report_cap,
                                 char* out_err, size_t out_err_cap) {
    auto svc = g_ext.acquire();
    if (!svc || !src_zip_path) {
        copy_str("invalid argument", out_err, out_err_cap);
        return false;
    }
    std::string report, err;
    if (!svc->import_partner_archive(src_zip_path, conflict_policy ? conflict_policy : "reject", report, &err)) {
        copy_str(err, out_err, out_err_cap);
        return false;
    }
    copy_str(report, out_report_json, out_report_cap);
    return true;
}

const ArkPartnerSkillAPI kPartnerApi = {
    ARK_PARTNER_API_VERSION,
    static_cast<uint32_t>(sizeof(ArkPartnerSkillAPI)),
    &capi_get_status,
    &capi_register_override,
    &capi_unregister_override,
    &capi_register_custom_partner,
    &capi_unregister_custom_partner,
    &capi_select_custom_partner,
    &capi_register_skill,
    &capi_unregister_skill,
    &capi_set_active_skill,
    &capi_trigger_cutin,
    &capi_unregister_mod,
    &capi_get_active_world_step_multiplier,
    &capi_get_display_override,
    &capi_get_selected_custom_display,
    &capi_create_partner_json,
    &capi_update_partner_json,
    &capi_delete_partner,
    &capi_duplicate_partner,
    &capi_get_partner_json,
    &capi_list_partners_json,
    &capi_set_partner_asset,
    &capi_set_partner_transform,
    &capi_get_partner_transform,
    &capi_set_global_toggles,
    &capi_get_global_toggles,
    &capi_reload_native_catalog,
    &capi_trigger_interaction,
    &capi_play_partner_voice,
    &capi_stop_partner_voice,
    &capi_begin_drag_calibration,
    &capi_end_drag_calibration,
    &capi_preview_partner_transform,
    &capi_register_skill_v2,
    &capi_set_partner_skill_binding,
    &capi_get_skill_mod_status_json,
    &capi_request_manager_consent,
    &capi_export_partner_archive,
    &capi_import_partner_archive,
};

constexpr ArkModMetadata kMetadata{
    "ark.partners",
    "Ark Custom Partners & Polymorphic CharacterAbility Extension",
    "1.0.0",
    ARK_CAP_VFS_OVERLAY | ARK_CAP_HUD_OVERLAY | ARK_CAP_AUDIO_CONTROL |
        ARK_CAP_NATIVE_HOOK | ARK_CAP_PLATFORM_UI | ARK_CAP_FILE_IMPORT |
        ARK_CAP_TIMELINE_CONTROL,
    0,
};

} // namespace

ark::sdk::ExtensionCallGate<StandalonePartnersExtension>::Lease active_extension() noexcept {
    return g_ext.acquire();
}

bool StandalonePartnersExtension::init_game_std_string(void* raw_24b, std::string_view value) const noexcept {
    if (!raw_24b || !services_ || !services_->init_game_std_string) return false;
    const char* data = value.empty() ? "" : value.data();
    return services_->init_game_std_string(raw_24b, data, value.size());
}

void StandalonePartnersExtension::log(ArkLogLevel level, std::string_view msg) const {
    sdk_.log(level, "PartnerSkill", msg);
}

bool StandalonePartnersExtension::init(const ArkModContext* ctx, const ArkHostAPI* host) {
    if (!sdk_.bind(ctx, host) || !sdk_.lifecycle() || !sdk_.lua()) return false;

    gameplay_ = sdk_.import_api<ArkGameplayAPI>(ARK_GAMEPLAY_API_MOD_ID, ARK_GAMEPLAY_API_NAME,
                                                0x00010000u);
    ui_tree_ = sdk_.import_api<ArkUiTreeAPI>(ARK_UI_TREE_API_MOD_ID, ARK_UI_TREE_API_NAME,
                                             0x00010004u);
    services_ = sdk_.import_api<ArkRuntimeServicesAPI>(ARK_RUNTIME_SERVICES_API_MOD_ID,
                                                       ARK_RUNTIME_SERVICES_API_NAME,
                                                       0x00010000u);
    platform_ = sdk_.import_api<ArkPlatformBridgeAPI>(ARK_PLATFORM_BRIDGE_API_MOD_ID,
                                                      ARK_PLATFORM_BRIDGE_API_NAME,
                                                      0x00010000u);
    dispatch_ = sdk_.import_api<ArkDispatchAPI>("ark", "dispatch", ARK_DISPATCH_API_VERSION);
    song_select_ = sdk_.import_api<ArkSongSelectAPI>(ARK_SONG_SELECT_API_MOD_ID,
                                                     ARK_SONG_SELECT_API_NAME,
                                                     ARK_SONG_SELECT_API_VERSION);
    g_shadow_vtable.store(sdk_.shadow_vtable(), std::memory_order_release);

    sandbox_mode_.store(sdk_.sandbox_mode(), std::memory_order_release);

    // Initialize persistent PartnerStore under <mod_data_dir>/partners (or cache fallback in headless tests).
    std::filesystem::path store_root;
    if (!sdk_.data_dir().empty()) {
        store_root = std::filesystem::path(sdk_.data_dir()) / "partners";
    } else if (!sdk_.cache_dir().empty()) {
        store_root = std::filesystem::path(sdk_.cache_dir()) / "partners";
    }
    if (!store_root.empty()) {
        std::string store_err;
        if (store_.open(store_root, &store_err)) {
            hydrate_custom_partners_from_store();
        } else {
            log(ARK_LOG_WARN, "PartnerStore failed to open (" + store_root.string() + "): " + store_err);
        }
    }

    catalog_.bind(&sdk_, services_, ui_tree_, &store_,
                  [this](const StoredPartnerRecord& rec) { return resolve_partner_skill_description(rec); });
    interaction_.bind(&sdk_, ui_tree_, services_, &store_,
                      [this](const std::string& pid, const std::string& zone, const std::string& scene) {
                          dispatch_non_gameplay_skill_event(ARK_PARTNER_EVENT_INTERACT, pid, scene, zone);
                      });
    archive_.bind(&store_, platform_, services_);
    (void)reload_native_catalog();

    const bool safe_mode = sdk_.is_safe_mode();
    const bool has_rtti = sdk_.hook() && sdk_.hook()->get_rtti_class_count &&
                          sdk_.hook()->get_rtti_class_count(sdk_.ctx()) > 0;
    const bool vt_ok = sdk_.hook() && sdk_.hook()->is_vtable_hooking_available &&
                       sdk_.hook()->is_vtable_hooking_available();
    if (!safe_mode && has_rtti && vt_ok) {
        install_vtable_hooks();
    }

    if (ability_vtable_hooked_ && services_ && services_->registry_add_host_capabilities) {
        const char* cap = "partner_ability_vtables";
        (void)services_->registry_add_host_capabilities(&cap, 1);
    }

    api_export_ = sdk_.export_api(ARK_PARTNER_API_NAME, ARK_PARTNER_API_VERSION,
                                  &kPartnerApi, static_cast<uint32_t>(sizeof(ArkPartnerSkillAPI)));

    subs_.add(sdk_.on_binary_event(ARK_EVENT_TOPIC_SANDBOX_CHANGED,
                                   &StandalonePartnersExtension::on_sandbox_changed_cb, g_ext.callback_token()));
    subs_.add(sdk_.on_binary_event(ARK_EVENT_TOPIC_MOD_UNLOADED,
                                   &StandalonePartnersExtension::on_mod_unloaded_cb, g_ext.callback_token()));
    subs_.add(sdk_.on_binary_event(ARK_GAMEPLAY_TOPIC_ACTIVE_ENTER,
                                   &StandalonePartnersExtension::on_active_enter_cb, g_ext.callback_token()));
    subs_.add(sdk_.on_binary_event(ARK_GAMEPLAY_TOPIC_ACTIVE_EXIT,
                                   &StandalonePartnersExtension::on_active_exit_cb, g_ext.callback_token()));
    subs_.add(sdk_.on_binary_event(ARK_GAMEPLAY_TOPIC_NOTE_JUDGED,
                                   &StandalonePartnersExtension::on_note_judged_cb, g_ext.callback_token()));
    subs_.add(sdk_.on_binary_event(ARK_GAMEPLAY_TOPIC_SETTLE,
                                   &StandalonePartnersExtension::on_settle_cb, g_ext.callback_token()));
    subs_.add(sdk_.on_frame_tick(&StandalonePartnersExtension::on_frame_tick_cb, g_ext.callback_token()));
    subs_.add(sdk_.on_scene_init(&StandalonePartnersExtension::on_scene_init_cb, g_ext.callback_token()));
    subs_.add(sdk_.on_scene_enter(&StandalonePartnersExtension::on_scene_enter_cb, g_ext.callback_token()));
    subs_.add(sdk_.on_scene_exit(&StandalonePartnersExtension::on_scene_exit_cb, g_ext.callback_token()));

    if (song_select_ && song_select_->subscribe_selection_changed) {
        uint64_t tok = 0;
        if (song_select_->subscribe_selection_changed(
                sdk_.ctx(), &StandalonePartnersExtension::on_song_selection_changed_cb,
                g_ext.callback_token(), &tok) == ARK_SONG_SELECT_OK) {
            song_select_sub_token_ = tok;
        }
    }

    (void)register_partners_lua_bridge(sdk_.ctx(), sdk_.lua());
    return true;
}

void StandalonePartnersExtension::install_vtable_hooks() {
    const auto* hk = sdk_.hook();
    if (!sdk_.bound() || !hk || !hk->hook_vtable_slot || !hk->resolve_rtti_class) return;

    const size_t ca_expected = query_slot(sdk_, "PartnerAbilitySeams.CharacterAbilityExpectedSlots", 34);
    const size_t slot_desc = query_slot(sdk_, "PartnerAbilitySeams.AbilityGetDescriptionSlot", 10);
    const size_t slot_gauge_type = query_slot(sdk_, "PartnerAbilitySeams.AbilityGetGaugeTypeSlot", 11);
    const size_t slot_gauge_visual = query_slot(sdk_, "PartnerAbilitySeams.AbilityGetGaugeVisualSlot", 12);
    const size_t slot_extra_lost = query_slot(sdk_, "PartnerAbilitySeams.AbilityGetExtraLostDamageSlot", 18);
    const size_t slot_drain_int = query_slot(sdk_, "PartnerAbilitySeams.AbilityGetDrainIntervalSlot", 31);
    const size_t slot_node_on_enter = query_slot(sdk_, "CocosNodeSlots.OnEnter", 96);

    uint32_t hooked_classes = 0;
    if (hk->find_rtti_classes_with_prefix) {
        struct VisitCtx {
            StandalonePartnersExtension* self;
            size_t ca_expected;
            size_t s_desc;
            size_t s_type;
            size_t s_vis;
            size_t s_lost;
            size_t s_drain;
            uint32_t hooked;
        } vctx{this, ca_expected, slot_desc, slot_gauge_type, slot_gauge_visual, slot_extra_lost, slot_drain_int, 0};

        (void)hk->find_rtti_classes_with_prefix(
            sdk_.ctx(), "CharacterAbility",
            [](const char* cls_name, const ArkRttiClassInfo* info, void* ud) -> bool {
                auto* c = static_cast<VisitCtx*>(ud);
                if (!info || info->vtable_addr == 0 || info->vfunc_count < c->ca_expected) return true;
                auto hook_slot = [&](size_t idx, void* detour, VtableNextTable& tbl) -> bool {
                    if (idx >= info->vfunc_count || !tbl.has_capacity()) return false;
                    auto** va = reinterpret_cast<void**>(info->vtable_addr + idx * sizeof(void*));
                    auto reg = c->self->sdk_.hook_vtable(va, detour, 10);
                    if (!reg) return false;
                    tbl.add(info->vtable_addr, reg.next_fn_slot());
                    c->self->hooks_.push_back(std::move(reg));
                    return true;
                };
                const bool ok11 = hook_slot(c->s_type, reinterpret_cast<void*>(&detour_gauge_type), g_next_gauge_type);
                const bool ok12 = hook_slot(c->s_vis, reinterpret_cast<void*>(&detour_gauge_visual), g_next_gauge_visual);
                const bool ok18 = hook_slot(c->s_lost, reinterpret_cast<void*>(&detour_extra_lost), g_next_extra_lost);
                const bool ok31 = hook_slot(c->s_drain, reinterpret_cast<void*>(&detour_drain_interval), g_next_drain_interval);
#if defined(__ANDROID__) || defined(__APPLE__)
                const std::string_view nm = cls_name ? std::string_view(cls_name) : std::string_view{};
                if (nm.find("CharacterAbilityDescriptionOnly") != std::string_view::npos) {
                    (void)hook_slot(c->s_desc, reinterpret_cast<void*>(&detour_ability_get_description),
                                    g_next_ability_desc);
                }
#else
                (void)cls_name;
#endif
                if (ok11 || ok12 || ok18 || ok31) ++c->hooked;
                return true;
            },
            &vctx);
        hooked_classes = vctx.hooked;

        // Hook CutinEffectLayer::onEnter (CocosNode slot 96) so custom partner game_start voice
        // fires at the exact frame the authentic gameplay start skill banner appears on screen.
        struct CutinVisitCtx {
            StandalonePartnersExtension* self;
            size_t s_on_enter;
            bool hooked;
        } cctx{this, slot_node_on_enter, false};
        (void)hk->find_rtti_classes_with_prefix(
            sdk_.ctx(), "CutinEffectLayer",
            [](const char* cls_name, const ArkRttiClassInfo* info, void* ud) -> bool {
                auto* c = static_cast<CutinVisitCtx*>(ud);
                const std::string_view nm = cls_name ? std::string_view(cls_name) : std::string_view{};
                if (!info || info->vtable_addr == 0 || info->vfunc_count <= c->s_on_enter) return true;
                if (nm.find("Delegate") != std::string_view::npos) return true;
                if (nm != "CutinEffectLayer" && nm != "16CutinEffectLayer") return true;
                if (!g_next_cutin_on_enter.has_capacity()) return true;
                auto** va = reinterpret_cast<void**>(info->vtable_addr + c->s_on_enter * sizeof(void*));
                auto reg = c->self->sdk_.hook_vtable(va, reinterpret_cast<void*>(&detour_cutin_on_enter), 10);
                if (reg) {
                    g_next_cutin_on_enter.add(info->vtable_addr, reg.next_fn_slot());
                    c->self->hooks_.push_back(std::move(reg));
                    c->hooked = true;
                }
                return true;
            },
            &cctx);
        cutin_vtable_hooked_ = cctx.hooked;
    }

    hooked_ability_subclasses_ = hooked_classes;
    ability_vtable_hooked_ = (hooked_classes > 0);
    log(ARK_LOG_INFO, "Installed standalone PartnerSkill VTable hooks (CharacterAbility classes=" +
                          std::to_string(hooked_classes) +
                          ", CutinEffectLayer=" + std::string(cutin_vtable_hooked_ ? "hooked" : "none") + ")");
}

void StandalonePartnersExtension::uninstall_vtable_hooks() {
    hooks_.clear();
    // Retain g_next_* entries & g_shadow_vtable so any ultra-late racing detour
    // during unload still forwards safely to the original target via retired slots.
    ability_vtable_hooked_ = false;
    cutin_vtable_hooked_ = false;
    hooked_ability_subclasses_ = 0;
}

void StandalonePartnersExtension::detach_sources() {
    uninstall_vtable_hooks();
    catalog_.unbind();
    if (sdk_.bound()) {
        unregister_partners_lua_bridge(sdk_.ctx(), sdk_.lua());
    }
    if (song_select_ && song_select_sub_token_ != 0 && song_select_->unsubscribe_selection_changed && sdk_.bound()) {
        (void)song_select_->unsubscribe_selection_changed(sdk_.ctx(), song_select_sub_token_);
    }
    song_select_sub_token_ = 0;
    subs_.clear();
    api_export_.reset();
}

void StandalonePartnersExtension::shutdown() {
    detach_sources();
    archive_.unbind();
    interaction_.unbind();
    store_.close();
    (void)restore_native_display();
    clear_cutin_nodes();

    // Release retained Lua callbacks from skills
    std::vector<CustomSkillSpec> old_skills;
    {
        std::lock_guard lock(mutex_);
        for (auto& [_, sk] : skills_) old_skills.push_back(std::move(sk));
        skills_.clear();
        overrides_.clear();
        custom_partners_.clear();
    }
    for (const auto& sk : old_skills) release_skill_lua_callbacks(sk);

    song_select_ = nullptr;
    gameplay_ = nullptr;
    ui_tree_ = nullptr;
    services_ = nullptr;
    platform_ = nullptr;
    dispatch_ = nullptr;
    sdk_.reset();
}

void StandalonePartnersExtension::on_sandbox_changed_cb(const ArkModBinaryEvent* ev, void* ud) {
    auto self = g_ext.acquire_callback(ud);
    if (!self || !ev || ev->type_tag != ARK_EVENT_TAG_SANDBOX_CHANGED ||
        !ev->payload_data || ev->struct_size < sizeof(ArkSandboxChangedEvent)) return;
    const auto* payload = static_cast<const ArkSandboxChangedEvent*>(ev->payload_data);
    self->set_sandbox_mode(payload->mode);
}

void StandalonePartnersExtension::on_mod_unloaded_cb(const ArkModBinaryEvent* ev, void* ud) {
    auto self = g_ext.acquire_callback(ud);
    if (!self || !ev || ev->type_tag != ARK_EVENT_TAG_MOD_UNLOADED ||
        !ev->payload_data || ev->struct_size < sizeof(ArkModUnloadedEvent)) return;
    const auto* payload = static_cast<const ArkModUnloadedEvent*>(ev->payload_data);
    self->unregister_mod(std::string_view(payload->mod_id, strnlen(payload->mod_id, sizeof(payload->mod_id))));
}

void StandalonePartnersExtension::on_active_enter_cb(const ArkModBinaryEvent* ev, void* ud) {
    auto self = g_ext.acquire_callback(ud);
    if (!self || !ev || ev->type_tag != ARK_GAMEPLAY_TAG_ACTIVE_ENTER ||
        !ev->payload_data || ev->struct_size < sizeof(ArkGameplayActiveSceneEvent)) return;
    self->on_gameplay_enter();
}

void StandalonePartnersExtension::on_active_exit_cb(const ArkModBinaryEvent* ev, void* ud) {
    auto self = g_ext.acquire_callback(ud);
    if (!self || !ev || ev->type_tag != ARK_GAMEPLAY_TAG_ACTIVE_EXIT ||
        !ev->payload_data || ev->struct_size < sizeof(ArkGameplayActiveSceneEvent)) return;
    self->on_gameplay_exit();
}

void StandalonePartnersExtension::on_note_judged_cb(const ArkModBinaryEvent* ev, void* ud) {
    auto self = g_ext.acquire_callback(ud);
    if (!self || !ev || ev->type_tag != ARK_GAMEPLAY_TAG_NOTE_JUDGED ||
        !ev->payload_data || ev->struct_size < sizeof(ArkGameplayNoteJudgedEvent)) return;
    self->on_note_judged(*static_cast<const ArkGameplayNoteJudgedEvent*>(ev->payload_data));
}

void StandalonePartnersExtension::on_settle_cb(const ArkModBinaryEvent* ev, void* ud) {
    auto self = g_ext.acquire_callback(ud);
    if (!self || !ev || ev->type_tag != ARK_GAMEPLAY_TAG_SETTLE ||
        !ev->payload_data || ev->struct_size < sizeof(ArkGameplaySettleEvent)) return;
    self->on_settle(*static_cast<const ArkGameplaySettleEvent*>(ev->payload_data));
}

void StandalonePartnersExtension::on_frame_tick_cb(float dt, void* ud) {
    if (auto self = g_ext.acquire_callback(ud)) {
        self->on_frame_tick(dt);
    }
}

namespace {
bool is_partner_display_scene(std::string_view name) noexcept {
    return name == "PartnerSelectDialog" || name == "PartnerSelectExpandedViewLayer" ||
           name == "SongSelectScene";
}

std::string format_partner_stat(float value) {
    if (!std::isfinite(value)) value = 0.0f;
    const float clamped = std::clamp(value, 0.0f, 9999.0f);
    if (std::fabs(clamped - std::round(clamped)) < 1e-3f) {
        return std::to_string(static_cast<int32_t>(std::round(clamped)));
    }
    char buf[32]{};
    std::snprintf(buf, sizeof(buf), "%.1f", static_cast<double>(clamped));
    return std::string(buf);
}
} // namespace

void StandalonePartnersExtension::on_scene_init_cb(const ArkSceneEventInfo* ev, void* ud) {
    if (auto self = g_ext.acquire_callback(ud)) {
        self->handle_scene_event(ev, /*is_init=*/true);
    }
}

void StandalonePartnersExtension::on_scene_enter_cb(const ArkSceneEventInfo* ev, void* ud) {
    if (auto self = g_ext.acquire_callback(ud)) {
        self->handle_scene_event(ev, /*is_init=*/false);
    }
}

void StandalonePartnersExtension::handle_scene_event(const ArkSceneEventInfo* ev, bool is_init) {
    if (!ev || !ev->scene_name || ev->root_node_handle == kInvalidNodeHandle) return;
    // Safely probe whether GameManager->user_data->character_manager is alive via null-checked gameplay API.
    const int32_t native_sel = (gameplay_ && gameplay_->get_selected_partner)
                                   ? gameplay_->get_selected_partner()
                                   : -1;
    const bool user_data_live = (native_sel >= 0);
    // Now guaranteed on the Cocos GL thread with FileUtils active: finish any deferred
    // char/characters.json merge safely (and sync CharacterManager only after UserData is live!).
    const auto sb = sandbox_mode_.load(std::memory_order_acquire);
    const auto net = sdk_.network_mode();
    catalog_.on_gl_scene_ready(ev->scene_name, user_data_live, sb, net);

    if (user_data_live && std::string_view(ev->scene_name) != "StartScene") sync_native_selection();
    const std::string selected_id = selected_custom_partner_id();
    interaction_.on_scene_enter(ev->scene_name, ev->root_node_handle, selected_id, is_init);
    if (!is_partner_display_scene(ev->scene_name)) return;
    auto& stack = display_scenes_;
    if (std::string_view(ev->scene_name) == "SongSelectScene") stack.clear();
    if (stack.empty() || stack.back().first != ev->root_node_handle) {
        (void)restore_native_display();
        stack.emplace_back(ev->root_node_handle, ev->scene_name);
    }
    if (!is_init && std::string_view(ev->scene_name) == "PartnerSelectDialog" && ui_tree_ && ui_tree_->raw_node_of) {
        catalog_.sync_partner_select_dialog_ui(ui_tree_->raw_node_of(ev->root_node_handle));
    }
    selector_delay_ = 0;
    if (!selected_id.empty()) (void)apply_native_display(ev->root_node_handle, -1);
}

void StandalonePartnersExtension::sync_native_selection() {
    // The gameplay snapshot can still contain the previous song's character.
    // Read the live selector instead and retry initial selection after late init.
    if (!catalog_.is_catalog_mounted() || !store_.is_open()) return;
    const auto native = catalog_.get_native_selected_partner();
    if (native < 0) return;
    const auto current = selected_custom_partner_id();
    if (!initial_selection_applied_) {
        if (auto rec = store_.get(current); rec && native != rec->native_id) {
            if (!catalog_.select_native_partner(rec->native_id)) return;
            last_observed_native_partner_ = rec->native_id;
            initial_selection_applied_ = true;
            return;
        }
        initial_selection_applied_ = true;
    }
    if (native == last_observed_native_partner_) return;
    const auto previous = last_observed_native_partner_;
    last_observed_native_partner_ = native;
    if (native >= kPartnerNativeIdMin && native <= kPartnerNativeIdMax) {
        if (const auto rec = store_.find_by_native_id(native); rec && rec->id != current)
            (void)select_custom_partner(rec->id);
    } else if (previous >= kPartnerNativeIdMin && previous <= kPartnerNativeIdMax && !current.empty()) {
        (void)select_custom_partner("");
    }
}

void StandalonePartnersExtension::refresh_selector(float dt) {
    if (display_scenes_.empty() || display_scenes_.back().second == "SongSelectScene") return;
    const auto& top = display_scenes_.back();
    const auto root = top.first;
    if (!ui_tree_ || !ui_tree_->is_handle_valid(root)) return;
    if (top.second == "PartnerSelectDialog" && ui_tree_->raw_node_of) {
        catalog_.sync_partner_select_dialog_ui(ui_tree_->raw_node_of(root));
    }
    sync_native_selection();
    selector_delay_ -= dt;
    if (selector_delay_ > 0) return;
    selector_delay_ = 0.25f;
    // CharacterStats is instantiated after the dialog itself and may be
    // rebuilt or localized again after selection, without a new scene event.
    if (!selected_custom_partner_id().empty()) (void)apply_native_display(root, -1);
}

void StandalonePartnersExtension::on_scene_exit_cb(const ArkSceneEventInfo* ev, void* ud) {
    auto self = g_ext.acquire_callback(ud);
    if (!self || !ev || !ev->scene_name) return;
    if (std::string_view(ev->scene_name) == "SongSelectScene") {
        self->interaction_.reset_song_select_dedup();
    }
    if (is_partner_display_scene(ev->scene_name)) {
        auto& stack = self->display_scenes_;
        const auto matches = [&](const auto& item) {
            return ev->root_node_handle ? item.first == ev->root_node_handle : item.second == ev->scene_name;
        };
        const bool was_top = !stack.empty() && matches(stack.back());
        if (was_top) {
            self->sync_native_selection();
            (void)self->restore_native_display();
        }
        std::erase_if(stack, matches);
        if (was_top && !stack.empty() && !self->selected_custom_partner_id().empty()) {
            (void)self->apply_native_display(stack.back().first, -1);
        }
    }
    self->interaction_.on_scene_exit(ev->scene_name, ev->root_node_handle);
}

void StandalonePartnersExtension::on_song_selection_changed_cb(const ArkSongSelection* sel, void* ud) {
    auto self = g_ext.acquire_callback(ud);
    if (!self || !sel || !sel->active) return;
    const size_t sid_len = strnlen(sel->song_id, sizeof(sel->song_id));
    if (sid_len == 0) return;
    const std::string pid = self->selected_custom_partner_id();
    if (pid.empty()) return;
    (void)self->interaction_.on_song_selected(pid, std::string_view(sel->song_id, sid_len), sel->programmatic != 0);
}

void StandalonePartnersExtension::set_sandbox_mode(ArkSandboxMode mode) noexcept {
    const auto prev = sandbox_mode_.exchange(mode, std::memory_order_acq_rel);
    if (prev == ARK_SANDBOX_OFFLINE && mode != ARK_SANDBOX_OFFLINE) {
        // Leaving Offline sandbox immediately restores any offline-only custom 3D stat display mutations.
        (void)restore_native_display();
    }
    (void)reload_native_catalog();
}

void StandalonePartnersExtension::refresh_vfs_mounts_for_override(const PartnerVisualOverride& ov) {
    if (!sdk_.bound() || !sdk_.vfs() || !sdk_.vfs()->mount_file_scoped || !sdk_.vfs()->unmount_scoped ||
        ov.official_partner_id < 0) {
        return;
    }
    auto make_override_scope = [](std::string_view mod_id, int32_t partner_id) {
        std::string s = "partner_ov.";
        const std::string suffix = "." + std::to_string(partner_id);
        const size_t max_mod = (64u > s.size() + suffix.size()) ? (64u - s.size() - suffix.size()) : 0u;
        for (size_t i = 0; i < mod_id.size() && i < max_mod; ++i) {
            const unsigned char c = static_cast<unsigned char>(mod_id[i]);
            const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                            (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.';
            s.push_back(ok ? static_cast<char>(c) : '_');
        }
        s += suffix;
        return s;
    };
    const std::string owner = make_override_scope(ov.owner_mod_id, ov.official_partner_id);
    sdk_.vfs()->unmount_scoped(sdk_.ctx(), owner.c_str());
    const std::string id_str = std::to_string(ov.official_partner_id);
    if (!ov.standing_art_path.empty()) {
        const std::string p1 = "char/1080/" + id_str + ".png";
        const std::string p2 = "char/" + id_str + ".png";
        (void)sdk_.vfs()->mount_file_scoped(sdk_.ctx(), owner.c_str(), 260, p1.c_str(), ov.standing_art_path.c_str());
        (void)sdk_.vfs()->mount_file_scoped(sdk_.ctx(), owner.c_str(), 260, p2.c_str(), ov.standing_art_path.c_str());
    }
    if (!ov.awakened_art_path.empty()) {
        const std::string p1 = "char/1080/" + id_str + "u.png";
        const std::string p2 = "char/" + id_str + "u.png";
        (void)sdk_.vfs()->mount_file_scoped(sdk_.ctx(), owner.c_str(), 260, p1.c_str(), ov.awakened_art_path.c_str());
        (void)sdk_.vfs()->mount_file_scoped(sdk_.ctx(), owner.c_str(), 260, p2.c_str(), ov.awakened_art_path.c_str());
    }
    if (!ov.icon_path.empty()) {
        const std::string p1 = "char/" + id_str + "_icon.png";
        const std::string p2 = "char/1080/" + id_str + "_icon.png";
        (void)sdk_.vfs()->mount_file_scoped(sdk_.ctx(), owner.c_str(), 260, p1.c_str(), ov.icon_path.c_str());
        (void)sdk_.vfs()->mount_file_scoped(sdk_.ctx(), owner.c_str(), 260, p2.c_str(), ov.icon_path.c_str());
    }
}

bool StandalonePartnersExtension::register_override(PartnerVisualOverride spec) {
    if (spec.official_partner_id < 0) return false;
    std::lock_guard lock(mutex_);
    auto make_override_scope = [](std::string_view mod_id, int32_t partner_id) {
        std::string s = "partner_ov.";
        const std::string suffix = "." + std::to_string(partner_id);
        const size_t max_mod = (64u > s.size() + suffix.size()) ? (64u - s.size() - suffix.size()) : 0u;
        for (size_t i = 0; i < mod_id.size() && i < max_mod; ++i) {
            const unsigned char c = static_cast<unsigned char>(mod_id[i]);
            const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                            (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.';
            s.push_back(ok ? static_cast<char>(c) : '_');
        }
        s += suffix;
        return s;
    };
    if (auto prev = overrides_.find(spec.official_partner_id); prev != overrides_.end()) {
        if (prev->second.owner_mod_id != spec.owner_mod_id && sdk_.bound() && sdk_.vfs() && sdk_.vfs()->unmount_scoped) {
            const std::string owner = make_override_scope(prev->second.owner_mod_id, prev->first);
            sdk_.vfs()->unmount_scoped(sdk_.ctx(), owner.c_str());
        }
    }
    refresh_vfs_mounts_for_override(spec);
    overrides_[spec.official_partner_id] = std::move(spec);
    return true;
}

bool StandalonePartnersExtension::unregister_override(std::string_view owner_mod_id, int32_t official_partner_id) {
    {
        std::lock_guard lock(mutex_);
        auto it = overrides_.find(official_partner_id);
        if (it == overrides_.end()) return false;
        if (!owner_mod_id.empty() && it->second.owner_mod_id != owner_mod_id) return false;
        if (sdk_.bound() && sdk_.vfs() && sdk_.vfs()->unmount_scoped) {
            std::string owner = "partner_ov.";
            const std::string suffix = "." + std::to_string(official_partner_id);
            const size_t max_mod = (64u > owner.size() + suffix.size()) ? (64u - owner.size() - suffix.size()) : 0u;
            for (size_t i = 0; i < it->second.owner_mod_id.size() && i < max_mod; ++i) {
                const unsigned char c = static_cast<unsigned char>(it->second.owner_mod_id[i]);
                const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                                (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.';
                owner.push_back(ok ? static_cast<char>(c) : '_');
            }
            owner += suffix;
            sdk_.vfs()->unmount_scoped(sdk_.ctx(), owner.c_str());
        }
        overrides_.erase(it);
    }
    (void)restore_native_display();
    return true;
}

std::optional<PartnerVisualOverride> StandalonePartnersExtension::get_override(int32_t official_partner_id) const {
    std::lock_guard lock(mutex_);
    auto it = overrides_.find(official_partner_id);
    if (it == overrides_.end()) return std::nullopt;
    return it->second;
}

bool StandalonePartnersExtension::register_custom_partner(CustomPartnerSpec spec) {
    if (spec.id.empty()) return false;
    std::lock_guard lock(mutex_);
    custom_partners_[spec.id] = std::move(spec);
    return true;
}

bool StandalonePartnersExtension::unregister_custom_partner(std::string_view owner_mod_id,
                                                            std::string_view partner_id) {
    bool was_selected = false;
    {
        std::lock_guard lock(mutex_);
        auto it = custom_partners_.find(std::string(partner_id));
        if (it == custom_partners_.end()) return false;
        if (!owner_mod_id.empty() && it->second.owner_mod_id != owner_mod_id) return false;
        if (selected_custom_partner_ == partner_id) {
            selected_custom_partner_.clear();
            was_selected = true;
        }
        custom_partners_.erase(it);
    }
    if (was_selected) (void)restore_native_display();
    return true;
}

bool StandalonePartnersExtension::select_custom_partner(std::string_view partner_id) {
    bool cleared = false;
    std::string newly_selected;
    {
        std::lock_guard lock(mutex_);
        if (partner_id.empty()) {
            selected_custom_partner_.clear();
            cleared = true;
        } else {
            if (custom_partners_.find(std::string(partner_id)) == custom_partners_.end()) return false;
            selected_custom_partner_ = std::string(partner_id);
            newly_selected = selected_custom_partner_;
        }
    }
    std::optional<StoredPartnerRecord> selected_rec;
    if (store_.is_open()) {
        if (cleared) {
            (void)store_.set_selected_partner("");
        } else if (auto rec = store_.get(newly_selected)) {
            (void)store_.set_selected_partner(newly_selected);
            selected_rec = std::move(*rec);
        }
    }
    const auto sb = sandbox_mode_.load(std::memory_order_acquire);
    const auto net = sdk_.network_mode();
    selector_delay_ = 0;
    if (cleared) {
        (void)catalog_.restore_native_selection();
        const auto native = catalog_.get_native_selected_partner();
        last_observed_native_partner_ = native;
        if (native < kPartnerNativeIdMin || native > kPartnerNativeIdMax)
            catalog_.update_isolation_guard(sb, net, "");
        (void)restore_native_display();
        interaction_.on_partner_selected("");
        interaction_.restore_live_partner_visuals(std::max(0, native));
    } else {
        catalog_.update_isolation_guard(sb, net, newly_selected);
        if (selected_rec) {
            const bool allow_inject = LivePartnerCatalog::is_injection_allowed(
                sb, net, store_.global_toggles().native_catalog_enabled);
            if (allow_inject && catalog_.select_native_partner(selected_rec->native_id)) {
                last_observed_native_partner_ = selected_rec->native_id;
            }
        }
        interaction_.on_partner_selected(newly_selected);
        dispatch_non_gameplay_skill_event(ARK_PARTNER_EVENT_SELECTED, newly_selected, "", "");
    }
    return true;
}

std::string StandalonePartnersExtension::selected_custom_partner_id() const {
    std::lock_guard lock(mutex_);
    return selected_custom_partner_;
}

std::optional<CustomPartnerSpec> StandalonePartnersExtension::get_custom_partner(std::string_view partner_id) const {
    std::lock_guard lock(mutex_);
    auto it = custom_partners_.find(std::string(partner_id));
    if (it == custom_partners_.end()) return std::nullopt;
    return it->second;
}

std::vector<CustomPartnerSpec> StandalonePartnersExtension::list_custom_partners() const {
    std::lock_guard lock(mutex_);
    std::vector<CustomPartnerSpec> out;
    out.reserve(custom_partners_.size());
    for (const auto& kv : custom_partners_) out.push_back(kv.second);
    std::sort(out.begin(), out.end(), [](const CustomPartnerSpec& a, const CustomPartnerSpec& b) {
        return a.id < b.id;
    });
    return out;
}

void StandalonePartnersExtension::release_skill_lua_callbacks(const CustomSkillSpec& sk) const {
    if (!sdk_.bound() || !sdk_.lua() || !sdk_.lua()->lua_release_callback) return;
    auto rel = [&](ArkLuaCallbackRef ref) {
        if (ref != ARK_INVALID_LUA_CALLBACK_REF) sdk_.lua()->lua_release_callback(sdk_.ctx(), ref);
    };
    rel(sk.lua_on_judge);
    rel(sk.lua_on_tick);
    rel(sk.lua_on_partner_selected);
    rel(sk.lua_on_interact);
    rel(sk.lua_on_gameplay_enter);
    rel(sk.lua_on_combo_milestone);
    rel(sk.lua_on_hp_threshold);
    rel(sk.lua_on_gameplay_exit);
    rel(sk.lua_on_settle);
}

bool StandalonePartnersExtension::register_skill_v2(std::string_view owner_mod_id,
                                                    const ArkPartnerSkillV2Spec& spec) {
    if (spec.struct_size != 0 && spec.struct_size < sizeof(ArkPartnerSkillV2Spec)) return false;
    if (!spec.base || !spec.base->id || !spec.base->id[0]) return false;
    CustomSkillSpec sk{};
    sk.owner_mod_id = std::string(owner_mod_id);
    sk.id = spec.base->id;
    if (spec.base->name) sk.name = spec.base->name;
    if (spec.base->description) sk.description = spec.base->description;
    sk.gauge_kind = static_cast<ArkPartnerGaugeKind>(spec.base->gauge_kind);
    sk.initial_hp = spec.base->initial_hp;
    sk.max_hp = spec.base->max_hp > 0.0f ? spec.base->max_hp : 100.0f;
    sk.clear_threshold = spec.base->clear_threshold;
    sk.fail_on_zero = spec.base->fail_on_zero != 0;
    sk.hide_lifebar = spec.base->hide_lifebar != 0;
    sk.max_pure_hp_delta = spec.base->max_pure_hp_delta;
    sk.pure_hp_delta = spec.base->pure_hp_delta;
    sk.far_hp_delta = spec.base->far_hp_delta;
    sk.lost_hp_delta = spec.base->lost_hp_delta;
    sk.drain_hp_per_sec = spec.base->drain_hp_per_sec;
    sk.world_step_multiplier = spec.base->world_step_multiplier > 0.0f ? spec.base->world_step_multiplier : 1.0f;
    sk.requires_offline = spec.requires_offline != 0;
    sk.combo_milestone_step = std::max(0, spec.combo_milestone_step);
    sk.hp_threshold = std::isfinite(spec.hp_threshold) ? spec.hp_threshold : 0.0f;
    sk.event_mask = spec.event_mask != 0 ? spec.event_mask : 0xFFFFFFFFu;
    if (spec.config_schema_json) sk.config_schema_json = spec.config_schema_json;
    sk.c_on_event = spec.on_event;
    sk.c_user_data = spec.user_data;
    return register_skill(std::move(sk));
}

bool StandalonePartnersExtension::register_skill(CustomSkillSpec spec) {
    if (spec.id.empty()) {
        release_skill_lua_callbacks(spec);
        return false;
    }
    if (spec.max_hp <= 0.0f) spec.max_hp = 100.0f;
    if (spec.world_step_multiplier <= 0.0f) spec.world_step_multiplier = 1.0f;
    std::optional<CustomSkillSpec> prev;
    {
        std::lock_guard lock(mutex_);
        if (auto it = skills_.find(spec.id); it != skills_.end()) {
            prev = std::move(it->second);
        }
        skills_[spec.id] = std::move(spec);
    }
    if (prev) release_skill_lua_callbacks(*prev);
    return true;
}

bool StandalonePartnersExtension::unregister_skill(std::string_view owner_mod_id, std::string_view skill_id) {
    std::optional<CustomSkillSpec> removed;
    {
        std::lock_guard lock(mutex_);
        auto it = skills_.find(std::string(skill_id));
        if (it == skills_.end()) return false;
        if (!owner_mod_id.empty() && it->second.owner_mod_id != owner_mod_id) return false;
        if (active_skill_id_ == skill_id) active_skill_id_.clear();
        removed = std::move(it->second);
        skills_.erase(it);
    }
    if (removed) release_skill_lua_callbacks(*removed);
    return true;
}

bool StandalonePartnersExtension::set_active_skill(std::string_view skill_id) {
    std::lock_guard lock(mutex_);
    if (skill_id.empty()) {
        active_skill_id_.clear();
        return true;
    }
    if (skills_.find(std::string(skill_id)) == skills_.end()) return false;
    active_skill_id_ = std::string(skill_id);
    return true;
}

std::string StandalonePartnersExtension::active_skill_id() const {
    std::lock_guard lock(mutex_);
    return active_skill_id_;
}

std::optional<CustomSkillSpec> StandalonePartnersExtension::get_skill(std::string_view skill_id) const {
    std::lock_guard lock(mutex_);
    auto it = skills_.find(std::string(skill_id));
    if (it == skills_.end()) return std::nullopt;
    return it->second;
}

std::vector<CustomSkillSpec> StandalonePartnersExtension::list_skills() const {
    std::lock_guard lock(mutex_);
    std::vector<CustomSkillSpec> out;
    out.reserve(skills_.size());
    for (const auto& kv : skills_) out.push_back(kv.second);
    std::sort(out.begin(), out.end(), [](const CustomSkillSpec& a, const CustomSkillSpec& b) {
        return a.id < b.id;
    });
    return out;
}

std::optional<CustomSkillSpec> StandalonePartnersExtension::resolve_effective_skill_locked() const {
    if (!active_skill_id_.empty()) {
        auto it = skills_.find(active_skill_id_);
        if (it != skills_.end()) return it->second;
    }
    if (!selected_custom_partner_.empty()) {
        if (store_.is_open()) {
            if (auto rec = store_.get(selected_custom_partner_)) {
                for (const auto& b : rec->skill_bindings) {
                    if (!b.enabled) continue;
                    auto sit = skills_.find(b.skill_id);
                    if (sit != skills_.end()) return sit->second;
                }
            }
        }
        auto pit = custom_partners_.find(selected_custom_partner_);
        if (pit != custom_partners_.end() && !pit->second.skill_id.empty()) {
            auto sit = skills_.find(pit->second.skill_id);
            if (sit != skills_.end()) return sit->second;
        }
    }
    return std::nullopt;
}

std::string StandalonePartnersExtension::merge_skill_config_with_schema(std::string_view schema_json,
                                                                        std::string_view override_json) const {
    JsonValue merged = JsonValue::object();
    if (!schema_json.empty()) {
        JsonValue sj;
        if (json_parse(schema_json, sj)) {
            const JsonValue* items = sj.is_array() ? &sj : (sj.is_object() ? sj.find("fields") : nullptr);
            if (items && items->is_array()) {
                for (const auto& f : items->arr_val) {
                    if (!f.is_object()) continue;
                    const auto* kv = f.find("key");
                    const auto* dv = f.find("default");
                    if (kv && kv->is_string() && !kv->str_val.empty() && dv) {
                        merged.obj_val[kv->str_val] = *dv;
                    }
                }
            }
        }
    }
    if (!override_json.empty()) {
        JsonValue ov;
        if (json_parse(override_json, ov) && ov.is_object()) {
            for (const auto& [k, v] : ov.obj_val) {
                merged.obj_val[k] = v;
            }
        }
    }
    return json_serialize(merged);
}

std::vector<StandalonePartnersExtension::BoundSkillEntry>
StandalonePartnersExtension::resolve_active_bound_skills_locked() const {
    std::vector<BoundSkillEntry> out;
    std::unordered_set<std::string> seen;

    if (!selected_custom_partner_.empty() && store_.is_open()) {
        if (auto rec = store_.get(selected_custom_partner_)) {
            for (const auto& b : rec->skill_bindings) {
                if (!b.enabled) continue;
                auto sit = skills_.find(b.skill_id);
                if (sit == skills_.end()) continue;
                if (!b.mod_id.empty() && !sit->second.owner_mod_id.empty() &&
                    sit->second.owner_mod_id != b.mod_id) {
                    continue;
                }
                if (seen.insert(b.skill_id).second) {
                    BoundSkillEntry e{};
                    e.skill = sit->second;
                    e.effective_config_json = merge_skill_config_with_schema(sit->second.config_schema_json, b.config_json);
                    out.push_back(std::move(e));
                }
            }
        }
    }

    if (out.empty()) {
        if (auto fallback = resolve_effective_skill_locked()) {
            BoundSkillEntry e{};
            e.effective_config_json = merge_skill_config_with_schema(fallback->config_schema_json, "{}");
            e.skill = std::move(*fallback);
            out.push_back(std::move(e));
        }
    }
    return out;
}

float StandalonePartnersExtension::active_world_step_multiplier() const {
    if (sandbox_mode_.load(std::memory_order_acquire) != ARK_SANDBOX_OFFLINE) return 1.0f;
    std::lock_guard lock(mutex_);
    if (auto sk = resolve_effective_skill_locked()) {
        if (!std::isfinite(sk->world_step_multiplier) || sk->world_step_multiplier <= 0.0f) return 1.0f;
        return std::clamp(sk->world_step_multiplier, 0.01f, 100.0f);
    }
    return 1.0f;
}

std::optional<PartnerDisplayInfo> StandalonePartnersExtension::resolve_display_override(
    int32_t official_partner_id) const {
    if (official_partner_id < 0) return std::nullopt;
    std::lock_guard lock(mutex_);
    const auto it = overrides_.find(official_partner_id);
    if (it == overrides_.end()) return std::nullopt;
    PartnerDisplayInfo out{};
    out.valid = true;
    out.is_custom = false;
    out.stats_enabled = false; // Compliance: official partner 3D stats are never mutated.
    out.official_partner_id = official_partner_id;
    out.owner_mod_id = it->second.owner_mod_id;
    out.display_name = it->second.display_name;
    out.flavor_quote = it->second.flavor_quote;
    return out;
}

std::optional<PartnerDisplayInfo> StandalonePartnersExtension::resolve_selected_custom_display() const {
    const bool offline = sandbox_mode_.load(std::memory_order_acquire) == ARK_SANDBOX_OFFLINE;
    std::lock_guard lock(mutex_);
    if (selected_custom_partner_.empty()) return std::nullopt;
    const auto it = custom_partners_.find(selected_custom_partner_);
    if (it == custom_partners_.end()) return std::nullopt;
    const auto& p = it->second;
    PartnerDisplayInfo out{};
    out.valid = true;
    out.is_custom = true;
    out.stats_enabled = offline; // Compliance: custom 3D stats are displayed strictly in Offline sandbox.
    out.official_partner_id = -1;
    out.owner_mod_id = p.owner_mod_id;
    out.partner_id = p.id;
    out.display_name = p.name;
    out.title = p.title;
    out.flavor_quote = p.flavor_quote.empty() ? p.title : p.flavor_quote;
    out.skill_description = p.skill_description;
    if (out.skill_description.empty() && !p.skill_id.empty()) {
        if (const auto sit = skills_.find(p.skill_id); sit != skills_.end()) {
            out.skill_description = sit->second.description;
        }
    }
    if (offline) {
        out.frag_stat = p.frag_stat;
        out.step_stat = p.step_stat;
        out.over_stat = p.over_stat;
    }
    return out;
}

std::optional<PartnerDisplayInfo> StandalonePartnersExtension::resolve_active_display(
    int32_t official_partner_id) const {
    if (auto custom = resolve_selected_custom_display()) return custom;
    if (official_partner_id >= 0) return resolve_display_override(official_partner_id);
    return std::nullopt;
}

bool StandalonePartnersExtension::apply_native_display(uint64_t root_handle, int32_t official_partner_id) {
    if (root_handle == kInvalidNodeHandle || !ui_tree_ || !ui_tree_->set_handle_text ||
        !ui_tree_->is_handle_valid || !ui_tree_->is_handle_valid(root_handle)) {
        return false;
    }
    const auto info = resolve_active_display(official_partner_id);
    if (!info || !info->valid) {
        (void)restore_native_display();
        return false;
    }

    const bool has_get_by_id = ARK_API_HAS_FIELD(ui_tree_, ArkUiTreeAPI, get_by_id) && ui_tree_->get_by_id;
    const bool has_find_rec = ARK_API_HAS_FIELD(ui_tree_, ArkUiTreeAPI, find_child_recursive_handle) &&
                              ui_tree_->find_child_recursive_handle;
    const bool has_get_text = ARK_API_HAS_FIELD(ui_tree_, ArkUiTreeAPI, get_handle_text) &&
                              ui_tree_->get_handle_text;
    const bool selector = !display_scenes_.empty() && display_scenes_.back().first == root_handle &&
                          display_scenes_.back().second != "SongSelectScene";
    auto read_label = [&](uint64_t h) -> std::optional<std::string> {
        if (!has_get_text) return std::nullopt;
        char buf[2048]{};
        size_t size = 0;
        if (!ui_tree_->get_handle_text(h, buf, sizeof(buf), &size) || size >= sizeof(buf)) return std::nullopt;
        return std::string(buf, size);
    };

    auto resolve_label = [&](std::initializer_list<const char*> ids,
                             std::initializer_list<const char*> fallback_names) -> uint64_t {
        if (has_get_by_id) {
            for (const char* id : ids) {
                const uint64_t h = ui_tree_->get_by_id(id, root_handle);
                if (h != kInvalidNodeHandle && ui_tree_->is_handle_valid(h)) return h;
            }
        }
        if (has_find_rec) {
            for (const char* nm : fallback_names) {
                const uint64_t h = ui_tree_->find_child_recursive_handle(root_handle, nm, 16);
                if (h != kInvalidNodeHandle && ui_tree_->is_handle_valid(h)) return h;
            }
        }
        return kInvalidNodeHandle;
    };

    std::unordered_set<uint64_t> touched;
    std::vector<std::pair<uint64_t, std::string>> to_restore_stale;
    size_t patched_count = 0;

    auto patch_slot = [&](uint64_t h, const std::string& text) -> bool {
        if (text.empty()) return true;
        if (!h) return false;
        auto current = read_label(h);
        if (has_get_text && !current) return false; // Never call Text methods on a container or Sprite.
        if ((!current || *current != text) && !ui_tree_->set_handle_text(h, text.c_str())) return false;
        {
            std::lock_guard lock(display_mutex_);
            auto last = applied_display_text_.find(h);
            if (last == applied_display_text_.end() || (current && *current != last->second)) {
                patched_display_nodes_[h] = current.value_or("");
            }
            applied_display_text_[h] = text;
        }
        touched.insert(h);
        ++patched_count;
        bool visible = true;
        return !ui_tree_->is_handle_visible || !ui_tree_->is_handle_visible(h, &visible) || visible;
    };

    const bool name_ok = patch_slot(resolve_label({"ark:partner/name", "ark:song-select/partner-name"},
        {"partner_name", "partnerName", "chara_name", "character_name", "name", "label_name", "txt_name"}),
        info->display_name);
    const bool title_ok = info->title.empty() || info->title == info->flavor_quote ||
        patch_slot(resolve_label({"ark:partner/title"}, {"partner_title", "character_title", "title"}), info->title);
    const bool quote_ok = patch_slot(resolve_label({"ark:partner/quote"},
        {"flavor_quote", "flavorQuote", "partner_quote", "quote", "subtitle"}), info->flavor_quote);
    const bool skill_ok = patch_slot(resolve_label({"ark:partner/skill", "ark:song-select/partner-skill"},
        {"skill_text", "skill_description", "skillDesc", "skill_desc", "skill", "ability_desc", "ability"}),
        info->skill_description);

    std::string missing_stats;
    if (info->stats_enabled) {
        if (!patch_slot(resolve_label({"ark:partner/frag"}, {"frag_value", "frag_stat", "fragStat", "stat_frag", "frag", "txt_frag"}),
                        format_partner_stat(info->frag_stat))) missing_stats += "FRAG " + format_partner_stat(info->frag_stat);
        if (!patch_slot(resolve_label({"ark:partner/step"}, {"step_value", "step_stat", "stepStat", "stat_step", "step", "txt_step"}),
                        format_partner_stat(info->step_stat))) missing_stats += "   STEP " + format_partner_stat(info->step_stat);
        if (!patch_slot(resolve_label({"ark:partner/over"}, {"overdrive_value", "over_stat", "overStat", "stat_over", "over", "txt_over"}),
                        format_partner_stat(info->over_stat))) missing_stats += "   OVER " + format_partner_stat(info->over_stat);
    }

    // Never spawn a floating white top-center caption overlay on PartnerSelectDialog:
    // authentic PartnerSelectDialog name/subtitle/skill/stats labels are updated directly
    // via CommunityMode::updateCharacterUi + CharacterAbilityDescriptionOnly::getDescription.
    if (selector_caption_) {
        if (ui_tree_->is_handle_valid(selector_caption_)) (void)ui_tree_->remove_handle_node(selector_caption_);
        selector_caption_ = 0;
    }
    (void)selector;
    (void)name_ok;
    (void)title_ok;
    (void)quote_ok;
    (void)skill_ok;
    (void)missing_stats;

    {
        std::lock_guard lock(display_mutex_);
        for (auto it = patched_display_nodes_.begin(); it != patched_display_nodes_.end();) {
            if (!touched.contains(it->first)) {
                if (ui_tree_->is_handle_valid(it->first) &&
                    (!has_get_text || read_label(it->first) == applied_display_text_[it->first])) {
                    to_restore_stale.emplace_back(it->first, std::move(it->second));
                }
                applied_display_text_.erase(it->first);
                it = patched_display_nodes_.erase(it);
            } else {
                ++it;
            }
        }
        patched_display_root_ = patched_count ? root_handle : kInvalidNodeHandle;
        patched_display_owner_mod_ = patched_count ? info->owner_mod_id : std::string{};
    }

    for (const auto& [h, orig] : to_restore_stale) {
        if (ui_tree_->is_handle_valid(h)) {
            (void)ui_tree_->set_handle_text(h, orig.c_str());
        }
    }
    return patched_count > 0;
}

int32_t StandalonePartnersExtension::restore_native_display() {
    std::unordered_map<uint64_t, std::string> to_restore, applied;
    {
        std::lock_guard lock(display_mutex_);
        to_restore.swap(patched_display_nodes_);
        applied.swap(applied_display_text_);
        patched_display_root_ = kInvalidNodeHandle;
        patched_display_owner_mod_.clear();
    }
    int32_t restored = 0;
    if (ui_tree_ && ui_tree_->set_handle_text && ui_tree_->is_handle_valid) {
        if (selector_caption_ && ui_tree_->is_handle_valid(selector_caption_))
            (void)ui_tree_->remove_handle_node(selector_caption_);
        selector_caption_ = 0;
        for (const auto& [h, orig] : to_restore) {
            if (!h || !ui_tree_->is_handle_valid(h)) continue;
            if (ARK_API_HAS_FIELD(ui_tree_, ArkUiTreeAPI, get_handle_text) && ui_tree_->get_handle_text) {
                char buf[2048]{};
                size_t len = 0;
                if (!ui_tree_->get_handle_text(h, buf, sizeof(buf), &len) || len >= sizeof(buf) ||
                    std::string_view(buf, len) != applied[h]) continue;
            }
            if (ui_tree_->set_handle_text(h, orig.c_str())) ++restored;
        }
    }
    return restored;
}

std::optional<int32_t> StandalonePartnersExtension::query_native_gauge_type() const {
    if (sandbox_mode_.load(std::memory_order_acquire) != ARK_SANDBOX_OFFLINE) return std::nullopt;
    std::lock_guard lock(mutex_);
    auto sk = resolve_effective_skill_locked();
    if (!sk) return std::nullopt;
    switch (sk->gauge_kind) {
        case ARK_GAUGE_EASY:     return 1;
        case ARK_GAUGE_HARD:
        case ARK_GAUGE_TEMPEST:
        case ARK_GAUGE_FATALIS:
        case ARK_GAUGE_OVERLOAD: return 2;
        default:                 return 0;
    }
}

std::optional<int32_t> StandalonePartnersExtension::query_native_gauge_visual() const {
    if (sandbox_mode_.load(std::memory_order_acquire) != ARK_SANDBOX_OFFLINE) return std::nullopt;
    std::lock_guard lock(mutex_);
    auto sk = resolve_effective_skill_locked();
    if (!sk) return std::nullopt;
    switch (sk->gauge_kind) {
        case ARK_GAUGE_EASY:     return 1;
        case ARK_GAUGE_HARD:
        case ARK_GAUGE_TEMPEST:
        case ARK_GAUGE_FATALIS:
        case ARK_GAUGE_OVERLOAD: return 0;
        default:                 return 2;
    }
}

std::optional<float> StandalonePartnersExtension::query_native_extra_lost_damage() const {
    if (sandbox_mode_.load(std::memory_order_acquire) != ARK_SANDBOX_OFFLINE) return std::nullopt;
    std::lock_guard lock(mutex_);
    auto sk = resolve_effective_skill_locked();
    if (!sk) return std::nullopt;
    // Suppress the underlying official partner's extra LOST damage so `on_note_judged`
    // is the single source of truth for `sk->lost_hp_delta` (avoids double HP drain).
    return 0.0f;
}

std::optional<float> StandalonePartnersExtension::query_native_drain_interval_sec() const {
    if (sandbox_mode_.load(std::memory_order_acquire) != ARK_SANDBOX_OFFLINE) return std::nullopt;
    std::lock_guard lock(mutex_);
    auto sk = resolve_effective_skill_locked();
    if (!sk) return std::nullopt;
    // Suppress native fixed-interval HP drain so `on_frame_tick` applies the exact
    // `sk->drain_hp_per_sec * dt` once without double draining.
    return -1.0f;
}

namespace {

std::string wrap_skill_description_utf8(std::string_view text, size_t max_cols = 32) {
    if (text.empty()) return {};
    std::string out;
    out.reserve(text.size() + 16);

    auto decode_cp = [&](size_t pos, uint32_t& cp) -> size_t {
        const auto b0 = static_cast<unsigned char>(text[pos]);
        if (b0 < 0x80u) { cp = b0; return 1; }
        if ((b0 & 0xE0u) == 0xC0u && pos + 1 < text.size()) {
            cp = ((b0 & 0x1Fu) << 6) | (static_cast<unsigned char>(text[pos + 1]) & 0x3Fu);
            return 2;
        }
        if ((b0 & 0xF0u) == 0xE0u && pos + 2 < text.size()) {
            cp = ((b0 & 0x0Fu) << 12) |
                 ((static_cast<unsigned char>(text[pos + 1]) & 0x3Fu) << 6) |
                 (static_cast<unsigned char>(text[pos + 2]) & 0x3Fu);
            return 3;
        }
        if ((b0 & 0xF8u) == 0xF0u && pos + 3 < text.size()) {
            cp = ((b0 & 0x07u) << 18) |
                 ((static_cast<unsigned char>(text[pos + 1]) & 0x3Fu) << 12) |
                 ((static_cast<unsigned char>(text[pos + 2]) & 0x3Fu) << 6) |
                 (static_cast<unsigned char>(text[pos + 3]) & 0x3Fu);
            return 4;
        }
        cp = b0;
        return 1;
    };

    auto cp_width = [](uint32_t cp) -> size_t {
        if (cp < 0x80u) return 1;
        if ((cp >= 0x1100u && cp <= 0x11FFu) || (cp >= 0x2E80u && cp <= 0x9FFFu) ||
            (cp >= 0xAC00u && cp <= 0xD7AFu) || (cp >= 0xF900u && cp <= 0xFAFFu) ||
            (cp >= 0xFE10u && cp <= 0xFE6Fu) || (cp >= 0xFF00u && cp <= 0xFFEFu) ||
            (cp >= 0x3000u && cp <= 0x303Fu)) {
            return 2;
        }
        return 1;
    };

    auto is_closing_punct = [](uint32_t cp) -> bool {
        return cp == ',' || cp == '.' || cp == ';' || cp == ':' || cp == '!' || cp == '?' ||
               cp == ')' || cp == ']' || cp == 0xFF0Cu || cp == 0x3002u || cp == 0x3001u ||
               cp == 0xFF1Bu || cp == 0xFF1Au || cp == 0xFF01u || cp == 0xFF1Fu ||
               cp == 0xFF09u || cp == 0x300Bu || cp == 0x3011u || cp == 0x300Du || cp == 0x300Fu;
    };

    size_t col = 0;
    size_t last_space_out = std::string::npos;
    size_t col_after_space = 0;
    size_t i = 0;
    while (i < text.size()) {
        if (text[i] == '\r') { ++i; continue; }
        if (text[i] == '\n') {
            out.push_back('\n');
            col = 0;
            last_space_out = std::string::npos;
            col_after_space = 0;
            ++i;
            continue;
        }
        uint32_t cp = 0;
        const size_t step = decode_cp(i, cp);
        const size_t w = cp_width(cp);
        if (col > 0 && (col + w) > max_cols && !is_closing_punct(cp)) {
            if (cp == ' ') {
                out.push_back('\n');
                col = 0;
                last_space_out = std::string::npos;
                col_after_space = 0;
                i += step;
                continue;
            }
            if (last_space_out != std::string::npos && col_after_space <= (max_cols / 2 + 4)) {
                out[last_space_out] = '\n';
                col = col_after_space;
                last_space_out = std::string::npos;
                col_after_space = 0;
            } else {
                out.push_back('\n');
                col = 0;
                last_space_out = std::string::npos;
                col_after_space = 0;
            }
        }
        if (cp == ' ') {
            last_space_out = out.size();
            col_after_space = 0;
        } else if (last_space_out != std::string::npos) {
            col_after_space += w;
        }
        out.append(text.data() + i, step);
        col += w;
        i += step;
    }
    return out;
}

} // namespace

std::string StandalonePartnersExtension::resolve_partner_skill_description(const StoredPartnerRecord& rec) const {
    if (!rec.skill_description.empty()) return wrap_skill_description_utf8(rec.skill_description);
    std::lock_guard lock(mutex_);
    for (const auto& b : rec.skill_bindings) {
        if (!b.enabled || b.skill_id.empty()) continue;
        if (auto it = skills_.find(b.skill_id); it != skills_.end() && !it->second.description.empty()) {
            return wrap_skill_description_utf8(it->second.description);
        }
    }
    return {};
}

std::optional<std::string> StandalonePartnersExtension::query_native_ability_description(
    const void* ability_ptr) const {
    if (auto desc = catalog_.resolve_ability_description(ability_ptr)) {
        return desc;
    }
    return std::nullopt;
}

void StandalonePartnersExtension::on_native_skill_banner_shown() {
    if (!in_gameplay_.load(std::memory_order_acquire)) return;
    const std::string pid = selected_custom_partner_id();
    if (!pid.empty()) {
        (void)interaction_.on_gameplay_start(pid);
    }
}

void StandalonePartnersExtension::on_gameplay_enter() {
    in_gameplay_.store(true, std::memory_order_release);
    std::vector<BoundSkillEntry> bound_skills;
    std::string pid;
    int32_t nid = -1;
    std::optional<CustomPartnerSpec> partner;
    {
        std::lock_guard lock(mutex_);
        elapsed_sec_ = 0.0f;
        skill_failed_ = false;
        last_combo_milestone_ = 0;
        hp_threshold_fired_ = false;
        bound_skills = resolve_active_bound_skills_locked();
        pid = selected_custom_partner_;
        if (!pid.empty()) {
            if (auto pit = custom_partners_.find(pid); pit != custom_partners_.end()) partner = pit->second;
        }
        if (!bound_skills.empty()) {
            live_hp_ = bound_skills[0].skill.initial_hp;
            live_max_hp_ = bound_skills[0].skill.max_hp;
        }
    }
    if (store_.is_open() && !pid.empty()) {
        if (auto rec = store_.get(pid)) nid = rec->native_id;
    }
    // When CutinEffectLayer::onEnter is hooked (all live game builds), defer game_start voice
    // until the authentic gameplay skill banner actually slides in on screen.
    if (!pid.empty() && !cutin_vtable_hooked_) {
        (void)interaction_.on_gameplay_start(pid);
    }
    if (bound_skills.empty()) return;
    if (sandbox_mode_.load(std::memory_order_acquire) != ARK_SANDBOX_OFFLINE) return;

    const auto& primary = bound_skills[0].skill;
    if (gameplay_ && gameplay_->latch_chart_not_saved) {
        const std::string reason = "custom_partner_skill:" + primary.id;
        (void)gameplay_->latch_chart_not_saved(reason.c_str());
    }
    if (gameplay_) {
        if ((primary.initial_hp > 0.0f || primary.fail_on_zero) && gameplay_->set_hp) {
            (void)gameplay_->set_hp(primary.initial_hp);
        }
        if (primary.hide_lifebar && gameplay_->get_hp_bar_handle && ui_tree_ && ui_tree_->set_handle_visible) {
            const uint64_t hp_h = gameplay_->get_hp_bar_handle();
            if (hp_h != kInvalidNodeHandle) (void)ui_tree_->set_handle_visible(hp_h, false);
        }
    }

    ArkSkillTickState st{};
    st.hp = primary.initial_hp;
    st.max_hp = primary.max_hp;
    for (const auto& entry : bound_skills) {
        const auto dec = dispatch_skill_event_single(entry, ARK_PARTNER_EVENT_GAMEPLAY_ENTER, 0.0f, st,
                                                     pid, nid, "GameplayScene", "", false, false, false, false);
        if (std::abs(dec.hp_delta) > 1e-5f || dec.fail_now || dec.trigger_cutin) {
            PendingDecisionEffects fx{};
            {
                std::lock_guard lock(mutex_);
                fx = apply_decision_locked(dec, partner ? &*partner : nullptr);
            }
            execute_decision_effects(fx);
        }
    }
}

void StandalonePartnersExtension::on_gameplay_exit() {
    const bool was_in = in_gameplay_.exchange(false, std::memory_order_acq_rel);
    interaction_.on_gameplay_exit();
    clear_cutin_nodes();
    if (!was_in || sandbox_mode_.load(std::memory_order_acquire) != ARK_SANDBOX_OFFLINE) return;

    std::vector<BoundSkillEntry> bound_skills;
    std::string pid;
    int32_t nid = -1;
    ArkSkillTickState st{};
    {
        std::lock_guard lock(mutex_);
        bound_skills = resolve_active_bound_skills_locked();
        pid = selected_custom_partner_;
        st.hp = live_hp_;
        st.max_hp = live_max_hp_;
        st.elapsed_sec = elapsed_sec_;
    }
    if (store_.is_open() && !pid.empty()) {
        if (auto rec = store_.get(pid)) nid = rec->native_id;
    }
    for (const auto& entry : bound_skills) {
        (void)dispatch_skill_event_single(entry, ARK_PARTNER_EVENT_GAMEPLAY_EXIT, 0.0f, st,
                                          pid, nid, "GameplayScene", "", false, false, false, false);
    }
}

void StandalonePartnersExtension::on_settle(const ArkGameplaySettleEvent& ev) {
    const bool cleared = ev.cleared != 0 && ev.track_lost == 0;
    const bool track_lost = ev.track_lost != 0;
    const bool full_recall = cleared && ev.lost == 0;
    const bool pure_memory = full_recall && ev.far == 0;

    std::string pid;
    int32_t nid = -1;
    std::vector<BoundSkillEntry> bound_skills;
    {
        std::lock_guard lock(mutex_);
        pid = selected_custom_partner_;
        bound_skills = resolve_active_bound_skills_locked();
    }
    if (store_.is_open() && !pid.empty()) {
        if (auto rec = store_.get(pid)) nid = rec->native_id;
    }

    if (!pid.empty()) {
        interaction_.on_settle(pid, cleared, track_lost, full_recall, pure_memory);
    }

    const bool offline = sandbox_mode_.load(std::memory_order_acquire) == ARK_SANDBOX_OFFLINE;
    ArkSkillTickState st{};
    st.hp = ev.hp;
    st.max_hp = live_max_hp_;
    st.score = ev.score;
    st.combo = ev.max_combo;
    st.max_pure = ev.max_pure;
    st.pure = ev.pure;
    st.far = ev.far;
    st.lost = ev.lost;
    for (const auto& entry : bound_skills) {
        if (entry.skill.requires_offline && !offline) continue;
        (void)dispatch_skill_event_single(entry, ARK_PARTNER_EVENT_SETTLE, 0.0f, st,
                                          pid, nid, "ResultScene", "",
                                          cleared, track_lost, full_recall, pure_memory);
    }
}

SkillRuntimeDecision StandalonePartnersExtension::dispatch_skill_event_single(
    const BoundSkillEntry& entry,
    ArkPartnerSkillEventKind kind,
    float dt,
    const ArkSkillTickState& st,
    std::string_view partner_id,
    int32_t native_id,
    std::string_view scene_name,
    std::string_view zone_id,
    bool cleared,
    bool track_lost,
    bool full_recall,
    bool pure_memory) const {
    SkillRuntimeDecision out{};
    const auto& sk = entry.skill;
    const uint32_t bit = 1u << static_cast<uint32_t>(kind);
    if ((sk.event_mask & bit) == 0u) return out;

    const std::string pid_str(partner_id);
    const std::string scene_str(scene_name);
    const std::string zone_str(zone_id);

    ArkPartnerSkillEventContext ctx{};
    ctx.struct_size = static_cast<uint32_t>(sizeof(ArkPartnerSkillEventContext));
    ctx.event_kind = static_cast<uint32_t>(kind);
    ctx.dt = dt;
    ctx.native_partner_id = native_id;
    ctx.tick_state = st;
    ctx.cleared = cleared ? 1u : 0u;
    ctx.track_lost = track_lost ? 1u : 0u;
    ctx.full_recall = full_recall ? 1u : 0u;
    ctx.pure_memory = pure_memory ? 1u : 0u;
    ctx.partner_id = pid_str.c_str();
    ctx.scene_name = scene_str.c_str();
    ctx.zone_id = zone_str.c_str();
    ctx.config_json = entry.effective_config_json.c_str();

    if (sk.c_on_event) {
        ArkSkillDecision cdec{};
        sk.c_on_event(&ctx, &cdec, sk.c_user_data);
        out.hp_delta = cdec.hp_delta;
        out.fail_now = cdec.fail_now != 0;
        out.trigger_cutin = cdec.trigger_cutin != 0;
        if (cdec.cutin_caption) out.cutin_caption = cdec.cutin_caption;
        return out;
    }

    ArkLuaCallbackRef lua_cb = ARK_INVALID_LUA_CALLBACK_REF;
    switch (kind) {
        case ARK_PARTNER_EVENT_SELECTED:        lua_cb = sk.lua_on_partner_selected; break;
        case ARK_PARTNER_EVENT_INTERACT:        lua_cb = sk.lua_on_interact; break;
        case ARK_PARTNER_EVENT_GAMEPLAY_ENTER:  lua_cb = sk.lua_on_gameplay_enter; break;
        case ARK_PARTNER_EVENT_COMBO_MILESTONE: lua_cb = sk.lua_on_combo_milestone; break;
        case ARK_PARTNER_EVENT_HP_THRESHOLD:    lua_cb = sk.lua_on_hp_threshold; break;
        case ARK_PARTNER_EVENT_GAMEPLAY_EXIT:   lua_cb = sk.lua_on_gameplay_exit; break;
        case ARK_PARTNER_EVENT_SETTLE:          lua_cb = sk.lua_on_settle; break;
        default: break;
    }
    if (lua_cb != ARK_INVALID_LUA_CALLBACK_REF && sdk_.bound() && sdk_.lua() &&
        sdk_.lua()->lua_invoke_callback_ex) {
        struct Setup {
            const ArkHostLuaBridgeAPI* lua;
            const ArkPartnerSkillEventContext* ev;
        } setup{sdk_.lua(), &ctx};
        struct Result {
            const ArkHostLuaBridgeAPI* lua;
            SkillRuntimeDecision* dec;
        } res{sdk_.lua(), &out};
        (void)sdk_.lua()->lua_invoke_callback_ex(
            sdk_.ctx(), lua_cb,
            [](ArkLuaCallContext* call, void* ud) {
                auto* s = static_cast<Setup*>(ud);
                push_skill_event_context_arg(call, s->lua, *s->ev);
            },
            &setup,
            [](ArkLuaCallContext* call, const ArkValue* results, size_t count, void* ud) {
                auto* r = static_cast<Result*>(ud);
                if (results && count > 0) *r->dec = parse_skill_decision_value(call, r->lua, results[0]);
            },
            &res);
    }
    return out;
}

void StandalonePartnersExtension::dispatch_non_gameplay_skill_event(ArkPartnerSkillEventKind kind,
                                                                    std::string_view partner_id,
                                                                    std::string_view scene_name,
                                                                    std::string_view zone_id) {
    std::vector<BoundSkillEntry> bound_skills;
    int32_t nid = -1;
    {
        std::lock_guard lock(mutex_);
        if (selected_custom_partner_ != partner_id) return;
        bound_skills = resolve_active_bound_skills_locked();
    }
    if (store_.is_open() && !partner_id.empty()) {
        if (auto rec = store_.get(partner_id)) nid = rec->native_id;
    }
    ArkSkillTickState empty_st{};
    for (const auto& entry : bound_skills) {
        (void)dispatch_skill_event_single(entry, kind, 0.0f, empty_st,
                                          partner_id, nid, scene_name, zone_id,
                                          false, false, false, false);
    }
}

SkillRuntimeDecision StandalonePartnersExtension::invoke_skill_judge(const CustomSkillSpec& sk,
                                                                     const ArkSkillTickState& st) const {
    SkillRuntimeDecision out{};
    if (sk.c_on_judge) {
        ArkSkillDecision cdec{};
        sk.c_on_judge(&st, &cdec, sk.c_user_data);
        out.hp_delta = cdec.hp_delta;
        out.fail_now = cdec.fail_now != 0;
        out.trigger_cutin = cdec.trigger_cutin != 0;
        if (cdec.cutin_caption) out.cutin_caption = cdec.cutin_caption;
        return out;
    }
    if (sk.lua_on_judge != ARK_INVALID_LUA_CALLBACK_REF && sdk_.bound() && sdk_.lua() &&
        sdk_.lua()->lua_invoke_callback_ex) {
        struct Setup {
            const ArkHostLuaBridgeAPI* lua;
            const ArkSkillTickState* st;
        } setup{sdk_.lua(), &st};
        struct Result {
            const ArkHostLuaBridgeAPI* lua;
            SkillRuntimeDecision* dec;
        } res{sdk_.lua(), &out};
        (void)sdk_.lua()->lua_invoke_callback_ex(
            sdk_.ctx(), sk.lua_on_judge,
            [](ArkLuaCallContext* call, void* ud) {
                auto* s = static_cast<Setup*>(ud);
                push_skill_tick_state_arg(call, s->lua, *s->st);
            },
            &setup,
            [](ArkLuaCallContext* call, const ArkValue* results, size_t count, void* ud) {
                auto* r = static_cast<Result*>(ud);
                if (results && count > 0) *r->dec = parse_skill_decision_value(call, r->lua, results[0]);
            },
            &res);
    }
    return out;
}

SkillRuntimeDecision StandalonePartnersExtension::invoke_skill_tick(const CustomSkillSpec& sk,
                                                                    float dt,
                                                                    const ArkSkillTickState& st) const {
    SkillRuntimeDecision out{};
    if (sk.c_on_tick) {
        ArkSkillDecision cdec{};
        sk.c_on_tick(dt, &st, &cdec, sk.c_user_data);
        out.hp_delta = cdec.hp_delta;
        out.fail_now = cdec.fail_now != 0;
        out.trigger_cutin = cdec.trigger_cutin != 0;
        if (cdec.cutin_caption) out.cutin_caption = cdec.cutin_caption;
        return out;
    }
    if (sk.lua_on_tick != ARK_INVALID_LUA_CALLBACK_REF && sdk_.bound() && sdk_.lua() &&
        sdk_.lua()->lua_invoke_callback_ex) {
        struct Setup {
            const ArkHostLuaBridgeAPI* lua;
            float dt;
            const ArkSkillTickState* st;
        } setup{sdk_.lua(), dt, &st};
        struct Result {
            const ArkHostLuaBridgeAPI* lua;
            SkillRuntimeDecision* dec;
        } res{sdk_.lua(), &out};
        (void)sdk_.lua()->lua_invoke_callback_ex(
            sdk_.ctx(), sk.lua_on_tick,
            [](ArkLuaCallContext* call, void* ud) {
                auto* s = static_cast<Setup*>(ud);
                const ArkValue dtv = ark::sdk::val::number(s->dt);
                (void)s->lua->lua_push_result(call, &dtv);
                push_skill_tick_state_arg(call, s->lua, *s->st);
            },
            &setup,
            [](ArkLuaCallContext* call, const ArkValue* results, size_t count, void* ud) {
                auto* r = static_cast<Result*>(ud);
                if (results && count > 0) *r->dec = parse_skill_decision_value(call, r->lua, results[0]);
            },
            &res);
    }
    return out;
}

StandalonePartnersExtension::PendingDecisionEffects StandalonePartnersExtension::apply_decision_locked(
    const SkillRuntimeDecision& dec, const CustomPartnerSpec* partner) {
    PendingDecisionEffects out{};
    if (std::abs(dec.hp_delta) > 1e-5f) {
        live_hp_ = std::clamp(live_hp_ + dec.hp_delta, 0.0f, live_max_hp_);
        out.apply_hp = true;
        out.target_hp = live_hp_;
    }
    if (dec.fail_now && !skill_failed_) {
        skill_failed_ = true;
        live_hp_ = 0.0f;
        out.apply_hp = true;
        out.target_hp = 0.0f;
        out.trigger_fail = true;
    }
    if (dec.trigger_cutin) {
        out.trigger_cutin = true;
        out.cutin_image = !dec.cutin_image.empty()
                              ? dec.cutin_image
                              : (partner ? partner->cutin_image_path : std::string{});
        out.cutin_caption = dec.cutin_caption;
        out.cutin_sfx = !dec.cutin_sfx.empty()
                            ? dec.cutin_sfx
                            : (partner ? partner->cutin_sfx_path : std::string{});
    }
    return out;
}

void StandalonePartnersExtension::execute_decision_effects(const PendingDecisionEffects& fx) {
    if (fx.apply_hp && gameplay_ && gameplay_->set_hp) {
        const bool ok = gameplay_->set_hp(fx.target_hp);
        if (!ok) {
            sdk_.log(ARK_LOG_WARN, "PartnerSkill",
                     "gameplay_->set_hp(" + std::to_string(fx.target_hp) + ") rejected");
        }
    }
    if (fx.trigger_fail && gameplay_ && gameplay_->end_game) (void)gameplay_->end_game(true);
    if (fx.trigger_cutin) (void)trigger_cutin(fx.cutin_image, fx.cutin_caption, fx.cutin_sfx, 1.35f);
}

void StandalonePartnersExtension::on_note_judged(const ArkGameplayNoteJudgedEvent& ev) {
    if (!in_gameplay_.load(std::memory_order_acquire)) return;
    if (sandbox_mode_.load(std::memory_order_acquire) != ARK_SANDBOX_OFFLINE) return;

    ArkGameplaySnapshot live_st{};
    const bool have_live = gameplay_ && gameplay_->get_gameplay_snapshot &&
                           gameplay_->get_gameplay_snapshot(&live_st) && live_st.active;
    const double tel_elapsed_ms = (gameplay_ && gameplay_->get_telemetry_elapsed_ms)
        ? gameplay_->get_telemetry_elapsed_ms()
        : 0.0;

    std::vector<BoundSkillEntry> bound_skills;
    std::optional<CustomPartnerSpec> partner;
    std::string pid;
    int32_t nid = -1;
    ArkSkillTickState st{};
    int32_t prev_milestone = 0;
    bool prev_hp_thresh_fired = false;
    {
        std::lock_guard lock(mutex_);
        bound_skills = resolve_active_bound_skills_locked();
        if (bound_skills.empty()) return;
        if (have_live) live_hp_ = live_st.hp;
        pid = selected_custom_partner_;
        if (!pid.empty()) {
            auto pit = custom_partners_.find(pid);
            if (pit != custom_partners_.end()) partner = pit->second;
        }
        st.time_ms = have_live ? live_st.time_ms : static_cast<int32_t>(tel_elapsed_ms);
        st.hp = live_hp_;
        st.max_hp = live_max_hp_;
        st.score = have_live ? live_st.score : ev.snapshot.score;
        st.combo = ev.snapshot.combo;
        st.max_pure = ev.snapshot.max_pure;
        st.pure = ev.snapshot.pure;
        st.far = ev.snapshot.far;
        st.lost = ev.snapshot.lost;
        st.last_judge_type = ev.note.judge_type;
        st.last_early_late = ev.note.early_late;
        st.elapsed_sec = elapsed_sec_;
        prev_milestone = last_combo_milestone_;
        prev_hp_thresh_fired = hp_threshold_fired_;
    }
    if (store_.is_open() && !pid.empty()) {
        if (auto rec = store_.get(pid)) nid = rec->native_id;
    }

    auto accumulate_dec = [](SkillRuntimeDecision& acc, const SkillRuntimeDecision& add) {
        acc.hp_delta += add.hp_delta;
        acc.fail_now = acc.fail_now || add.fail_now;
        if (add.trigger_cutin) {
            acc.trigger_cutin = true;
            if (!add.cutin_caption.empty()) acc.cutin_caption = add.cutin_caption;
            if (!add.cutin_image.empty()) acc.cutin_image = add.cutin_image;
            if (!add.cutin_sfx.empty()) acc.cutin_sfx = add.cutin_sfx;
        }
    };

    SkillRuntimeDecision dec{};
    bool fail_on_zero_any = false;
    int32_t new_milestone = prev_milestone;
    bool new_hp_thresh_fired = prev_hp_thresh_fired;

    for (const auto& entry : bound_skills) {
        const auto& sk = entry.skill;
        if (sk.fail_on_zero) fail_on_zero_any = true;
        switch (ev.note.judge_type) {
            case 0: dec.hp_delta += (sk.max_pure_hp_delta != 0.0f ? sk.max_pure_hp_delta : sk.pure_hp_delta); break;
            case 1: dec.hp_delta += sk.pure_hp_delta; break;
            case 2: dec.hp_delta += sk.far_hp_delta; break;
            case 3: dec.hp_delta += sk.lost_hp_delta; break;
            default: break;
        }
        if (sk.c_on_judge || sk.lua_on_judge != ARK_INVALID_LUA_CALLBACK_REF) {
            accumulate_dec(dec, invoke_skill_judge(sk, st));
        }
        if (sk.c_on_event) {
            accumulate_dec(dec, dispatch_skill_event_single(entry, ARK_PARTNER_EVENT_JUDGE, 0.0f, st,
                                                            pid, nid, "GameplayScene", "", false, false, false, false));
        }
        // Combo milestone trigger (respects config_json.combo_step override if present)
        int32_t combo_step = sk.combo_milestone_step;
        if (combo_step <= 0 && !entry.effective_config_json.empty()) {
            JsonValue cfg;
            if (json_parse(entry.effective_config_json, cfg) && cfg.is_object()) {
                if (const auto* cs = cfg.find("combo_step"); cs && cs->is_number()) {
                    combo_step = std::max(0, cs->as_i32(0));
                }
            }
        }
        if (combo_step > 0 && st.combo > 0 && (st.combo % combo_step) == 0 && st.combo > prev_milestone) {
            new_milestone = std::max(new_milestone, st.combo);
            accumulate_dec(dec, dispatch_skill_event_single(entry, ARK_PARTNER_EVENT_COMBO_MILESTONE, 0.0f, st,
                                                            pid, nid, "GameplayScene", "", false, false, false, false));
        }
        // HP threshold trigger (fires once per play when HP crosses >= hp_threshold)
        if (!prev_hp_thresh_fired && sk.hp_threshold > 0.0f && (st.hp + dec.hp_delta) >= sk.hp_threshold) {
            new_hp_thresh_fired = true;
            accumulate_dec(dec, dispatch_skill_event_single(entry, ARK_PARTNER_EVENT_HP_THRESHOLD, 0.0f, st,
                                                            pid, nid, "GameplayScene", "", false, false, false, false));
        }
    }

    PendingDecisionEffects fx{};
    {
        std::lock_guard lock(mutex_);
        last_combo_milestone_ = new_milestone;
        hp_threshold_fired_ = new_hp_thresh_fired;
        if (fail_on_zero_any && (live_hp_ + dec.hp_delta) <= 0.0f) dec.fail_now = true;
        fx = apply_decision_locked(dec, partner ? &*partner : nullptr);
    }
    execute_decision_effects(fx);
}

void StandalonePartnersExtension::on_frame_tick(float dt) {
    if (!std::isfinite(dt) || dt <= 0.0f) return;
    bool clear_cutin = false;
    {
        std::lock_guard lock(cutin_mutex_);
        if (cutin_remaining_sec_ > 0.0f) {
            cutin_remaining_sec_ -= dt;
            if (cutin_remaining_sec_ <= 0.0f) clear_cutin = true;
        }
    }
    if (clear_cutin) clear_cutin_nodes();

    interaction_.refresh_scene_if_needed(dt);
    refresh_selector(dt);

    if (!in_gameplay_.load(std::memory_order_acquire)) return;
    if (sandbox_mode_.load(std::memory_order_acquire) != ARK_SANDBOX_OFFLINE) return;

    ArkGameplaySnapshot g{};
    const bool have_live = gameplay_ && gameplay_->get_gameplay_snapshot &&
                           gameplay_->get_gameplay_snapshot(&g) && g.active;
    if (have_live && (g.paused || g.finished)) return;

    std::vector<BoundSkillEntry> bound_skills;
    std::optional<CustomPartnerSpec> partner;
    std::string pid;
    int32_t nid = -1;
    ArkSkillTickState st{};
    {
        std::lock_guard lock(mutex_);
        elapsed_sec_ += dt;
        bound_skills = resolve_active_bound_skills_locked();
        if (bound_skills.empty()) return;
        if (have_live) live_hp_ = g.hp;
        pid = selected_custom_partner_;
        if (!pid.empty()) {
            auto pit = custom_partners_.find(pid);
            if (pit != custom_partners_.end()) partner = pit->second;
        }
        st.hp = live_hp_;
        st.max_hp = live_max_hp_;
        st.elapsed_sec = elapsed_sec_;
        if (have_live) {
            st.time_ms = g.time_ms;
            st.score = g.score;
            st.combo = g.combo;
            st.max_pure = g.max_pure;
            st.pure = g.pure;
            st.far = g.far;
            st.lost = g.lost;
        }
    }
    if (store_.is_open() && !pid.empty()) {
        if (auto rec = store_.get(pid)) nid = rec->native_id;
    }

    SkillRuntimeDecision dec{};
    bool fail_on_zero_any = false;
    for (const auto& entry : bound_skills) {
        const auto& sk = entry.skill;
        if (sk.fail_on_zero) fail_on_zero_any = true;
        if (sk.drain_hp_per_sec > 0.0f) dec.hp_delta -= sk.drain_hp_per_sec * dt;
        if (sk.c_on_tick || sk.lua_on_tick != ARK_INVALID_LUA_CALLBACK_REF) {
            auto cdec = invoke_skill_tick(sk, dt, st);
            dec.hp_delta += cdec.hp_delta;
            dec.fail_now = dec.fail_now || cdec.fail_now;
            if (cdec.trigger_cutin) {
                dec.trigger_cutin = true;
                dec.cutin_caption = cdec.cutin_caption;
                dec.cutin_image = cdec.cutin_image;
                dec.cutin_sfx = cdec.cutin_sfx;
            }
        }
        if (sk.c_on_event) {
            auto edec = dispatch_skill_event_single(entry, ARK_PARTNER_EVENT_TICK, dt, st,
                                                    pid, nid, "GameplayScene", "", false, false, false, false);
            dec.hp_delta += edec.hp_delta;
            dec.fail_now = dec.fail_now || edec.fail_now;
            if (edec.trigger_cutin) {
                dec.trigger_cutin = true;
                if (!edec.cutin_caption.empty()) dec.cutin_caption = edec.cutin_caption;
            }
        }
    }
    if (std::abs(dec.hp_delta) > 1e-6f || dec.fail_now || dec.trigger_cutin) {
        PendingDecisionEffects fx{};
        {
            std::lock_guard lock(mutex_);
            if (fail_on_zero_any && (live_hp_ + dec.hp_delta) <= 0.0f) dec.fail_now = true;
            fx = apply_decision_locked(dec, partner ? &*partner : nullptr);
        }
        execute_decision_effects(fx);
    }
}

void StandalonePartnersExtension::clear_cutin_nodes() {
    std::vector<uint64_t> to_remove;
    {
        std::lock_guard lock(cutin_mutex_);
        to_remove.swap(cutin_nodes_);
        cutin_remaining_sec_ = 0.0f;
    }
    if (ui_tree_ && ui_tree_->remove_handle_node) {
        for (uint64_t h : to_remove) (void)ui_tree_->remove_handle_node(h);
    }
}

bool StandalonePartnersExtension::trigger_cutin(std::string_view image_path,
                                                std::string_view caption_utf8,
                                                std::string_view sfx_path,
                                                float duration_sec) {
    if (services_ && services_->audio_play_sfx_file && !sfx_path.empty()) {
        const std::string sfx(sfx_path);
        (void)services_->audio_play_sfx_file(sfx.c_str(), false, 1.0f);
    }
    if (!ui_tree_ || !gameplay_) return false;

    const uint64_t ui_layer = gameplay_->get_ui_layer_handle ? gameplay_->get_ui_layer_handle() : kInvalidNodeHandle;
    const uint64_t scene_h = gameplay_->get_scene_handle ? gameplay_->get_scene_handle() : kInvalidNodeHandle;
    const uint64_t parent = (ui_layer != kInvalidNodeHandle) ? ui_layer : scene_h;
    if (parent == kInvalidNodeHandle) return false;

    clear_cutin_nodes();
    ArkUiVisibleRect vis{0.0f, 0.0f, 1280.0f, 720.0f};
    if (ui_tree_->get_visible_rect) (void)ui_tree_->get_visible_rect(&vis);
    const float cx = vis.origin_x + vis.width * 0.5f;
    const float cy = vis.origin_y + vis.height * 0.52f;
    const float dur = std::clamp(std::isfinite(duration_sec) ? duration_sec : 1.35f, 0.35f, 6.0f);

    std::vector<uint64_t> created;
    if (ui_tree_->create_draw_node && ui_tree_->draw_solid_rect) {
        const uint64_t banner = ui_tree_->create_draw_node("__ark.partner_cutin", parent, 950);
        if (banner != kInvalidNodeHandle) {
            (void)ui_tree_->draw_solid_rect(banner, vis.origin_x, cy - 64.0f, vis.width, 128.0f, 15, 20, 41, 199);
            (void)ui_tree_->draw_solid_rect(banner, vis.origin_x, cy + 60.0f, vis.width, 4.0f, 115, 217, 255, 242);
            (void)ui_tree_->draw_solid_rect(banner, vis.origin_x, cy - 64.0f, vis.width, 4.0f, 115, 217, 255, 242);
            created.push_back(banner);
            if (ui_tree_->fx_fade) (void)ui_tree_->fx_fade(banner, 255, 0, dur, kEaseOutCubic);
        }
    }

    if (!image_path.empty() && ui_tree_->create_sprite_handle && ui_tree_->set_handle_position) {
        const std::string img(image_path);
        const uint64_t spr = ui_tree_->create_sprite_handle("__ark.partner_cutin", parent, img.c_str(), 951);
        if (spr != kInvalidNodeHandle) {
            (void)ui_tree_->set_handle_position(spr, cx - 240.0f, cy);
            created.push_back(spr);
            if (ui_tree_->fx_move) (void)ui_tree_->fx_move(spr, cx - 160.0f, cy, 0.32f, kEaseOutCubic);
        }
    }

    if (!caption_utf8.empty() && ui_tree_->create_label && ui_tree_->set_handle_position) {
        const std::string cap(caption_utf8);
        constexpr float kBaseScale = 1.0f;
        const uint64_t lbl = ui_tree_->create_label("__ark.partner_cutin", parent, cap.c_str(), kBaseScale, 952);
        if (lbl != kInvalidNodeHandle) {
            if (ui_tree_->set_handle_anchor) (void)ui_tree_->set_handle_anchor(lbl, 0.5f, 0.5f);
            const float max_w = std::max(240.0f, vis.width * 0.52f);
            if (ui_tree_->raw_node_of && ui_tree_->inspect_node && ui_tree_->set_handle_scale) {
                if (void* raw = ui_tree_->raw_node_of(lbl)) {
                    ArkUiNodeInfo info{};
                    if (ui_tree_->inspect_node(raw, &info) && info.width > 1.0f) {
                        const float rendered_w = info.width * kBaseScale;
                        if (rendered_w > max_w) {
                            const float s = kBaseScale * (max_w / rendered_w);
                            (void)ui_tree_->set_handle_scale(lbl, s, s);
                        }
                    }
                }
            }
            (void)ui_tree_->set_handle_position(lbl, cx + vis.width * 0.14f, cy);
            created.push_back(lbl);
            if (ui_tree_->fx_fade) (void)ui_tree_->fx_fade(lbl, 255, 0, dur, kEaseInCubic);
        }
    }

    {
        std::lock_guard lock(cutin_mutex_);
        cutin_nodes_ = std::move(created);
        cutin_remaining_sec_ = dur;
    }
    return true;
}

void StandalonePartnersExtension::unregister_mod(std::string_view mod_id) {
    if (mod_id.empty()) return;
    std::vector<CustomSkillSpec> removed_skills;
    bool display_affected = false;
    {
        std::lock_guard lock(mutex_);
        for (auto it = overrides_.begin(); it != overrides_.end();) {
            if (it->second.owner_mod_id == mod_id) {
                if (sdk_.bound() && sdk_.vfs() && sdk_.vfs()->unmount_scoped) {
                    std::string owner = "partner_ov.";
                    const std::string suffix = "." + std::to_string(it->first);
                    const size_t max_mod = (64u > owner.size() + suffix.size()) ? (64u - owner.size() - suffix.size()) : 0u;
                    for (size_t i = 0; i < it->second.owner_mod_id.size() && i < max_mod; ++i) {
                        const unsigned char c = static_cast<unsigned char>(it->second.owner_mod_id[i]);
                        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                                        (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.';
                        owner.push_back(ok ? static_cast<char>(c) : '_');
                    }
                    owner += suffix;
                    sdk_.vfs()->unmount_scoped(sdk_.ctx(), owner.c_str());
                }
                display_affected = true;
                it = overrides_.erase(it);
            } else {
                ++it;
            }
        }
        for (auto it = custom_partners_.begin(); it != custom_partners_.end();) {
            if (it->second.owner_mod_id == mod_id) {
                if (selected_custom_partner_ == it->first) {
                    selected_custom_partner_.clear();
                    display_affected = true;
                }
                it = custom_partners_.erase(it);
            } else {
                ++it;
            }
        }
        for (auto it = skills_.begin(); it != skills_.end();) {
            if (it->second.owner_mod_id == mod_id) {
                if (active_skill_id_ == it->first) active_skill_id_.clear();
                removed_skills.push_back(std::move(it->second));
                it = skills_.erase(it);
            } else {
                ++it;
            }
        }
    }
    if (!display_affected) {
        std::lock_guard lock(display_mutex_);
        if (patched_display_owner_mod_ == mod_id) display_affected = true;
    }
    if (display_affected) (void)restore_native_display();
    for (const auto& sk : removed_skills) release_skill_lua_callbacks(sk);
}

PartnerServiceStatus StandalonePartnersExtension::status() const {
    std::lock_guard lock(mutex_);
    PartnerServiceStatus st;
    st.background_char_hooked = catalog_.is_catalog_mounted();
    st.ability_vtable_hooked = ability_vtable_hooked_;
    st.hooked_ability_subclasses = hooked_ability_subclasses_;
    st.visual_overrides_count = static_cast<uint32_t>(overrides_.size());
    st.custom_partners_count = static_cast<uint32_t>(custom_partners_.size());
    st.custom_skills_count = static_cast<uint32_t>(skills_.size());
    st.selected_custom_partner = selected_custom_partner_;
    st.active_skill_id = active_skill_id_;
    return st;
}

// ============================================================================
// v1.2 Persistent Store, LivePartnerCatalog, Interaction, Consent & Archive
// ============================================================================

void StandalonePartnersExtension::sync_custom_partner_cache_entry(const StoredPartnerRecord& rec) {
    CustomPartnerSpec spec{};
    spec.owner_mod_id = rec.owner_mod_id;
    spec.id = rec.id;
    spec.name = rec.name;
    spec.title = rec.title;
    spec.flavor_quote = rec.flavor_quote;
    spec.standing_art_path = store_.resolve_asset_path(rec, rec.standing_art).string();
    spec.awakened_art_path = store_.resolve_asset_path(rec, rec.awakened_art).string();
    spec.icon_path = store_.resolve_asset_path(rec, rec.icon).string();
    spec.cutin_image_path = store_.resolve_asset_path(rec, rec.cutin_image).string();
    spec.cutin_sfx_path = store_.resolve_asset_path(rec, rec.cutin_sfx).string();
    spec.skill_description = !rec.skill_description.empty() ? rec.skill_description : rec.description;
    for (const auto& b : rec.skill_bindings) {
        if (b.enabled && !b.skill_id.empty()) {
            spec.skill_id = b.skill_id;
            break;
        }
    }
    spec.awakened = rec.awakened;
    spec.frag_stat = rec.frag_stat;
    spec.step_stat = rec.step_stat;
    spec.over_stat = rec.over_stat;

    std::lock_guard lock(mutex_);
    custom_partners_[spec.id] = std::move(spec);
}

void StandalonePartnersExtension::hydrate_custom_partners_from_store() {
    if (!store_.is_open()) return;
    for (const auto& rec : store_.list()) {
        sync_custom_partner_cache_entry(rec);
    }
    const std::string saved_sel = store_.selected_partner_id();
    if (!saved_sel.empty()) {
        std::lock_guard lock(mutex_);
        if (custom_partners_.find(saved_sel) != custom_partners_.end()) {
            selected_custom_partner_ = saved_sel;
        }
    }
}

bool StandalonePartnersExtension::create_partner_json(std::string_view partner_json,
                                                      std::string& out_id,
                                                      int32_t& out_native_id,
                                                      std::string* out_err) {
    StoredPartnerRecord rec{};
    if (!store_.create_from_json(partner_json, rec, out_err)) return false;
    out_id = rec.id;
    out_native_id = rec.native_id;
    sync_custom_partner_cache_entry(rec);
    (void)reload_native_catalog();
    return true;
}

bool StandalonePartnersExtension::update_partner_json(std::string_view partner_id,
                                                      std::string_view patch_json,
                                                      std::string* out_err) {
    StoredPartnerRecord rec{};
    if (!store_.update_from_json(partner_id, patch_json, rec, out_err)) return false;
    sync_custom_partner_cache_entry(rec);
    (void)reload_native_catalog();
    if (selected_custom_partner_id() == rec.id) {
        interaction_.refresh_live_partner_visuals(rec);
    }
    return true;
}

bool StandalonePartnersExtension::delete_partner(std::string_view partner_id, std::string* out_err) {
    if (!store_.delete_partner(partner_id, out_err)) return false;
    bool was_selected = false;
    {
        std::lock_guard lock(mutex_);
        custom_partners_.erase(std::string(partner_id));
        if (selected_custom_partner_ == partner_id) {
            selected_custom_partner_.clear();
            was_selected = true;
        }
    }
    if (was_selected) (void)select_custom_partner("");
    (void)reload_native_catalog();
    return true;
}

bool StandalonePartnersExtension::duplicate_partner(std::string_view source_id,
                                                    std::string_view new_name,
                                                    std::string& out_id,
                                                    int32_t& out_native_id,
                                                    std::string* out_err) {
    StoredPartnerRecord copy{};
    if (!store_.duplicate_partner(source_id, new_name, copy, out_err)) return false;
    out_id = copy.id;
    out_native_id = copy.native_id;
    sync_custom_partner_cache_entry(copy);
    (void)reload_native_catalog();
    return true;
}

bool StandalonePartnersExtension::get_partner_json(std::string_view partner_id, std::string& out_json) const {
    const auto rec = store_.get(partner_id);
    if (!rec) return false;
    out_json = json_serialize(PartnerStore::record_to_json(*rec));
    return true;
}

std::string StandalonePartnersExtension::list_partners_json() const {
    JsonValue arr = JsonValue::array();
    for (const auto& rec : store_.list()) {
        arr.arr_val.push_back(PartnerStore::record_to_json(rec));
    }
    return json_serialize(arr);
}

bool StandalonePartnersExtension::set_partner_asset(std::string_view partner_id,
                                                    std::string_view slot,
                                                    std::string_view src_file_path,
                                                    std::string& out_rel_path,
                                                    std::string* out_err) {
    if (!store_.set_asset_file(partner_id, slot, std::filesystem::path(src_file_path), out_rel_path, out_err)) {
        return false;
    }
    if (auto rec = store_.get(partner_id)) {
        sync_custom_partner_cache_entry(*rec);
        (void)reload_native_catalog();
        if (services_ && ARK_API_HAS_FIELD(services_, ArkRuntimeServicesAPI, lifecycle_purge_caches) &&
            services_->lifecycle_purge_caches) {
            (void)services_->lifecycle_purge_caches();
        }
        if (selected_custom_partner_id() == rec->id) {
            interaction_.refresh_live_partner_visuals(*rec, /*reload_textures=*/true);
        }
        return true;
    }
    (void)reload_native_catalog();
    if (services_ && ARK_API_HAS_FIELD(services_, ArkRuntimeServicesAPI, lifecycle_purge_caches) &&
        services_->lifecycle_purge_caches) {
        (void)services_->lifecycle_purge_caches();
    }
    return true;
}

bool StandalonePartnersExtension::set_partner_transform(std::string_view partner_id,
                                                        std::string_view scene_key,
                                                        const PartnerTransform& tf) {
    if (!store_.set_transform(partner_id, scene_key, tf)) return false;
    if (!interaction_.is_drag_calibrating()) {
        interaction_.clear_preview();
        if (auto rec = store_.get(partner_id); rec && selected_custom_partner_id() == rec->id) {
            interaction_.refresh_live_partner_visuals(*rec, /*reload_textures=*/false);
            return true;
        }
    }
    (void)interaction_.preview_transform(partner_id, scene_key, tf);
    return true;
}

PartnerTransform StandalonePartnersExtension::get_partner_transform(std::string_view partner_id,
                                                                    std::string_view scene_key) const {
    return store_.get_transform(partner_id, scene_key);
}

bool StandalonePartnersExtension::set_global_toggles(const PartnerGlobalToggles& toggles) {
    if (!store_.set_global_toggles(toggles)) return false;
    if (!toggles.voice_enabled) interaction_.stop_voice();
    (void)reload_native_catalog();
    if (const auto rec = store_.get(selected_custom_partner_id())) interaction_.refresh_live_partner_visuals(*rec);
    return true;
}

PartnerGlobalToggles StandalonePartnersExtension::get_global_toggles() const {
    return store_.global_toggles();
}

bool StandalonePartnersExtension::reload_native_catalog() {
    const auto sb = sandbox_mode_.load(std::memory_order_acquire);
    const auto net = sdk_.network_mode();
    const bool mounted = catalog_.rebuild_and_mount(sb, net);
    catalog_.update_isolation_guard(sb, net, selected_custom_partner_id());
    interaction_.sync_spine_bindings();
    return mounted;
}

bool StandalonePartnersExtension::trigger_interaction(std::string_view partner_id,
                                                      std::string_view zone_id,
                                                      std::string_view scene_name) {
    const std::string pid = !partner_id.empty() ? std::string(partner_id) : selected_custom_partner_id();
    return interaction_.trigger_interaction(pid, zone_id, scene_name);
}

bool StandalonePartnersExtension::play_partner_voice(std::string_view partner_id,
                                                     std::string_view voice_group) {
    const std::string pid = !partner_id.empty() ? std::string(partner_id) : selected_custom_partner_id();
    return interaction_.play_voice_group(pid, voice_group);
}

void StandalonePartnersExtension::stop_partner_voice() {
    interaction_.stop_voice();
}

bool StandalonePartnersExtension::begin_drag_calibration(std::string_view partner_id,
                                                         std::string_view scene_key) {
    return interaction_.begin_drag_calibration(partner_id, scene_key);
}

bool StandalonePartnersExtension::end_drag_calibration(bool commit) {
    return interaction_.end_drag_calibration(commit);
}

bool StandalonePartnersExtension::preview_partner_transform(std::string_view partner_id,
                                                            std::string_view scene_key,
                                                            const PartnerTransform& tf) {
    return interaction_.preview_transform(partner_id, scene_key, tf);
}

bool StandalonePartnersExtension::set_partner_skill_binding(std::string_view partner_id,
                                                            std::string_view mod_id,
                                                            std::string_view skill_id,
                                                            bool enabled,
                                                            std::optional<std::string_view> config_json,
                                                            std::string* out_err) {
    if (!store_.set_skill_binding(partner_id, mod_id, skill_id, enabled, config_json, out_err)) {
        return false;
    }
    if (auto rec = store_.get(partner_id)) {
        sync_custom_partner_cache_entry(*rec);
    }
    return true;
}

std::string StandalonePartnersExtension::get_skill_mod_status_json(std::string_view mod_id) const {
    return json_serialize(PartnerArchiveManager::build_mod_consent_json(services_, mod_id));
}

bool StandalonePartnersExtension::request_manager_consent(std::string_view mod_id) const {
    if (mod_id.empty() || !sdk_.bound() || !sdk_.host()) return false;
    JsonValue payload = JsonValue::object();
    payload.obj_val["mod_id"] = JsonValue::string(std::string(mod_id));
    payload.obj_val["source"] = JsonValue::string("ark.partners");
    const std::string json = json_serialize(payload);

    bool sent = false;
    if (sdk_.host()->publish_mod_event) {
        sent = sdk_.host()->publish_mod_event(sdk_.ctx(), "ark.mod_manager.open_mod_detail", json.c_str()) || sent;
    }
    if (dispatch_ && dispatch_->call) {
        const auto st = dispatch_->call(sdk_.ctx(), "ark.mod_manager.open_mod_detail", 0u,
                                        json.c_str(), json.size(), nullptr, nullptr);
        if (st == ARK_DISPATCH_OK) sent = true;
    }
    return sent;
}

bool StandalonePartnersExtension::export_partner_archive(std::string_view partner_id,
                                                         std::string_view dst_zip_path,
                                                         std::string& out_report_json,
                                                         std::string* out_err) {
    return archive_.export_archive(partner_id, dst_zip_path, out_report_json, out_err);
}

bool StandalonePartnersExtension::import_partner_archive(std::string_view src_zip_path,
                                                         std::string_view conflict_policy,
                                                         std::string& out_report_json,
                                                         std::string* out_err) {
    if (!archive_.import_archive(src_zip_path, conflict_policy, out_report_json, out_err)) {
        return false;
    }
    hydrate_custom_partners_from_store();
    (void)reload_native_catalog();
    return true;
}

} // namespace ark_partners_ext

ARK_SDK_PLUGIN_EXPORT uint32_t ark_mod_min_api_version(void) {
    return ARK_API_MAKE_VERSION(2u, 2u);
}

ARK_SDK_PLUGIN_EXPORT bool ark_mod_init(const ArkModContext* ctx,
                                        const ArkHostAPI* host,
                                        const ArkModMetadata** out_meta) {
    if (!ctx || !host || !out_meta ||
        !ARK_API_HAS_FIELD(host, ArkHostAPI, import_mod_api) ||
        !host->import_mod_api || !host->export_mod_api) {
        return false;
    }

    auto inst = std::make_unique<ark_partners_ext::StandalonePartnersExtension>();
    ark_partners_ext::g_ext.publish(inst.get());
    if (!inst->init(ctx, host)) {
        inst->detach_sources();
        ark_partners_ext::g_ext.close_and_wait();
        inst->shutdown();
        return false;
    }
    ark_partners_ext::g_owned_ext = std::move(inst);
    *out_meta = &ark_partners_ext::kMetadata;
    return true;
}

ARK_SDK_PLUGIN_EXPORT void ark_mod_shutdown(void) {
    auto inst = std::move(ark_partners_ext::g_owned_ext);
    if (inst) {
        inst->detach_sources();
    }
    ark_partners_ext::g_ext.close_and_wait();
    if (inst) {
        inst->shutdown();
    }
}
