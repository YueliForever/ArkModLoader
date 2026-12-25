#include "anomaly_service/specialscene_manifest.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <limits>
#include "data/json.hpp"

#include "ark/core/vfs.hpp"

namespace ark::runtime {

namespace {

bool has_forbidden_extension(std::string_view path) {
    const size_t dot = path.rfind('.');
    if (dot == std::string_view::npos) return false;
    std::string ext(path.substr(dot));
    for (char& c : ext) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return ext == ".so" || ext == ".dylib" || ext == ".dex" || ext == ".exe" ||
           ext == ".dll" || ext == ".apk" || ext == ".sh";
}

bool is_valid_song_id(std::string_view id) {
    if (id.empty() || id.size() > 96) return false;
    for (char c : id) {
        if (!(std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '-')) return false;
    }
    return true;
}

using namespace json;

bool parse_action_obj(const JsonVal& obj, SpecialSceneAction& out, std::string* err) {
    if (!obj.is_obj()) {
        if (err) *err = "SpecialScene action must be a JSON object";
        return false;
    }
    if (const auto* v = obj.find("op"); v && v->is_str()) out.op = std::get<std::string>(v->v);
    if (out.op.empty()) {
        if (err) *err = "SpecialScene action missing string 'op'";
        return false;
    }
    if (const auto* v = obj.find("file"); v && v->is_str()) out.file = std::get<std::string>(v->v);
    if (const auto* v = obj.find("shader"); v && v->is_str()) out.shader = std::get<std::string>(v->v);
    if (const auto* v = obj.find("slot"); v && v->is_str()) out.slot = std::get<std::string>(v->v);
    if (const auto* v = obj.find("target"); v && v->is_str()) out.target = std::get<std::string>(v->v);
    if (const auto* v = obj.find("key"); v && v->is_str()) out.key = std::get<std::string>(v->v);

    if (const auto* v = obj.find("enabled"); v && v->is_bool()) out.enabled = std::get<bool>(v->v);
    else if (const auto* vv = obj.find("visible"); vv && vv->is_bool()) out.enabled = std::get<bool>(vv->v);
    else if (const auto* vm = obj.find("masked"); vm && vm->is_bool()) out.enabled = std::get<bool>(vm->v);

    if (const auto* v = obj.find("side"); v && v->is_num()) out.side = static_cast<int32_t>(std::get<double>(v->v));
    if (const auto* v = obj.find("offset_ms"); v && v->is_num()) {
        out.offset_ms = static_cast<int32_t>(std::get<double>(v->v));
    }
    if (const auto* v = obj.find("opacity"); v && v->is_num()) {
        const double d = std::clamp(std::get<double>(v->v), 0.0, 255.0);
        out.opacity = static_cast<uint8_t>(std::lround(d));
    }

    if (const auto* v = obj.find("textures"); v && v->is_obj()) {
        for (const auto& [k, val] : std::get<JsonObject>(v->v)) {
            if (val.is_str()) out.textures[k] = std::get<std::string>(val.v);
        }
    }

    auto parse_uniform_map = [&](const JsonVal* uobj) {
        if (!uobj || !uobj->is_obj()) return;
        for (const auto& [k, val] : std::get<JsonObject>(uobj->v)) {
            if (val.is_num()) {
                out.floats[k] = static_cast<float>(std::get<double>(val.v));
            } else if (val.is_arr()) {
                const auto& a = std::get<JsonArray>(val.v);
                if (a.size() == 2 && a[0].is_num() && a[1].is_num()) {
                    out.vec2s[k] = {static_cast<float>(std::get<double>(a[0].v)),
                                    static_cast<float>(std::get<double>(a[1].v))};
                } else if (a.size() == 4 && a[0].is_num() && a[1].is_num() && a[2].is_num() && a[3].is_num()) {
                    out.vec4s[k] = {static_cast<float>(std::get<double>(a[0].v)),
                                    static_cast<float>(std::get<double>(a[1].v)),
                                    static_cast<float>(std::get<double>(a[2].v)),
                                    static_cast<float>(std::get<double>(a[3].v))};
                }
            } else if (val.is_str()) {
                out.strings[k] = std::get<std::string>(val.v);
            }
        }
    };
    parse_uniform_map(obj.find("uniforms"));
    parse_uniform_map(obj.find("floats"));
    parse_uniform_map(obj.find("vec2s"));
    parse_uniform_map(obj.find("vec4s"));

    if (const auto* v = obj.find("strings"); v && v->is_obj()) {
        for (const auto& [k, val] : std::get<JsonObject>(v->v)) {
            if (val.is_str()) out.strings[k] = std::get<std::string>(val.v);
        }
    }
    // Convenience top-level string shortcuts for set_metadata / lua_action
    for (const char* field : {"title", "artist", "difficulty_text", "jacket", "uniform", "arg"}) {
        if (const auto* v = obj.find(field); v && v->is_str()) {
            out.strings[field] = std::get<std::string>(v->v);
        }
    }
    if (const auto* v = obj.find("value")) {
        auto uit = out.strings.find("uniform");
        const bool has_uniform_name = (uit != out.strings.end() && !uit->second.empty());
        const std::string& target_key = has_uniform_name ? uit->second : std::string("value");
        if (v->is_num()) {
            out.floats[target_key] = static_cast<float>(std::get<double>(v->v));
        } else if (has_uniform_name && v->is_arr()) {
            const auto& a = std::get<JsonArray>(v->v);
            if (a.size() == 2 && a[0].is_num() && a[1].is_num()) {
                out.vec2s[target_key] = {static_cast<float>(std::get<double>(a[0].v)),
                                         static_cast<float>(std::get<double>(a[1].v))};
            } else if (a.size() == 4 && a[0].is_num() && a[1].is_num() && a[2].is_num() && a[3].is_num()) {
                out.vec4s[target_key] = {static_cast<float>(std::get<double>(a[0].v)),
                                         static_cast<float>(std::get<double>(a[1].v)),
                                         static_cast<float>(std::get<double>(a[2].v)),
                                         static_cast<float>(std::get<double>(a[3].v))};
            }
        } else if (has_uniform_name && v->is_str()) {
            out.textures[target_key] = std::get<std::string>(v->v);
        }
    }
    return true;
}

} // namespace

std::optional<std::string> SpecialSceneTimelineEngine::sanitize_resource_path(
    std::string_view song_id,
    std::string_view raw_path,
    std::string* out_error) {
    if (!is_valid_song_id(song_id)) {
        if (out_error) *out_error = "Invalid song_id";
        return std::nullopt;
    }
    if (raw_path.empty()) {
        if (out_error) *out_error = "Empty resource path";
        return std::nullopt;
    }
    // Reject absolute paths & Windows drive paths
    if (raw_path.front() == '/' || raw_path.front() == '\\' ||
        (raw_path.size() >= 2 && raw_path[1] == ':')) {
        if (out_error) *out_error = "Absolute paths are forbidden in specialscene resources";
        return std::nullopt;
    }

    const bool song_local = (raw_path.rfind("./", 0) == 0 || raw_path.rfind(".\\", 0) == 0);
    std::string_view stripped = song_local ? raw_path.substr(2) : raw_path;

    auto norm = core::VirtualFileSystem::normalize_virtual_path(stripped);
    if (!norm) {
        if (out_error) *out_error = "Path traversal or invalid segments detected";
        return std::nullopt;
    }

    // Enforce max directory depth <= 8
    size_t depth = static_cast<size_t>(std::count(norm->begin(), norm->end(), '/'));
    if (depth > 8) {
        if (out_error) *out_error = "Resource subdirectory depth exceeds limit (8)";
        return std::nullopt;
    }

    if (has_forbidden_extension(*norm)) {
        if (out_error) *out_error = "Executable file extensions are forbidden in specialscene resources";
        return std::nullopt;
    }

    if (song_local) {
        return "songs/" + std::string(song_id) + "/" + *norm;
    }
    return *norm;
}

bool SpecialSceneTimelineEngine::parse_specialscene_json(
    std::string_view song_id,
    std::string_view json_text,
    SpecialSceneSpec& out_spec,
    std::string* out_error) {
    if (!is_valid_song_id(song_id)) {
        if (out_error) *out_error = "Invalid song_id";
        return false;
    }
    JsonVal root;
    MiniJsonParser parser(json_text);
    if (!parser.parse(root, out_error) || !root.is_obj()) {
        if (out_error && out_error->empty()) *out_error = "specialscene.json root must be an object";
        return false;
    }

    if (const auto* ver = root.find("version"); ver && ver->is_num()) {
        if (static_cast<int>(std::get<double>(ver->v)) > 1) {
            if (out_error) *out_error = "Unsupported specialscene.json version (> 1)";
            return false;
        }
    }

    SpecialSceneSpec spec;
    spec.song_id = std::string(song_id);

    if (const auto* setup = root.find("on_setup"); setup && setup->is_arr()) {
        for (const auto& item : std::get<JsonArray>(setup->v)) {
            SpecialSceneAction act;
            if (!parse_action_obj(item, act, out_error)) return false;
            spec.on_setup.push_back(std::move(act));
        }
    }

    if (const auto* events = root.find("events"); events && events->is_arr()) {
        for (const auto& ev_val : std::get<JsonArray>(events->v)) {
            if (!ev_val.is_obj()) {
                if (out_error) *out_error = "Event entry must be a JSON object";
                return false;
            }
            SpecialSceneEvent ev{};
            if (const auto* t = ev_val.find("at_ms"); t && t->is_num()) {
                ev.at_ms = static_cast<int32_t>(std::get<double>(t->v));
            } else if (const auto* t2 = ev_val.find("time_ms"); t2 && t2->is_num()) {
                ev.at_ms = static_cast<int32_t>(std::get<double>(t2->v));
            }
            if (const auto* acts = ev_val.find("actions"); acts && acts->is_arr()) {
                for (const auto& a : std::get<JsonArray>(acts->v)) {
                    SpecialSceneAction act;
                    if (!parse_action_obj(a, act, out_error)) return false;
                    ev.actions.push_back(std::move(act));
                }
            } else if (ev_val.find("op") != nullptr) {
                SpecialSceneAction act;
                if (!parse_action_obj(ev_val, act, out_error)) return false;
                ev.actions.push_back(std::move(act));
            }
            spec.events.push_back(std::move(ev));
        }
    }

    out_spec = std::move(spec);
    return true;
}

bool SpecialSceneTimelineEngine::register_scene(SpecialSceneSpec spec, std::string* out_error) {
    if (!track_owner(spec.owner_mod_id)) return false;
    spec.activation = core::current_owner();
    if (!is_valid_song_id(spec.song_id)) {
        if (out_error) *out_error = "Invalid song_id in SpecialSceneSpec";
        return false;
    }

    auto sanitize_action = [&](SpecialSceneAction& act) -> bool {
        if (act.op.empty()) {
            if (out_error) *out_error = "Action missing 'op'";
            return false;
        }
        if (!act.file.empty()) {
            auto s = sanitize_resource_path(spec.song_id, act.file, out_error);
            if (!s) return false;
            act.file = std::move(*s);
        }
        if (!act.shader.empty()) {
            auto s = sanitize_resource_path(spec.song_id, act.shader, out_error);
            if (!s) return false;
            act.shader = std::move(*s);
        }
        for (auto& [u, p] : act.textures) {
            auto s = sanitize_resource_path(spec.song_id, p, out_error);
            if (!s) return false;
            p = std::move(*s);
        }
        if (auto jit = act.strings.find("jacket"); jit != act.strings.end() && !jit->second.empty()) {
            auto s = sanitize_resource_path(spec.song_id, jit->second, out_error);
            if (!s) return false;
            jit->second = std::move(*s);
        }
        return true;
    };

    for (auto& act : spec.on_setup) {
        if (!sanitize_action(act)) return false;
    }
    for (auto& ev : spec.events) {
        for (auto& act : ev.actions) {
            if (!sanitize_action(act)) return false;
        }
    }

    std::stable_sort(spec.events.begin(), spec.events.end(),
                     [](const SpecialSceneEvent& a, const SpecialSceneEvent& b) {
                         return a.at_ms < b.at_ms;
                     });

    std::lock_guard lock(mutex_);
    std::string id = spec.song_id;
    if (auto it = scenes_.find(id); it != scenes_.end() && !core::same_owner(it->second.activation)) return false;
    scenes_.insert_or_assign(std::move(id), std::move(spec));
    return true;
}

bool SpecialSceneTimelineEngine::register_json(std::string_view song_id,
                                               std::string_view json_text,
                                               std::string* out_error,
                                               std::string_view owner_mod_id) {
    SpecialSceneSpec spec;
    if (!parse_specialscene_json(song_id, json_text, spec, out_error)) {
        return false;
    }
    spec.owner_mod_id = std::string(owner_mod_id);
    return register_scene(std::move(spec), out_error);
}

void SpecialSceneTimelineEngine::unregister_song(std::string_view song_id) {
    std::lock_guard lock(mutex_);
    const auto it = scenes_.find(std::string(song_id));
    if (it == scenes_.end() || !core::same_owner(it->second.activation)) return;
    scenes_.erase(it);
    if (active_song_id_ == song_id) {
        active_song_id_.clear();
        last_time_ms_ = std::numeric_limits<int32_t>::min();
    }
}

size_t SpecialSceneTimelineEngine::unregister_mod(std::string_view owner_mod_id) {
    if (owner_mod_id.empty()) return 0;
    std::lock_guard lock(mutex_);
    size_t removed = 0;
    for (auto it = scenes_.begin(); it != scenes_.end(); ) {
        if (it->second.activation == core::current_owner() && it->second.owner_mod_id == owner_mod_id) {
            if (active_song_id_ == it->first) {
                active_song_id_.clear();
                last_time_ms_ = std::numeric_limits<int32_t>::min();
            }
            it = scenes_.erase(it);
            ++removed;
        } else {
            ++it;
        }
    }
    return removed;
}

std::optional<SpecialSceneSpec> SpecialSceneTimelineEngine::find_scene(std::string_view song_id) const {
    std::lock_guard lock(mutex_);
    auto it = scenes_.find(std::string(song_id));
    if (it == scenes_.end()) return std::nullopt;
    return it->second;
}

void SpecialSceneTimelineEngine::set_action_dispatcher(SpecialSceneActionDispatcher dispatcher) {
    std::lock_guard lock(mutex_);
    dispatcher_ = std::move(dispatcher);
}

size_t SpecialSceneTimelineEngine::fire_setup(std::string_view song_id) const {
    std::vector<SpecialSceneAction> actions;
    SpecialSceneActionDispatcher disp;
    {
        std::lock_guard lock(mutex_);
        auto it = scenes_.find(std::string(song_id));
        if (it == scenes_.end() || !dispatcher_) return 0;
        actions = it->second.on_setup;
        disp = dispatcher_;
    }
    for (const auto& act : actions) {
        disp(song_id, act);
    }
    return actions.size();
}

size_t SpecialSceneTimelineEngine::advance_timeline(
    std::string_view song_id, int32_t prev_ms, int32_t cur_ms) const {
    if (cur_ms < prev_ms) return 0; // Rewound (e.g. A-B loop jump)
    std::vector<SpecialSceneAction> to_fire;
    SpecialSceneActionDispatcher disp;
    {
        std::lock_guard lock(mutex_);
        auto it = scenes_.find(std::string(song_id));
        if (it == scenes_.end() || !dispatcher_) return 0;
        disp = dispatcher_;
        for (const auto& ev : it->second.events) {
            if (ev.at_ms > prev_ms && ev.at_ms <= cur_ms) {
                to_fire.insert(to_fire.end(), ev.actions.begin(), ev.actions.end());
            }
        }
    }
    for (const auto& act : to_fire) {
        disp(song_id, act);
    }
    return to_fire.size();
}

bool SpecialSceneTimelineEngine::begin_song(std::string_view song_id) {
    {
        std::lock_guard lock(mutex_);
        if (scenes_.find(std::string(song_id)) == scenes_.end()) {
            active_song_id_.clear();
            last_time_ms_ = std::numeric_limits<int32_t>::min();
            return false;
        }
        active_song_id_ = std::string(song_id);
        last_time_ms_ = std::numeric_limits<int32_t>::min();
    }
    (void)fire_setup(song_id);
    return true;
}

size_t SpecialSceneTimelineEngine::tick_song(int32_t cur_ms) {
    std::string song_id;
    int32_t prev_ms = std::numeric_limits<int32_t>::min();
    {
        std::lock_guard lock(mutex_);
        if (active_song_id_.empty()) return 0;
        song_id = active_song_id_;
        // Avoid signed overflow UB when last_time_ms_ == INT32_MIN on the first tick after begin_song().
        if (last_time_ms_ != std::numeric_limits<int32_t>::min() &&
            static_cast<int64_t>(cur_ms) < static_cast<int64_t>(last_time_ms_) - 50) {
            // Rewound (e.g. Practice A-B loop jump): re-arm events starting from cur_ms
            last_time_ms_ = (cur_ms > std::numeric_limits<int32_t>::min()) ? (cur_ms - 1) : cur_ms;
        }
        prev_ms = last_time_ms_;
        if (cur_ms < prev_ms) return 0;
        last_time_ms_ = cur_ms;
    }
    return advance_timeline(song_id, prev_ms, cur_ms);
}

void SpecialSceneTimelineEngine::end_song() {
    std::lock_guard lock(mutex_);
    active_song_id_.clear();
    last_time_ms_ = std::numeric_limits<int32_t>::min();
}

std::string SpecialSceneTimelineEngine::active_song_id() const {
    std::lock_guard lock(mutex_);
    return active_song_id_;
}

} // namespace ark::runtime
