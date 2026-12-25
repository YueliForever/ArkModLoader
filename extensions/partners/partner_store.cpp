#include "partner_store.hpp"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <sstream>
#include <unordered_set>

namespace ark_partners_ext {
namespace {

std::string to_lower_ascii(std::string_view s) {
    std::string out(s);
    for (char& c : out) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return out;
}

std::string sanitize_filename(std::string_view name) {
    std::string out;
    out.reserve(name.size());
    for (char c : name) {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-') {
            out.push_back(c);
        } else {
            out.push_back('_');
        }
    }
    while (!out.empty() && out.front() == '.') out.erase(out.begin());
    if (out.empty()) out = "asset.bin";
    return out;
}

} // namespace

std::string normalize_scene_key(std::string_view key) {
    if (key.empty() || key == "default") return "default";
    if (key == "MainMenuScene" || key == "main_menu") return "main_menu";
    if (key == "PartnerSelectDialog" || key == "partner_select") return "partner_select";
    if (key == "PartnerSelectExpandedViewLayer" || key == "partner_select_expanded") return "partner_select_expanded";
    if (key == "SongSelectScene" || key == "song_select") return "song_select";
    if (key == "NormalGameResultScene" || key == "WorldGameResultScene" ||
        key == "CourseGameResultScene" || key == "ParallelGameResultScene" ||
        key == "BeyondGameResultScene" || key == "BreachedGameResultScene" ||
        key == "LinkPlayGameResultScene" || key == "ParallelLinkPlayGameResultScene" ||
        key == "result") {
        return "result";
    }
    return std::string(key);
}

namespace {

bool is_allowed_image_ext(std::string_view ext) {
    return ext == ".png" || ext == ".jpg" || ext == ".jpeg" || ext == ".webp";
}

bool is_allowed_audio_ext(std::string_view ext) {
    return ext == ".ogg" || ext == ".wav" || ext == ".mp3";
}

void copy_file_atomic(const std::filesystem::path& src,
                      const std::filesystem::path& dst,
                      std::error_code& ec) {
    std::filesystem::create_directories(dst.parent_path(), ec);
    if (ec) return;
    std::filesystem::path tmp = dst;
    tmp += ".tmp";
    std::filesystem::copy_file(src, tmp, std::filesystem::copy_options::overwrite_existing, ec);
    if (ec) return;
    std::filesystem::path bak = dst;
    bak += ".bak";
    const bool existed = std::filesystem::exists(dst, ec);
    ec.clear();
    if (existed) {
        std::filesystem::remove(bak, ec);
        ec.clear();
        std::filesystem::rename(dst, bak, ec);
        if (ec) {
            std::error_code rm_ec;
            std::filesystem::remove(tmp, rm_ec);
            return;
        }
    }
    std::filesystem::rename(tmp, dst, ec);
    if (ec) {
        if (existed) {
            std::error_code restore_ec;
            std::filesystem::rename(bak, dst, restore_ec);
        }
        std::error_code rm_ec;
        std::filesystem::remove(tmp, rm_ec);
        return;
    }
    if (existed) {
        std::error_code rm_ec;
        std::filesystem::remove(bak, rm_ec);
    }
}

JsonValue transform_to_json(const PartnerTransform& tf) {
    JsonValue obj = JsonValue::object();
    obj.obj_val["x"] = JsonValue::number(tf.offset_x);
    obj.obj_val["y"] = JsonValue::number(tf.offset_y);
    obj.obj_val["scale"] = JsonValue::number(tf.scale);
    obj.obj_val["rotation"] = JsonValue::number(tf.rotation);
    return obj;
}

PartnerTransform transform_from_json(const JsonValue& j, PartnerTransform base = {}) {
    if (!j.is_object()) return base;
    if (const auto* v = j.find("x")) base.offset_x = v->as_float(base.offset_x);
    if (const auto* v = j.find("offset_x")) base.offset_x = v->as_float(base.offset_x);
    if (const auto* v = j.find("y")) base.offset_y = v->as_float(base.offset_y);
    if (const auto* v = j.find("offset_y")) base.offset_y = v->as_float(base.offset_y);
    if (const auto* v = j.find("scale")) {
        const float s = v->as_float(base.scale);
        if (std::isfinite(s) && s > 0.05f && s <= 10.0f) base.scale = s;
    }
    if (const auto* v = j.find("rotation")) base.rotation = v->as_float(base.rotation);
    return base;
}

} // namespace

bool PartnerStore::is_valid_partner_id(std::string_view id) noexcept {
    if (id.empty() || id.size() > 96) return false;
    if (id[0] == '.' || id[0] == '_' || id[0] == '-') return false;
    if (id.find("..") != std::string_view::npos) return false;
    for (char c : id) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                        (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-';
        if (!ok) return false;
    }
    return true;
}

bool PartnerStore::is_safe_relative_asset_path(std::string_view rel) noexcept {
    if (rel.empty() || rel.size() > 260) return false;
    if (rel[0] == '/' || rel[0] == '\\') return false;
    if (rel.size() >= 2 && rel[1] == ':') return false;
    if (rel.find("..") != std::string_view::npos) return false;
    if (rel.find('\0') != std::string_view::npos) return false;
    return true;
}

bool PartnerStore::is_forbidden_executable_ext(std::string_view path_or_name) noexcept {
    const std::string lower = to_lower_ascii(path_or_name);
    static constexpr std::string_view kBlocked[] = {
        ".lua", ".luac", ".so", ".dylib", ".dll", ".wasm", ".dex", ".odex", ".vdex", ".apk",
        ".jar", ".sh", ".exe", ".bat", ".cmd", ".ps1", ".vbs", ".js", ".mjs", ".py",
    };
    for (std::string_view ext : kBlocked) {
        if (lower.size() >= ext.size() &&
            lower.compare(lower.size() - ext.size(), ext.size(), ext) == 0) {
            return true;
        }
    }
    return false;
}

bool PartnerStore::atomic_write_file(const std::filesystem::path& target,
                                     std::string_view content,
                                     std::string* out_err) {
    std::error_code ec;
    std::filesystem::create_directories(target.parent_path(), ec);
    if (ec) {
        if (out_err) *out_err = "failed to create directory: " + ec.message();
        return false;
    }
    std::filesystem::path tmp = target;
    tmp += ".tmp";
    {
        std::ofstream ofs(tmp, std::ios::binary | std::ios::trunc);
        if (!ofs) {
            if (out_err) *out_err = "failed to open temp file for writing";
            return false;
        }
        ofs.write(content.data(), static_cast<std::streamsize>(content.size()));
        ofs.flush();
        if (!ofs.good()) {
            if (out_err) *out_err = "failed to write temp file";
            return false;
        }
    }
    std::filesystem::path bak = target;
    bak += ".bak";
    const bool existed = std::filesystem::exists(target, ec);
    ec.clear();
    if (existed) {
        std::filesystem::remove(bak, ec);
        ec.clear();
        std::filesystem::rename(target, bak, ec);
        if (ec) {
            std::error_code rm_ec;
            std::filesystem::remove(tmp, rm_ec);
            if (out_err) *out_err = "failed to stage backup file: " + ec.message();
            return false;
        }
    }
    std::filesystem::rename(tmp, target, ec);
    if (ec) {
        if (existed) {
            std::error_code restore_ec;
            std::filesystem::rename(bak, target, restore_ec);
        }
        std::error_code rm_ec;
        std::filesystem::remove(tmp, rm_ec);
        if (out_err) *out_err = "failed to commit atomic file: " + ec.message();
        return false;
    }
    if (existed) {
        std::error_code rm_ec;
        std::filesystem::remove(bak, rm_ec);
    }
    return true;
}

bool PartnerStore::read_text_file(const std::filesystem::path& path, std::string& out) {
    std::ifstream ifs(path, std::ios::binary);
    if (!ifs) return false;
    std::ostringstream oss;
    oss << ifs.rdbuf();
    if (ifs.bad()) return false;
    out = oss.str();
    return true;
}

JsonValue PartnerStore::record_to_json(const StoredPartnerRecord& rec) {
    JsonValue j = JsonValue::object();
    j.obj_val["schema_version"] = JsonValue::integer(rec.schema_version);
    j.obj_val["id"] = JsonValue::string(rec.id);
    j.obj_val["native_id"] = JsonValue::integer(rec.native_id);
    j.obj_val["owner_mod_id"] = JsonValue::string(rec.owner_mod_id);
    j.obj_val["name"] = JsonValue::string(rec.name);
    j.obj_val["title"] = JsonValue::string(rec.title);
    j.obj_val["description"] = JsonValue::string(rec.description);
    j.obj_val["flavor_quote"] = JsonValue::string(rec.flavor_quote);
    j.obj_val["skill_description"] = JsonValue::string(rec.skill_description);
    j.obj_val["awakened"] = JsonValue::boolean(rec.awakened);
    j.obj_val["char_type"] = JsonValue::integer(rec.char_type);
    j.obj_val["revision"] = JsonValue::integer(static_cast<int64_t>(rec.revision));

    JsonValue stats = JsonValue::object();
    stats.obj_val["frag"] = JsonValue::number(rec.frag_stat);
    stats.obj_val["step"] = JsonValue::number(rec.step_stat);
    stats.obj_val["over"] = JsonValue::number(rec.over_stat);
    j.obj_val["stats"] = std::move(stats);

    JsonValue assets = JsonValue::object();
    assets.obj_val["standing"] = JsonValue::string(rec.standing_art);
    assets.obj_val["awakened"] = JsonValue::string(rec.awakened_art);
    assets.obj_val["icon"] = JsonValue::string(rec.icon);
    assets.obj_val["cutin_image"] = JsonValue::string(rec.cutin_image);
    assets.obj_val["cutin_sfx"] = JsonValue::string(rec.cutin_sfx);
    JsonValue crop = JsonValue::object();
    crop.obj_val["source"] = JsonValue::string(rec.icon_crop.source);
    crop.obj_val["cx"] = JsonValue::number(rec.icon_crop.cx);
    crop.obj_val["cy"] = JsonValue::number(rec.icon_crop.cy);
    crop.obj_val["scale"] = JsonValue::number(rec.icon_crop.scale);
    assets.obj_val["icon_crop"] = std::move(crop);
    j.obj_val["assets"] = std::move(assets);

    JsonValue da = JsonValue::object();
    da.obj_val["enabled"] = JsonValue::boolean(rec.dynamic_art.enabled);
    da.obj_val["backend"] = JsonValue::string(rec.dynamic_art.backend);
    JsonValue sp = JsonValue::object();
    sp.obj_val["model"] = JsonValue::string(rec.dynamic_art.spine_model_rel);
    sp.obj_val["atlas"] = JsonValue::string(rec.dynamic_art.spine_atlas_rel);
    sp.obj_val["model_uncap"] = JsonValue::string(rec.dynamic_art.spine_model_uncap_rel);
    sp.obj_val["atlas_uncap"] = JsonValue::string(rec.dynamic_art.spine_atlas_uncap_rel);
    sp.obj_val["scale"] = JsonValue::number(rec.dynamic_art.spine_scale);
    sp.obj_val["skin"] = JsonValue::string(rec.dynamic_art.spine_skin);
    sp.obj_val["skin_uncap"] = JsonValue::string(rec.dynamic_art.spine_skin_uncap);
    sp.obj_val["two_color_tint"] = JsonValue::boolean(rec.dynamic_art.two_color_tint);
    sp.obj_val["lip_sync"] = JsonValue::boolean(rec.dynamic_art.lip_sync);
    JsonValue anims = JsonValue::object();
    anims.obj_val["idle"] = JsonValue::string(rec.dynamic_art.anim_idle);
    anims.obj_val["greeting"] = JsonValue::string(rec.dynamic_art.anim_greeting);
    anims.obj_val["select"] = JsonValue::string(rec.dynamic_art.anim_select);
    anims.obj_val["result_clear"] = JsonValue::string(rec.dynamic_art.anim_result_clear);
    anims.obj_val["result_fail"] = JsonValue::string(rec.dynamic_art.anim_result_fail);
    JsonValue tap_arr = JsonValue::array();
    for (const auto& t : rec.dynamic_art.anim_tap) tap_arr.arr_val.push_back(JsonValue::string(t));
    anims.obj_val["tap"] = std::move(tap_arr);
    sp.obj_val["animations"] = std::move(anims);
    da.obj_val["spine"] = std::move(sp);

    JsonValue inter = JsonValue::object();
    inter.obj_val["touch_enabled"] = JsonValue::boolean(rec.dynamic_art.touch_enabled);
    inter.obj_val["voice_enabled"] = JsonValue::boolean(rec.dynamic_art.voice_enabled);
    inter.obj_val["cooldown_ms"] = JsonValue::integer(rec.dynamic_art.cooldown_ms);
    inter.obj_val["song_select_voice_chance"] = JsonValue::number(rec.dynamic_art.song_select_voice_chance);
    inter.obj_val["song_select_voice_cooldown_ms"] = JsonValue::integer(rec.dynamic_art.song_select_voice_cooldown_ms);
    inter.obj_val["game_start_voice_enabled"] = JsonValue::boolean(rec.dynamic_art.game_start_voice_enabled);
    JsonValue zones = JsonValue::array();
    for (const auto& hz : rec.dynamic_art.hit_zones) {
        JsonValue z = JsonValue::object();
        z.obj_val["id"] = JsonValue::string(hz.id);
        z.obj_val["x"] = JsonValue::number(hz.x);
        z.obj_val["y"] = JsonValue::number(hz.y);
        z.obj_val["w"] = JsonValue::number(hz.w);
        z.obj_val["h"] = JsonValue::number(hz.h);
        z.obj_val["motion"] = JsonValue::string(hz.motion);
        z.obj_val["voice_group"] = JsonValue::string(hz.voice_group);
        z.obj_val["cooldown_ms"] = JsonValue::integer(hz.cooldown_ms);
        zones.arr_val.push_back(std::move(z));
    }
    inter.obj_val["hit_zones"] = std::move(zones);
    da.obj_val["interaction"] = std::move(inter);
    j.obj_val["dynamic_art"] = std::move(da);

    JsonValue voices = JsonValue::object();
    for (const auto& [group, clips] : rec.voices) {
        JsonValue arr = JsonValue::array();
        for (const auto& c : clips) arr.arr_val.push_back(JsonValue::string(c));
        voices.obj_val[group] = std::move(arr);
    }
    j.obj_val["voices"] = std::move(voices);

    JsonValue tfs = JsonValue::object();
    for (const auto& [scene_k, tf] : rec.transforms) {
        tfs.obj_val[scene_k] = transform_to_json(tf);
    }
    j.obj_val["transforms"] = std::move(tfs);

    JsonValue bindings = JsonValue::array();
    for (const auto& b : rec.skill_bindings) {
        JsonValue bo = JsonValue::object();
        bo.obj_val["mod_id"] = JsonValue::string(b.mod_id);
        bo.obj_val["skill_id"] = JsonValue::string(b.skill_id);
        bo.obj_val["enabled"] = JsonValue::boolean(b.enabled);
        JsonValue cfg_parsed;
        if (!b.config_json.empty() && json_parse(b.config_json, cfg_parsed) && cfg_parsed.is_object()) {
            bo.obj_val["config"] = std::move(cfg_parsed);
        } else {
            bo.obj_val["config"] = JsonValue::object();
        }
        bindings.arr_val.push_back(std::move(bo));
    }
    j.obj_val["skill_bindings"] = std::move(bindings);

    return j;
}

bool PartnerStore::record_from_json(const JsonValue& j,
                                    StoredPartnerRecord& out,
                                    bool allow_partial,
                                    std::string* out_err) {
    if (!j.is_object()) {
        if (out_err) *out_err = "partner JSON must be an object";
        return false;
    }
    if (const auto* v = j.find("schema_version"); v && v->is_number()) {
        const int32_t sv = v->as_i32(1);
        if (sv < 1 || sv > 2) {
            if (out_err) *out_err = "unsupported partner schema_version";
            return false;
        }
        out.schema_version = sv;
    }
    if (const auto* v = j.find("id"); v && v->is_string()) {
        out.id = v->str_val;
    }
    if (!allow_partial && !out.id.empty() && !is_valid_partner_id(out.id)) {
        if (out_err) *out_err = "invalid partner id";
        return false;
    }
    if (const auto* v = j.find("native_id"); v && v->is_number()) {
        const int32_t nid = v->as_i32(0);
        if (nid >= kPartnerNativeIdMin && nid <= kPartnerNativeIdMax) out.native_id = nid;
    }
    if (const auto* v = j.find("owner_mod_id"); v && v->is_string() && !v->str_val.empty()) {
        out.owner_mod_id = v->str_val;
    }
    if (const auto* v = j.find("name")) {
        if (v->is_string()) out.name = v->str_val;
        else if (v->is_object()) {
            if (const auto* d = v->find("default"); d && d->is_string()) out.name = d->str_val;
            else if (const auto* zh = v->find("zh-Hans"); zh && zh->is_string()) out.name = zh->str_val;
        }
    }
    if (const auto* v = j.find("title")) {
        if (v->is_string()) out.title = v->str_val;
        else if (v->is_object()) {
            if (const auto* d = v->find("default"); d && d->is_string()) out.title = d->str_val;
        }
    }
    if (const auto* v = j.find("description"); v && v->is_string()) out.description = v->str_val;
    if (const auto* v = j.find("flavor_quote"); v && v->is_string()) out.flavor_quote = v->str_val;
    if (const auto* v = j.find("skill_description"); v && v->is_string()) out.skill_description = v->str_val;
    if (const auto* v = j.find("awakened"); v && v->is_bool()) out.awakened = v->bool_val;
    if (const auto* v = j.find("char_type"); v && v->is_number()) {
        out.char_type = std::clamp(v->as_i32(0), 0, 3);
    }
    if (const auto* v = j.find("revision"); v && v->is_number()) {
        out.revision = static_cast<uint64_t>(std::max<int64_t>(1, v->as_i64(1)));
    }

    if (const auto* st = j.find("stats"); st && st->is_object()) {
        if (const auto* v = st->find("frag")) out.frag_stat = std::clamp(v->as_float(out.frag_stat), 0.0f, 9999.0f);
        if (const auto* v = st->find("step")) out.step_stat = std::clamp(v->as_float(out.step_stat), 0.0f, 9999.0f);
        if (const auto* v = st->find("over")) out.over_stat = std::clamp(v->as_float(out.over_stat), 0.0f, 9999.0f);
    }
    if (const auto* v = j.find("frag_stat")) out.frag_stat = std::clamp(v->as_float(out.frag_stat), 0.0f, 9999.0f);
    if (const auto* v = j.find("step_stat")) out.step_stat = std::clamp(v->as_float(out.step_stat), 0.0f, 9999.0f);
    if (const auto* v = j.find("over_stat")) out.over_stat = std::clamp(v->as_float(out.over_stat), 0.0f, 9999.0f);

    auto read_safe_asset = [&](const JsonValue& parent, const char* key, std::string& dst,
                               const char* label) -> bool {
        const auto* v = parent.find(key);
        if (!v || !v->is_string()) return true;
        if (!v->str_val.empty() &&
            (!is_safe_relative_asset_path(v->str_val) || is_forbidden_executable_ext(v->str_val))) {
            if (out_err) *out_err = std::string("unsafe or forbidden asset path for ") + label;
            return false;
        }
        dst = v->str_val;
        return true;
    };

    if (const auto* assets = j.find("assets"); assets && assets->is_object()) {
        if (!read_safe_asset(*assets, "standing", out.standing_art, "assets.standing")) return false;
        if (!read_safe_asset(*assets, "awakened", out.awakened_art, "assets.awakened")) return false;
        if (!read_safe_asset(*assets, "icon", out.icon, "assets.icon")) return false;
        if (!read_safe_asset(*assets, "cutin_image", out.cutin_image, "assets.cutin_image")) return false;
        if (!read_safe_asset(*assets, "cutin_sfx", out.cutin_sfx, "assets.cutin_sfx")) return false;
        if (const auto* c = assets->find("icon_crop"); c && c->is_object()) {
            if (!read_safe_asset(*c, "source", out.icon_crop.source, "assets.icon_crop.source")) return false;
            if (const auto* v = c->find("cx")) out.icon_crop.cx = v->as_float(out.icon_crop.cx);
            if (const auto* v = c->find("cy")) out.icon_crop.cy = v->as_float(out.icon_crop.cy);
            if (const auto* v = c->find("scale")) out.icon_crop.scale = std::clamp(v->as_float(out.icon_crop.scale), 0.1f, 20.0f);
        }
    }

    if (const auto* da = j.find("dynamic_art"); da && da->is_object()) {
        if (const auto* v = da->find("enabled"); v && v->is_bool()) out.dynamic_art.enabled = v->bool_val;
        if (const auto* v = da->find("backend"); v && v->is_string()) out.dynamic_art.backend = v->str_val;
        if (const auto* sp = da->find("spine"); sp && sp->is_object()) {
            if (!read_safe_asset(*sp, "model", out.dynamic_art.spine_model_rel, "dynamic_art.spine.model")) return false;
            if (!read_safe_asset(*sp, "atlas", out.dynamic_art.spine_atlas_rel, "dynamic_art.spine.atlas")) return false;
            if (!read_safe_asset(*sp, "model_uncap", out.dynamic_art.spine_model_uncap_rel, "dynamic_art.spine.model_uncap")) return false;
            if (!read_safe_asset(*sp, "atlas_uncap", out.dynamic_art.spine_atlas_uncap_rel, "dynamic_art.spine.atlas_uncap")) return false;
            if (const auto* v = sp->find("scale")) {
                const float sc = v->as_float(out.dynamic_art.spine_scale);
                if (std::isfinite(sc) && sc > 0.01f && sc <= 10.0f) out.dynamic_art.spine_scale = sc;
            }
            if (const auto* v = sp->find("skin"); v && v->is_string()) out.dynamic_art.spine_skin = v->str_val;
            if (const auto* v = sp->find("skin_uncap"); v && v->is_string()) out.dynamic_art.spine_skin_uncap = v->str_val;
            if (const auto* v = sp->find("two_color_tint"); v && v->is_bool()) out.dynamic_art.two_color_tint = v->bool_val;
            if (const auto* v = sp->find("lip_sync"); v && v->is_bool()) out.dynamic_art.lip_sync = v->bool_val;
            if (const auto* anims = sp->find("animations"); anims && anims->is_object()) {
                if (const auto* v = anims->find("idle"); v && v->is_string()) out.dynamic_art.anim_idle = v->str_val;
                if (const auto* v = anims->find("greeting"); v && v->is_string()) out.dynamic_art.anim_greeting = v->str_val;
                if (const auto* v = anims->find("select"); v && v->is_string()) out.dynamic_art.anim_select = v->str_val;
                if (const auto* v = anims->find("result_clear"); v && v->is_string()) out.dynamic_art.anim_result_clear = v->str_val;
                if (const auto* v = anims->find("result_fail"); v && v->is_string()) out.dynamic_art.anim_result_fail = v->str_val;
                if (const auto* tap = anims->find("tap")) {
                    out.dynamic_art.anim_tap.clear();
                    if (tap->is_string() && !tap->str_val.empty()) {
                        out.dynamic_art.anim_tap.push_back(tap->str_val);
                    } else if (tap->is_array()) {
                        for (const auto& elem : tap->arr_val) {
                            if (elem.is_string() && !elem.str_val.empty()) {
                                out.dynamic_art.anim_tap.push_back(elem.str_val);
                            }
                        }
                    }
                }
            }
        }
        if (const auto* inter = da->find("interaction"); inter && inter->is_object()) {
            if (const auto* v = inter->find("touch_enabled"); v && v->is_bool()) out.dynamic_art.touch_enabled = v->bool_val;
            if (const auto* v = inter->find("voice_enabled"); v && v->is_bool()) out.dynamic_art.voice_enabled = v->bool_val;
            if (const auto* v = inter->find("cooldown_ms"); v && v->is_number()) {
                out.dynamic_art.cooldown_ms = static_cast<uint32_t>(std::clamp<int64_t>(v->as_i64(1200), 0, 60000));
            } else if (const auto* vs = inter->find("cooldown_sec"); vs && vs->is_number()) {
                out.dynamic_art.cooldown_ms = static_cast<uint32_t>(std::clamp(vs->as_double(1.2) * 1000.0, 0.0, 60000.0));
            }
            if (const auto* v = inter->find("song_select_voice_chance"); v && v->is_number()) {
                out.dynamic_art.song_select_voice_chance = std::clamp(v->as_float(0.35f), 0.0f, 1.0f);
            }
            if (const auto* v = inter->find("song_select_voice_cooldown_ms"); v && v->is_number()) {
                out.dynamic_art.song_select_voice_cooldown_ms =
                    static_cast<uint32_t>(std::clamp<int64_t>(v->as_i64(2500), 0, 60000));
            }
            if (const auto* v = inter->find("game_start_voice_enabled"); v && v->is_bool()) {
                out.dynamic_art.game_start_voice_enabled = v->bool_val;
            }
            if (const auto* zones = inter->find("hit_zones"); zones && zones->is_array()) {
                out.dynamic_art.hit_zones.clear();
                for (const auto& z : zones->arr_val) {
                    if (!z.is_object()) continue;
                    PartnerHitZone hz{};
                    if (const auto* v = z.find("id"); v && v->is_string()) hz.id = v->str_val;
                    if (const auto* v = z.find("x")) hz.x = v->as_float(hz.x);
                    if (const auto* v = z.find("y")) hz.y = v->as_float(hz.y);
                    const float raw_w = z.find("w") ? z.find("w")->as_float(hz.w) : hz.w;
                    const float raw_h = z.find("h") ? z.find("h")->as_float(hz.h) : hz.h;
                    const bool normalized_coords =
                        std::isfinite(hz.x) && std::isfinite(hz.y) &&
                        std::isfinite(raw_w) && std::isfinite(raw_h) &&
                        hz.x >= -0.05f && hz.x <= 1.05f &&
                        hz.y >= -0.05f && hz.y <= 1.05f &&
                        raw_w > 0.0f && raw_w <= 1.5f &&
                        raw_h > 0.0f && raw_h <= 1.5f;
                    if (normalized_coords) {
                        hz.x = std::clamp(hz.x, 0.0f, 0.96f);
                        hz.y = std::clamp(hz.y, 0.0f, 0.96f);
                        hz.w = std::clamp(raw_w, 0.04f, 1.0f);
                        hz.h = std::clamp(raw_h, 0.04f, 1.0f);
                    } else {
                        hz.w = std::clamp(raw_w, 16.0f, 1280.0f);
                        hz.h = std::clamp(raw_h, 16.0f, 1280.0f);
                    }
                    if (const auto* v = z.find("motion"); v && v->is_string()) hz.motion = v->str_val;
                    if (const auto* v = z.find("voice_group"); v && v->is_string()) hz.voice_group = v->str_val;
                    if (const auto* v = z.find("cooldown_ms"); v && v->is_number()) {
                        hz.cooldown_ms = static_cast<uint32_t>(std::clamp<int64_t>(v->as_i64(out.dynamic_art.cooldown_ms), 0, 60000));
                    } else {
                        hz.cooldown_ms = out.dynamic_art.cooldown_ms;
                    }
                    if (!hz.id.empty()) out.dynamic_art.hit_zones.push_back(std::move(hz));
                }
            }
        }
    }

    if (const auto* voices = j.find("voices"); voices && voices->is_object()) {
        if (!allow_partial) out.voices.clear();
        for (const auto& [group, arr] : voices->obj_val) {
            if (!arr.is_array()) continue;
            std::vector<std::string> clips;
            for (const auto& elem : arr.arr_val) {
                if (elem.is_string() && !elem.str_val.empty()) {
                    if (!is_safe_relative_asset_path(elem.str_val) || is_forbidden_executable_ext(elem.str_val)) {
                        if (out_err) *out_err = "unsafe or forbidden voice asset path in group: " + group;
                        return false;
                    }
                    clips.push_back(elem.str_val);
                }
            }
            out.voices[group] = std::move(clips);
        }
    }

    if (const auto* tfs = j.find("transforms"); tfs && tfs->is_object()) {
        for (const auto& [k, tv] : tfs->obj_val) {
            const std::string nk = normalize_scene_key(k);
            PartnerTransform base{};
            if (auto it = out.transforms.find(nk); it != out.transforms.end()) base = it->second;
            out.transforms[nk] = transform_from_json(tv, base);
        }
    }

    if (const auto* binds = j.find("skill_bindings"); binds && binds->is_array()) {
        out.skill_bindings.clear();
        for (const auto& bv : binds->arr_val) {
            if (!bv.is_object()) continue;
            PartnerSkillBinding b{};
            if (const auto* v = bv.find("mod_id"); v && v->is_string()) b.mod_id = v->str_val;
            if (const auto* v = bv.find("skill_id"); v && v->is_string()) b.skill_id = v->str_val;
            if (const auto* v = bv.find("enabled"); v && v->is_bool()) b.enabled = v->bool_val;
            if (const auto* v = bv.find("config")) {
                if (v->is_object()) b.config_json = json_serialize(*v);
                else if (v->is_string() && !v->str_val.empty()) b.config_json = v->str_val;
            } else if (const auto* v2 = bv.find("config_json"); v2 && v2->is_string() && !v2->str_val.empty()) {
                b.config_json = v2->str_val;
            }
            if (!b.skill_id.empty()) out.skill_bindings.push_back(std::move(b));
        }
    }

    return true;
}

bool PartnerStore::open(const std::filesystem::path& root_dir, std::string* out_err) {
    if (root_dir.empty()) {
        if (out_err) *out_err = "empty store root_dir";
        return false;
    }
    std::lock_guard lock(mutex_);
    std::error_code ec;
    std::filesystem::create_directories(root_dir, ec);
    if (ec) {
        if (out_err) *out_err = "failed to create store dir: " + ec.message();
        return false;
    }
    root_dir_ = root_dir;
    records_.clear();
    native_to_custom_.clear();
    next_native_id_ = kPartnerNativeIdMin;
    selected_partner_id_.clear();
    toggles_ = PartnerGlobalToggles{};

    if (!load_index_locked(out_err)) {
        return false;
    }
    open_ = true;
    return true;
}

void PartnerStore::close() {
    std::lock_guard lock(mutex_);
    open_ = false;
    records_.clear();
    native_to_custom_.clear();
    selected_partner_id_.clear();
}

bool PartnerStore::is_open() const noexcept {
    std::lock_guard lock(mutex_);
    return open_;
}

std::filesystem::path PartnerStore::root_dir() const {
    std::lock_guard lock(mutex_);
    return root_dir_;
}

std::filesystem::path PartnerStore::partner_dir(std::string_view partner_id) const {
    std::lock_guard lock(mutex_);
    if (!is_valid_partner_id(partner_id)) return {};
    return root_dir_ / std::string(partner_id);
}

std::filesystem::path PartnerStore::resolve_asset_path(const StoredPartnerRecord& rec,
                                                       std::string_view rel_or_abs) const {
    if (rel_or_abs.empty()) return {};
    if (!is_safe_relative_asset_path(rel_or_abs)) return {};
    std::filesystem::path p(rel_or_abs);
    if (p.is_absolute()) return {};
    std::lock_guard lock(mutex_);
    if (root_dir_.empty() || !is_valid_partner_id(rec.id)) return {};
    const auto base = (root_dir_ / rec.id).lexically_normal();
    const auto full = (base / p).lexically_normal();
    const auto rel = full.lexically_relative(base);
    if (rel.empty()) return {};
    for (const auto& part : rel) {
        if (part == "..") return {};
    }
    return full;
}

bool PartnerStore::load_index_locked(std::string* out_err) {
    const auto idx_path = root_dir_ / "index.json";
    const auto bak_path = root_dir_ / "index.json.bak";
    std::string raw;
    if (!read_text_file(idx_path, raw)) {
        // Recover from .bak if a crash occurred mid-rename.
        if (!read_text_file(bak_path, raw)) {
            return save_index_locked(out_err);
        }
    }

    JsonValue idx;
    std::string perr;
    if (!json_parse(raw, idx, &perr) || !idx.is_object()) {
        // Attempt .bak rollback if primary index is corrupted.
        std::string bak_raw;
        if (read_text_file(bak_path, bak_raw) && json_parse(bak_raw, idx, &perr) && idx.is_object()) {
            // recovered from backup
        } else {
            if (out_err) *out_err = "corrupted partner index.json: " + perr;
            return false;
        }
    }

    bool migrated_any = false;
    if (const auto* v = idx.find("next_native_id"); v && v->is_number()) {
        const int32_t raw_next = v->as_i32(kPartnerNativeIdMin);
        if (raw_next < kPartnerNativeIdMin || raw_next > kPartnerNativeIdMax + 1) {
            next_native_id_ = kPartnerNativeIdMin;
            migrated_any = true;
        } else {
            next_native_id_ = raw_next;
        }
    }
    if (const auto* v = idx.find("selected_partner_id"); v && v->is_string()) {
        selected_partner_id_ = v->str_val;
    }
    if (const auto* t = idx.find("toggles"); t && t->is_object()) {
        if (const auto* v = t->find("spine_enabled"); v && v->is_bool()) toggles_.spine_enabled = v->bool_val;
        if (const auto* v = t->find("interaction_enabled"); v && v->is_bool()) toggles_.interaction_enabled = v->bool_val;
        if (const auto* v = t->find("voice_enabled"); v && v->is_bool()) toggles_.voice_enabled = v->bool_val;
        if (const auto* v = t->find("lip_sync_enabled"); v && v->is_bool()) toggles_.lip_sync_enabled = v->bool_val;
        if (const auto* v = t->find("native_catalog_enabled"); v && v->is_bool()) toggles_.native_catalog_enabled = v->bool_val;
    }

    if (const auto* arr = idx.find("partners"); arr && arr->is_array()) {
        for (const auto& entry : arr->arr_val) {
            if (!entry.is_object()) continue;
            const auto* id_v = entry.find("id");
            if (!id_v || !id_v->is_string() || !is_valid_partner_id(id_v->str_val)) continue;
            const int32_t mapped_nid = entry.find("native_id") ? entry.find("native_id")->as_i32(0) : 0;

            const auto rec_path = root_dir_ / id_v->str_val / "partner.json";
            std::string rec_raw;
            if (!read_text_file(rec_path, rec_raw)) {
                auto rec_bak = rec_path;
                rec_bak += ".bak";
                if (!read_text_file(rec_bak, rec_raw)) continue;
            }
            JsonValue rj;
            if (!json_parse(rec_raw, rj) || !rj.is_object()) continue;
            StoredPartnerRecord rec{};
            if (!record_from_json(rj, rec, false)) continue;
            rec.id = id_v->str_val;
            const int32_t prev_nid = mapped_nid != 0 ? mapped_nid : rec.native_id;
            rec.native_id = allocate_native_id_locked(prev_nid);
            if (rec.native_id == 0) continue;
            if (rec.native_id != prev_nid) {
                migrated_any = true;
                (void)save_record_locked(rec, nullptr);
            }
            native_to_custom_[rec.native_id] = rec.id;
            records_[rec.id] = std::move(rec);
        }
    }

    if (!selected_partner_id_.empty() && records_.find(selected_partner_id_) == records_.end()) {
        selected_partner_id_.clear();
    }
    if (migrated_any) {
        (void)save_index_locked(nullptr);
    }
    return true;
}

bool PartnerStore::save_index_locked(std::string* out_err) const {
    JsonValue idx = JsonValue::object();
    idx.obj_val["schema_version"] = JsonValue::integer(1);
    idx.obj_val["next_native_id"] = JsonValue::integer(next_native_id_);
    idx.obj_val["selected_partner_id"] = JsonValue::string(selected_partner_id_);

    JsonValue t = JsonValue::object();
    t.obj_val["spine_enabled"] = JsonValue::boolean(toggles_.spine_enabled);
    t.obj_val["interaction_enabled"] = JsonValue::boolean(toggles_.interaction_enabled);
    t.obj_val["voice_enabled"] = JsonValue::boolean(toggles_.voice_enabled);
    t.obj_val["lip_sync_enabled"] = JsonValue::boolean(toggles_.lip_sync_enabled);
    t.obj_val["native_catalog_enabled"] = JsonValue::boolean(toggles_.native_catalog_enabled);
    idx.obj_val["toggles"] = std::move(t);

    std::vector<const StoredPartnerRecord*> sorted;
    sorted.reserve(records_.size());
    for (const auto& [_, rec] : records_) sorted.push_back(&rec);
    std::sort(sorted.begin(), sorted.end(), [](const StoredPartnerRecord* a, const StoredPartnerRecord* b) {
        return a->native_id < b->native_id;
    });

    JsonValue arr = JsonValue::array();
    for (const auto* rec : sorted) {
        JsonValue e = JsonValue::object();
        e.obj_val["id"] = JsonValue::string(rec->id);
        e.obj_val["native_id"] = JsonValue::integer(rec->native_id);
        e.obj_val["revision"] = JsonValue::integer(static_cast<int64_t>(rec->revision));
        arr.arr_val.push_back(std::move(e));
    }
    idx.obj_val["partners"] = std::move(arr);
    return atomic_write_file(root_dir_ / "index.json", json_serialize(idx), out_err);
}

bool PartnerStore::save_record_locked(const StoredPartnerRecord& rec, std::string* out_err) const {
    const auto p = root_dir_ / rec.id / "partner.json";
    return atomic_write_file(p, json_serialize(record_to_json(rec)), out_err);
}

int32_t PartnerStore::allocate_native_id_locked(int32_t preferred_id) {
    if (preferred_id >= kPartnerNativeIdMin && preferred_id <= kPartnerNativeIdMax &&
        native_to_custom_.find(preferred_id) == native_to_custom_.end()) {
        if (preferred_id >= next_native_id_) next_native_id_ = preferred_id + 1;
        return preferred_id;
    }
    for (int32_t cand = std::max(next_native_id_, kPartnerNativeIdMin); cand <= kPartnerNativeIdMax; ++cand) {
        if (native_to_custom_.find(cand) == native_to_custom_.end()) {
            next_native_id_ = cand + 1;
            return cand;
        }
    }
    for (int32_t cand = kPartnerNativeIdMin; cand < std::min(next_native_id_, kPartnerNativeIdMax + 1); ++cand) {
        if (native_to_custom_.find(cand) == native_to_custom_.end()) {
            return cand;
        }
    }
    return 0;
}

std::string PartnerStore::generate_unique_id_locked(std::string_view base_hint) const {
    std::string slug;
    for (char c : base_hint) {
        if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-') slug.push_back(c);
        else if (c >= 'A' && c <= 'Z') slug.push_back(static_cast<char>(c - 'A' + 'a'));
        else if (c == ' ' || c == '.') slug.push_back('_');
    }
    while (!slug.empty() && (slug.front() == '_' || slug.front() == '-')) slug.erase(slug.begin());
    if (slug.empty()) slug = "partner";
    if (slug.size() > 48) slug.resize(48);

    std::string candidate = "custom." + slug;
    if (records_.find(candidate) == records_.end() && is_valid_partner_id(candidate)) {
        return candidate;
    }
    for (uint32_t n = 2; n < 100000; ++n) {
        candidate = "custom." + slug + "_" + std::to_string(n);
        if (records_.find(candidate) == records_.end() && is_valid_partner_id(candidate)) {
            return candidate;
        }
    }
    return "custom.partner_" + std::to_string(next_native_id_);
}

bool PartnerStore::create_from_json(std::string_view partner_json,
                                    StoredPartnerRecord& out_record,
                                    std::string* out_err) {
    JsonValue j;
    std::string perr;
    if (!json_parse(partner_json, j, &perr)) {
        if (out_err) *out_err = "invalid JSON: " + perr;
        return false;
    }
    StoredPartnerRecord rec{};
    if (!record_from_json(j, rec, false, out_err)) return false;

    std::lock_guard lock(mutex_);
    if (!open_) {
        if (out_err) *out_err = "partner store not open";
        return false;
    }
    if (rec.id.empty()) {
        rec.id = generate_unique_id_locked(rec.name.empty() ? "partner" : rec.name);
    } else if (!is_valid_partner_id(rec.id)) {
        if (out_err) *out_err = "invalid partner id";
        return false;
    } else if (records_.find(rec.id) != records_.end()) {
        if (out_err) *out_err = "partner id already exists: " + rec.id;
        return false;
    }
    if (rec.name.empty()) rec.name = rec.id;

    rec.native_id = allocate_native_id_locked(rec.native_id);
    if (rec.native_id == 0) {
        if (out_err) *out_err = "native partner ID space exhausted (10000..19999)";
        return false;
    }
    rec.revision = 1;
    if (rec.transforms.find("default") == rec.transforms.end()) {
        rec.transforms["default"] = PartnerTransform{};
    }

    if (!save_record_locked(rec, out_err)) return false;
    native_to_custom_[rec.native_id] = rec.id;
    records_[rec.id] = rec;
    if (!save_index_locked(out_err)) {
        native_to_custom_.erase(rec.native_id);
        records_.erase(rec.id);
        return false;
    }
    out_record = std::move(rec);
    return true;
}

bool PartnerStore::update_from_json(std::string_view partner_id,
                                    std::string_view patch_json,
                                    StoredPartnerRecord& out_record,
                                    std::string* out_err) {
    JsonValue j;
    std::string perr;
    if (!json_parse(patch_json, j, &perr)) {
        if (out_err) *out_err = "invalid patch JSON: " + perr;
        return false;
    }

    std::lock_guard lock(mutex_);
    if (!open_) {
        if (out_err) *out_err = "partner store not open";
        return false;
    }
    auto it = records_.find(std::string(partner_id));
    if (it == records_.end()) {
        if (out_err) *out_err = "partner not found";
        return false;
    }
    StoredPartnerRecord updated = it->second;
    const std::string fixed_id = updated.id;
    const int32_t fixed_nid = updated.native_id;
    if (!record_from_json(j, updated, true, out_err)) return false;
    updated.id = fixed_id;
    updated.native_id = fixed_nid;
    updated.revision = it->second.revision + 1;

    if (!save_record_locked(updated, out_err)) return false;
    it->second = updated;
    if (!save_index_locked(out_err)) return false;
    out_record = std::move(updated);
    return true;
}

bool PartnerStore::upsert_record(StoredPartnerRecord record,
                                 StoredPartnerRecord* out_saved,
                                 std::string* out_err) {
    std::lock_guard lock(mutex_);
    if (!open_) {
        if (out_err) *out_err = "partner store not open";
        return false;
    }
    if (record.id.empty()) {
        record.id = generate_unique_id_locked(record.name.empty() ? "partner" : record.name);
    }
    if (!is_valid_partner_id(record.id)) {
        if (out_err) *out_err = "invalid partner id";
        return false;
    }
    auto it = records_.find(record.id);
    if (it != records_.end()) {
        record.native_id = it->second.native_id;
        record.revision = it->second.revision + 1;
    } else {
        record.native_id = allocate_native_id_locked(record.native_id);
        if (record.native_id == 0) {
            if (out_err) *out_err = "native partner ID space exhausted";
            return false;
        }
        record.revision = 1;
    }
    if (!save_record_locked(record, out_err)) return false;
    native_to_custom_[record.native_id] = record.id;
    records_[record.id] = record;
    if (!save_index_locked(out_err)) return false;
    if (out_saved) *out_saved = std::move(record);
    return true;
}

bool PartnerStore::delete_partner(std::string_view partner_id, std::string* out_err) {
    std::lock_guard lock(mutex_);
    if (!open_) {
        if (out_err) *out_err = "partner store not open";
        return false;
    }
    auto it = records_.find(std::string(partner_id));
    if (it == records_.end()) {
        if (out_err) *out_err = "partner not found";
        return false;
    }
    const int32_t nid = it->second.native_id;
    const std::string id_copy = it->first;
    records_.erase(it);
    native_to_custom_.erase(nid);
    if (selected_partner_id_ == id_copy) selected_partner_id_.clear();

    if (!save_index_locked(out_err)) return false;
    std::error_code ec;
    std::filesystem::remove_all(root_dir_ / id_copy, ec);
    return true;
}

bool PartnerStore::duplicate_partner(std::string_view source_id,
                                     std::string_view new_name_or_empty,
                                     StoredPartnerRecord& out_copy,
                                     std::string* out_err) {
    std::lock_guard lock(mutex_);
    if (!open_) {
        if (out_err) *out_err = "partner store not open";
        return false;
    }
    auto it = records_.find(std::string(source_id));
    if (it == records_.end()) {
        if (out_err) *out_err = "source partner not found";
        return false;
    }
    StoredPartnerRecord copy = it->second;
    const std::string new_name = !new_name_or_empty.empty()
                                     ? std::string(new_name_or_empty)
                                     : (copy.name + " Copy");
    copy.name = new_name;
    copy.id = generate_unique_id_locked(new_name);
    copy.native_id = allocate_native_id_locked(0);
    if (copy.native_id == 0) {
        if (out_err) *out_err = "native partner ID space exhausted";
        return false;
    }
    copy.revision = 1;

    const auto src_dir = root_dir_ / it->first;
    const auto dst_dir = root_dir_ / copy.id;
    std::error_code ec;
    std::filesystem::create_directories(dst_dir, ec);
    if (!ec && std::filesystem::exists(src_dir, ec)) {
        for (const auto& entry : std::filesystem::recursive_directory_iterator(src_dir, ec)) {
            if (ec) break;
            const auto rel = std::filesystem::relative(entry.path(), src_dir, ec);
            if (ec || rel == "partner.json" || rel == "partner.json.bak" || rel == "partner.json.tmp") continue;
            if (entry.is_directory()) {
                std::filesystem::create_directories(dst_dir / rel, ec);
            } else if (entry.is_regular_file()) {
                copy_file_atomic(entry.path(), dst_dir / rel, ec);
            }
        }
    }
    if (ec) {
        std::error_code rm_ec;
        std::filesystem::remove_all(dst_dir, rm_ec);
        if (out_err) *out_err = "failed to copy partner assets: " + ec.message();
        return false;
    }
    if (!save_record_locked(copy, out_err)) return false;
    native_to_custom_[copy.native_id] = copy.id;
    records_[copy.id] = copy;
    if (!save_index_locked(out_err)) return false;
    out_copy = std::move(copy);
    return true;
}

bool PartnerStore::set_asset_file(std::string_view partner_id,
                                  std::string_view slot,
                                  const std::filesystem::path& src_host_file,
                                  std::string& out_rel_path,
                                  std::string* out_err) {
    if (slot.empty() || src_host_file.empty()) {
        if (out_err) *out_err = "slot and src_file_path are required";
        return false;
    }
    std::error_code ec;
    if (!std::filesystem::is_regular_file(src_host_file, ec)) {
        if (out_err) *out_err = "source asset file does not exist";
        return false;
    }
    const std::string ext = to_lower_ascii(src_host_file.extension().string());
    if (is_forbidden_executable_ext(ext)) {
        if (out_err) *out_err = "executable or script files are strictly forbidden as partner assets";
        return false;
    }

    std::string subdir = "assets";
    std::string target_filename;
    std::string voice_group;
    const bool is_voice = slot.size() > 6 && slot.substr(0, 6) == "voice:";
    if (is_voice) {
        voice_group = std::string(slot.substr(6));
        if (!is_allowed_audio_ext(ext)) {
            if (out_err) *out_err = "voice asset must be .ogg, .wav, or .mp3";
            return false;
        }
        subdir = "voices";
        target_filename = sanitize_filename(voice_group + "_" + src_host_file.filename().string());
    } else if (slot == "standing" || slot == "awakened" || slot == "icon" || slot == "cutin_image") {
        if (!is_allowed_image_ext(ext)) {
            if (out_err) *out_err = "image asset must be .png, .jpg, .jpeg, or .webp";
            return false;
        }
        subdir = "assets";
        target_filename = std::string(slot) + ext;
    } else if (slot == "cutin_sfx") {
        if (!is_allowed_audio_ext(ext)) {
            if (out_err) *out_err = "cutin_sfx must be .ogg, .wav, or .mp3";
            return false;
        }
        subdir = "assets";
        target_filename = "cutin_sfx" + ext;
    } else if (slot == "spine_model" || slot == "spine_model_uncap") {
        if (ext == ".skel") {
            if (out_err) {
                *out_err = "Arcaea 7.3.1 built-in Spine 4.2.43 links SkeletonJson (.json + .atlas) only; export your Spine model as JSON instead of .skel";
            }
            return false;
        }
        if (ext != ".json") {
            if (out_err) *out_err = "spine model must be a Spine 4.2 .json skeleton file";
            return false;
        }
        subdir = (slot == "spine_model_uncap") ? "spine_uncap" : "spine";
        target_filename = sanitize_filename(src_host_file.filename().string());
    } else if (slot == "spine_atlas" || slot == "spine_atlas_uncap") {
        if (ext != ".atlas" && ext != ".txt") {
            if (out_err) *out_err = "spine atlas must be .atlas or .txt";
            return false;
        }
        subdir = (slot == "spine_atlas_uncap") ? "spine_uncap" : "spine";
        target_filename = sanitize_filename(src_host_file.filename().string());
    } else if (slot == "spine_texture" || slot == "spine_texture_uncap") {
        if (!is_allowed_image_ext(ext)) {
            if (out_err) *out_err = "spine texture page must be .png/.jpg/.webp";
            return false;
        }
        subdir = (slot == "spine_texture_uncap") ? "spine_uncap" : "spine";
        target_filename = sanitize_filename(src_host_file.filename().string());
    } else {
        if (out_err) *out_err = "unknown asset slot: " + std::string(slot);
        return false;
    }

    std::lock_guard lock(mutex_);
    if (!open_) {
        if (out_err) *out_err = "partner store not open";
        return false;
    }
    auto it = records_.find(std::string(partner_id));
    if (it == records_.end()) {
        if (out_err) *out_err = "partner not found";
        return false;
    }
    const std::string rel = subdir + "/" + target_filename;
    const auto dst = root_dir_ / it->first / subdir / target_filename;
    copy_file_atomic(src_host_file, dst, ec);
    if (ec) {
        if (out_err) *out_err = "failed to copy asset file: " + ec.message();
        return false;
    }

    StoredPartnerRecord updated = it->second;
    if (is_voice) {
        auto& vec = updated.voices[voice_group];
        if (std::find(vec.begin(), vec.end(), rel) == vec.end()) vec.push_back(rel);
    } else if (slot == "standing") {
        updated.standing_art = rel;
    } else if (slot == "awakened") {
        updated.awakened_art = rel;
    } else if (slot == "icon") {
        updated.icon = rel;
    } else if (slot == "cutin_image") {
        updated.cutin_image = rel;
    } else if (slot == "cutin_sfx") {
        updated.cutin_sfx = rel;
    } else if (slot == "spine_model") {
        updated.dynamic_art.spine_model_rel = rel;
        if (updated.dynamic_art.backend == "none") updated.dynamic_art.backend = "spine";
    } else if (slot == "spine_atlas") {
        updated.dynamic_art.spine_atlas_rel = rel;
        if (updated.dynamic_art.backend == "none") updated.dynamic_art.backend = "spine";
    } else if (slot == "spine_model_uncap") {
        updated.dynamic_art.spine_model_uncap_rel = rel;
    } else if (slot == "spine_atlas_uncap") {
        updated.dynamic_art.spine_atlas_uncap_rel = rel;
    }
    updated.revision = it->second.revision + 1;

    if (!save_record_locked(updated, out_err)) return false;
    it->second = std::move(updated);
    if (!save_index_locked(out_err)) return false;
    out_rel_path = rel;
    return true;
}

bool PartnerStore::set_transform(std::string_view partner_id,
                                 std::string_view scene_key,
                                 const PartnerTransform& tf,
                                 std::string* out_err) {
    std::lock_guard lock(mutex_);
    if (!open_) {
        if (out_err) *out_err = "partner store not open";
        return false;
    }
    auto it = records_.find(std::string(partner_id));
    if (it == records_.end()) {
        if (out_err) *out_err = "partner not found";
        return false;
    }
    PartnerTransform clean = tf;
    if (!std::isfinite(clean.offset_x)) clean.offset_x = 0.0f;
    if (!std::isfinite(clean.offset_y)) clean.offset_y = 0.0f;
    if (!std::isfinite(clean.scale) || clean.scale <= 0.05f) clean.scale = 1.0f;
    clean.scale = std::clamp(clean.scale, 0.05f, 10.0f);
    if (!std::isfinite(clean.rotation)) clean.rotation = 0.0f;

    StoredPartnerRecord updated = it->second;
    updated.transforms[normalize_scene_key(scene_key)] = clean;
    updated.revision = it->second.revision + 1;
    if (!save_record_locked(updated, out_err)) return false;
    it->second = std::move(updated);
    return save_index_locked(out_err);
}

PartnerTransform PartnerStore::get_transform(std::string_view partner_id,
                                             std::string_view scene_key) const {
    std::lock_guard lock(mutex_);
    auto it = records_.find(std::string(partner_id));
    if (it == records_.end()) return PartnerTransform{};
    const std::string nk = normalize_scene_key(scene_key);
    if (auto tit = it->second.transforms.find(nk); tit != it->second.transforms.end()) {
        return tit->second;
    }
    if (auto dit = it->second.transforms.find("default"); dit != it->second.transforms.end()) {
        return dit->second;
    }
    return PartnerTransform{};
}

bool PartnerStore::set_skill_binding(std::string_view partner_id,
                                     std::string_view mod_id,
                                     std::string_view skill_id,
                                     bool enabled,
                                     std::optional<std::string_view> config_json,
                                     std::string* out_err) {
    if (skill_id.empty()) {
        if (out_err) *out_err = "skill_id is required";
        return false;
    }
    std::string validated_cfg;
    if (config_json.has_value()) {
        JsonValue parsed;
        std::string perr;
        if (config_json->empty()) {
            validated_cfg = "{}";
        } else if (!json_parse(*config_json, parsed, &perr) || !parsed.is_object()) {
            if (out_err) *out_err = "skill config_json must be a valid JSON object: " + perr;
            return false;
        } else {
            validated_cfg = json_serialize(parsed);
        }
    }

    std::lock_guard lock(mutex_);
    if (!open_) {
        if (out_err) *out_err = "partner store not open";
        return false;
    }
    auto it = records_.find(std::string(partner_id));
    if (it == records_.end()) {
        if (out_err) *out_err = "partner not found";
        return false;
    }
    StoredPartnerRecord updated = it->second;
    bool found = false;
    for (auto& b : updated.skill_bindings) {
        if (b.skill_id == skill_id && (mod_id.empty() || b.mod_id == mod_id)) {
            if (!mod_id.empty()) b.mod_id = std::string(mod_id);
            b.enabled = enabled;
            if (config_json.has_value()) b.config_json = validated_cfg;
            found = true;
            break;
        }
    }
    if (!found) {
        PartnerSkillBinding nb{};
        nb.mod_id = std::string(mod_id);
        nb.skill_id = std::string(skill_id);
        nb.enabled = enabled;
        nb.config_json = config_json.has_value() ? validated_cfg : "{}";
        updated.skill_bindings.push_back(std::move(nb));
    }
    updated.revision = it->second.revision + 1;
    if (!save_record_locked(updated, out_err)) return false;
    it->second = std::move(updated);
    return save_index_locked(out_err);
}

bool PartnerStore::set_selected_partner(std::string_view partner_id, std::string* out_err) {
    std::lock_guard lock(mutex_);
    if (!open_) return false;
    if (!partner_id.empty() && records_.find(std::string(partner_id)) == records_.end()) {
        if (out_err) *out_err = "partner not found";
        return false;
    }
    selected_partner_id_ = std::string(partner_id);
    return save_index_locked(out_err);
}

std::string PartnerStore::selected_partner_id() const {
    std::lock_guard lock(mutex_);
    return selected_partner_id_;
}

bool PartnerStore::set_global_toggles(const PartnerGlobalToggles& toggles, std::string* out_err) {
    std::lock_guard lock(mutex_);
    toggles_ = toggles;
    if (!open_) return true;
    return save_index_locked(out_err);
}

PartnerGlobalToggles PartnerStore::global_toggles() const {
    std::lock_guard lock(mutex_);
    return toggles_;
}

std::optional<StoredPartnerRecord> PartnerStore::get(std::string_view partner_id) const {
    std::lock_guard lock(mutex_);
    auto it = records_.find(std::string(partner_id));
    if (it == records_.end()) return std::nullopt;
    return it->second;
}

std::optional<StoredPartnerRecord> PartnerStore::find_by_native_id(int32_t native_id) const {
    std::lock_guard lock(mutex_);
    auto nit = native_to_custom_.find(native_id);
    if (nit == native_to_custom_.end()) return std::nullopt;
    auto rit = records_.find(nit->second);
    if (rit == records_.end()) return std::nullopt;
    return rit->second;
}

std::vector<StoredPartnerRecord> PartnerStore::list() const {
    std::lock_guard lock(mutex_);
    std::vector<StoredPartnerRecord> out;
    out.reserve(records_.size());
    for (const auto& [_, rec] : records_) out.push_back(rec);
    std::sort(out.begin(), out.end(), [](const StoredPartnerRecord& a, const StoredPartnerRecord& b) {
        return a.native_id < b.native_id;
    });
    return out;
}

} // namespace ark_partners_ext
