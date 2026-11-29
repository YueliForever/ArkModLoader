#include "chart_service/live_catalog_json.hpp"

#include <algorithm>
#include <array>
#include <cmath>

#include "data/json.hpp"

namespace ark::runtime {
namespace {

using json::JsonArray;
using json::JsonObject;
using json::JsonVal;

JsonVal* upsert_field(JsonObject& obj, std::string_view key, JsonVal val) {
    for (auto& [k, v] : obj) {
        if (k == key) {
            v = std::move(val);
            return &v;
        }
    }
    obj.emplace_back(std::string(key), std::move(val));
    return &obj.back().second;
}

void erase_field(JsonObject& obj, std::string_view key) {
    obj.erase(std::remove_if(obj.begin(), obj.end(),
                             [key](const auto& kv) { return kv.first == key; }),
              obj.end());
}

JsonVal* find_field(JsonObject& obj, std::string_view key) {
    for (auto& [k, v] : obj) {
        if (k == key) return &v;
    }
    return nullptr;
}

void ensure_string(JsonObject& obj, std::string_view key, std::string_view def_val) {
    if (auto* v = find_field(obj, key)) {
        if (v->is_str()) return;
        v->v = std::string(def_val);
        return;
    }
    obj.emplace_back(std::string(key), JsonVal{std::string(def_val)});
}

void ensure_int(JsonObject& obj, std::string_view key, int64_t def_val,
                int64_t min_val = INT64_MIN, int64_t max_val = INT64_MAX) {
    if (auto* v = find_field(obj, key)) {
        if (v->is_num()) {
            const double d = std::get<double>(v->v);
            if (std::isfinite(d) && d >= static_cast<double>(min_val) && d <= static_cast<double>(max_val)) {
                v->v = std::trunc(d);
                return;
            }
        }
        v->v = static_cast<double>(def_val);
        return;
    }
    obj.emplace_back(std::string(key), JsonVal{static_cast<double>(def_val)});
}

void ensure_bool(JsonObject& obj, std::string_view key, bool def_val) {
    if (auto* v = find_field(obj, key)) {
        if (v->is_bool()) return;
        v->v = def_val;
        return;
    }
    obj.emplace_back(std::string(key), JsonVal{def_val});
}

void sanitize_optional_string(JsonObject& obj, std::string_view key) {
    if (auto* v = find_field(obj, key)) {
        if (!v->is_str()) erase_field(obj, key);
    }
}

void sanitize_localized_string_map(JsonObject& obj, std::string_view key,
                                   std::string_view fallback_en, bool required) {
    auto* v = find_field(obj, key);
    if (!v || !v->is_obj()) {
        if (required) {
            JsonObject loc;
            loc.emplace_back("en", JsonVal{std::string(fallback_en)});
            upsert_field(obj, key, JsonVal{std::move(loc)});
        } else if (v) {
            erase_field(obj, key);
        }
        return;
    }
    auto& map = std::get<JsonObject>(v->v);
    map.erase(std::remove_if(map.begin(), map.end(),
                             [](const auto& kv) { return !kv.second.is_str(); }),
              map.end());
    if (map.empty()) {
        if (required) {
            map.emplace_back("en", JsonVal{std::string(fallback_en)});
        } else {
            erase_field(obj, key);
        }
    }
}

void sanitize_optional_bool_map(JsonObject& obj, std::string_view key) {
    auto* v = find_field(obj, key);
    if (!v) return;
    if (!v->is_obj()) {
        erase_field(obj, key);
        return;
    }
    auto& map = std::get<JsonObject>(v->v);
    map.erase(std::remove_if(map.begin(), map.end(),
                             [](const auto& kv) { return !kv.second.is_bool(); }),
              map.end());
    if (map.empty()) erase_field(obj, key);
}

} // namespace

std::optional<std::string> normalize_live_song_json(std::string_view raw_json,
                                                    std::string_view expected_song_id,
                                                    std::string_view expected_pack_id,
                                                    std::string* out_error) {
    if (raw_json.empty()) {
        if (out_error) *out_error = "song_json is empty";
        return std::nullopt;
    }

    JsonVal root;
    std::string parse_err;
    json::MiniJsonParser parser(raw_json);
    if (!parser.parse(root, &parse_err) || !root.is_obj()) {
        if (out_error) *out_error = "Invalid song_json: " + (parse_err.empty() ? "expected JSON object" : parse_err);
        return std::nullopt;
    }

    // Unwrap optional {"songs":[{...}]} container
    JsonVal song_val = std::move(root);
    if (auto* songs_field = song_val.find_mut("songs")) {
        if (!songs_field->is_arr()) {
            if (out_error) *out_error = "song_json 'songs' field must be an array";
            return std::nullopt;
        }
        auto& arr = std::get<JsonArray>(songs_field->v);
        if (arr.size() != 1 || !arr[0].is_obj()) {
            if (out_error) *out_error = "song_json 'songs' array must contain exactly 1 object";
            return std::nullopt;
        }
        JsonVal inner = std::move(arr[0]);
        song_val = std::move(inner);
    }

    auto& song = std::get<JsonObject>(song_val.v);

    // Enforce id & set matching caller spec
    if (auto* id_v = find_field(song, "id")) {
        if (!id_v->is_str() || std::get<std::string>(id_v->v) != expected_song_id) {
            if (out_error) *out_error = "song_json id does not match song_id";
            return std::nullopt;
        }
    } else {
        upsert_field(song, "id", JsonVal{std::string(expected_song_id)});
    }

    if (auto* set_v = find_field(song, "set")) {
        if (!set_v->is_str()) {
            set_v->v = std::string(expected_pack_id);
        } else if (std::get<std::string>(set_v->v) != expected_pack_id) {
            if (out_error) *out_error = "song_json set does not match pack_id";
            return std::nullopt;
        }
    } else {
        upsert_field(song, "set", JsonVal{std::string(expected_pack_id)});
    }

    // All unconditional top-level SongDatabase::parseSonglist (0x009AAE78) fields
    sanitize_localized_string_map(song, "title_localized", expected_song_id, /*required=*/true);
    ensure_string(song, "artist", "");
    ensure_string(song, "bpm", "120");
    if (auto* bb = find_field(song, "bpm_base")) {
        if (!bb->is_num() || !std::isfinite(std::get<double>(bb->v)) || std::get<double>(bb->v) <= 0.0) {
            bb->v = 120.0;
        }
    } else {
        song.emplace_back("bpm_base", JsonVal{120.0});
    }
    ensure_string(song, "purchase", "");
    ensure_string(song, "bg", "");
    ensure_int(song, "side", 0, 0, 3);
    ensure_int(song, "audioPreview", 0, 0, INT32_MAX);
    ensure_int(song, "audioPreviewEnd", 0, 0, INT32_MAX);
    ensure_int(song, "date", 0, 0, INT64_MAX);
    ensure_string(song, "version", "");

    // Optional fields that crash if present as null / wrong type
    sanitize_optional_string(song, "bg_inverse");
    sanitize_optional_string(song, "source_copyright");
    sanitize_optional_string(song, "category");
    sanitize_localized_string_map(song, "artist_localized", "", /*required=*/false);
    sanitize_localized_string_map(song, "source_localized", "", /*required=*/false);
    sanitize_optional_bool_map(song, "jacket_localized");
    if (auto* dn = find_field(song, "bg_daynight")) {
        if (!dn->is_obj() || !dn->find("day") || !dn->find("day")->is_str() ||
            !dn->find("night") || !dn->find("night")->is_str()) {
            erase_field(song, "bg_daynight");
        }
    }

    // Validate & normalize difficulties array (prevents 0x009AF270 strlen(NULL) on chartDesigner/jacketDesigner)
    auto* diffs_v = find_field(song, "difficulties");
    if (!diffs_v || !diffs_v->is_arr()) {
        if (out_error) *out_error = "song_json requires a non-empty 'difficulties' array";
        return std::nullopt;
    }
    auto& diffs = std::get<JsonArray>(diffs_v->v);
    if (diffs.empty() || diffs.size() > 5) {
        if (out_error) *out_error = "song_json 'difficulties' must contain 1 to 5 entries";
        return std::nullopt;
    }

    std::array<bool, 5> seen_rc{};
    for (auto& dval : diffs) {
        if (!dval.is_obj()) {
            if (out_error) *out_error = "song_json difficulty entry must be an object";
            return std::nullopt;
        }
        auto& dobj = std::get<JsonObject>(dval.v);
        auto* rc_v = find_field(dobj, "ratingClass");
        if (!rc_v || !rc_v->is_num()) {
            if (out_error) *out_error = "song_json difficulty missing integer ratingClass";
            return std::nullopt;
        }
        const double rc_d = std::get<double>(rc_v->v);
        if (!std::isfinite(rc_d) || std::trunc(rc_d) != rc_d || rc_d < 0.0 || rc_d > 4.0) {
            if (out_error) *out_error = "song_json difficulty ratingClass must be 0..4";
            return std::nullopt;
        }
        const size_t rc = static_cast<size_t>(rc_d);
        if (seen_rc[rc]) {
            if (out_error) *out_error = "song_json duplicate difficulty ratingClass";
            return std::nullopt;
        }
        seen_rc[rc] = true;

        ensure_string(dobj, "chartDesigner", "");
        ensure_string(dobj, "jacketDesigner", "");
        ensure_int(dobj, "rating", -1, INT32_MIN, INT32_MAX);
        ensure_bool(dobj, "ratingPlus", false);
        ensure_bool(dobj, "audioOverride", false);
        ensure_bool(dobj, "jacketOverride", false);
        ensure_bool(dobj, "world_unlock", false);
        ensure_string(dobj, "hidden_until", "");

        sanitize_optional_string(dobj, "bg");
        sanitize_optional_string(dobj, "bg_inverse");
        sanitize_optional_string(dobj, "jacket_night");
        sanitize_optional_string(dobj, "version");
        sanitize_optional_string(dobj, "artist");
        sanitize_optional_string(dobj, "bpm");
        sanitize_localized_string_map(dobj, "title_localized", "", /*required=*/false);
    }

    return json::serialize(song_val);
}

std::optional<std::string> normalize_live_pack_json(std::string_view raw_json,
                                                    std::string_view expected_pack_id,
                                                    std::string* out_error) {
    if (raw_json.empty()) {
        if (out_error) *out_error = "pack_json is empty";
        return std::nullopt;
    }

    JsonVal root;
    std::string parse_err;
    json::MiniJsonParser parser(raw_json);
    if (!parser.parse(root, &parse_err) || !root.is_obj()) {
        if (out_error) *out_error = "Invalid pack_json: " + (parse_err.empty() ? "expected JSON object" : parse_err);
        return std::nullopt;
    }

    JsonVal pack_val = std::move(root);
    if (auto* packs_field = pack_val.find_mut("packs")) {
        if (!packs_field->is_arr()) {
            if (out_error) *out_error = "pack_json 'packs' field must be an array";
            return std::nullopt;
        }
        auto& arr = std::get<JsonArray>(packs_field->v);
        if (arr.size() != 1 || !arr[0].is_obj()) {
            if (out_error) *out_error = "pack_json 'packs' array must contain exactly 1 object";
            return std::nullopt;
        }
        JsonVal inner = std::move(arr[0]);
        pack_val = std::move(inner);
    }

    auto& pack = std::get<JsonObject>(pack_val.v);
    if (auto* id_v = find_field(pack, "id")) {
        if (!id_v->is_str() || std::get<std::string>(id_v->v) != expected_pack_id) {
            if (out_error) *out_error = "pack_json id does not match pack_id";
            return std::nullopt;
        }
    } else {
        upsert_field(pack, "id", JsonVal{std::string(expected_pack_id)});
    }

    ensure_string(pack, "section", "arcaea");
    ensure_int(pack, "plus_character", -1, INT32_MIN, INT32_MAX);
    sanitize_localized_string_map(pack, "name_localized", expected_pack_id, /*required=*/true);
    sanitize_localized_string_map(pack, "description_localized", "", /*required=*/true);
    ensure_bool(pack, "custom_banner", true);
    ensure_bool(pack, "is_extend_pack", false);
    sanitize_optional_string(pack, "pack_parent");

    return json::serialize(pack_val);
}

std::optional<std::string> rewrite_live_song_pack_json(std::string_view raw_json,
                                                       std::string_view expected_song_id,
                                                       std::string_view new_pack_id,
                                                       std::string* out_error) {
    JsonVal root;
    std::string parse_err;
    json::MiniJsonParser parser(raw_json);
    if (!parser.parse(root, &parse_err) || !root.is_obj()) {
        if (out_error) *out_error = "Invalid song_json: " + (parse_err.empty() ? "expected JSON object" : parse_err);
        return std::nullopt;
    }
    JsonVal song_val = std::move(root);
    if (auto* songs_field = song_val.find_mut("songs"); songs_field && songs_field->is_arr()) {
        auto& arr = std::get<JsonArray>(songs_field->v);
        if (arr.size() == 1 && arr[0].is_obj()) {
            JsonVal inner = std::move(arr[0]);
            song_val = std::move(inner);
        }
    }
    auto& song = std::get<JsonObject>(song_val.v);
    upsert_field(song, "set", JsonVal{std::string(new_pack_id)});
    return normalize_live_song_json(json::serialize(song_val), expected_song_id, new_pack_id, out_error);
}

} // namespace ark::runtime
