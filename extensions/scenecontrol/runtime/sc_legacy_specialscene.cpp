#include "sc_legacy_specialscene.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <variant>

namespace ark_scenecontrol_ext {

namespace {

constexpr int kMaxLegacyJsonDepth = 32;

bool is_valid_song_id(std::string_view id) noexcept {
    if (id.empty() || id.size() > 96) return false;
    for (unsigned char c : id) {
        if (!(std::isalnum(c) || c == '_' || c == '-')) return false;
    }
    return true;
}

bool has_forbidden_extension(std::string_view path) {
    const size_t dot = path.rfind('.');
    if (dot == std::string_view::npos) return false;
    std::string ext(path.substr(dot));
    for (char& c : ext) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return ext == ".so" || ext == ".dylib" || ext == ".dex" || ext == ".exe" ||
           ext == ".dll" || ext == ".apk" || ext == ".sh";
}

std::optional<std::string> normalize_relative_path(std::string_view raw) {
    if (raw.empty()) return std::nullopt;
    std::vector<std::string_view> segs;
    size_t i = 0;
    while (i < raw.size()) {
        while (i < raw.size() && (raw[i] == '/' || raw[i] == '\\')) ++i;
        if (i >= raw.size()) break;
        size_t j = i;
        while (j < raw.size() && raw[j] != '/' && raw[j] != '\\') ++j;
        const std::string_view seg = raw.substr(i, j - i);
        if (seg == "." || seg.empty()) {
            // Skip single-dot segment
        } else if (seg == "..") {
            return std::nullopt; // Reject traversal
        } else {
            for (unsigned char ch : seg) {
                if (ch < 0x20u || ch == ':' || ch == '*' || ch == '?' || ch == '"' ||
                    ch == '<' || ch == '>' || ch == '|') {
                    return std::nullopt;
                }
            }
            segs.push_back(seg);
        }
        i = j;
    }
    if (segs.empty() || segs.size() > 9u) return std::nullopt;
    std::string out;
    for (size_t k = 0; k < segs.size(); ++k) {
        if (k > 0) out.push_back('/');
        out.append(segs[k]);
    }
    return out;
}

// Self-contained minimal strict JSON DOM for legacy specialscene.json v1 (zero kernel dependency).
struct MiniVal;
using MiniArr = std::vector<MiniVal>;
using MiniObj = std::unordered_map<std::string, MiniVal>;
struct MiniVal {
    std::variant<std::nullptr_t, bool, double, std::string, MiniArr, MiniObj> v{nullptr};
    bool is_bool() const noexcept { return std::holds_alternative<bool>(v); }
    bool is_num() const noexcept { return std::holds_alternative<double>(v); }
    bool is_str() const noexcept { return std::holds_alternative<std::string>(v); }
    bool is_arr() const noexcept { return std::holds_alternative<MiniArr>(v); }
    bool is_obj() const noexcept { return std::holds_alternative<MiniObj>(v); }
    const MiniVal* find(const char* k) const {
        if (!is_obj()) return nullptr;
        const auto& m = std::get<MiniObj>(v);
        auto it = m.find(k);
        return it == m.end() ? nullptr : &it->second;
    }
};

class MiniParser {
public:
    explicit MiniParser(std::string_view s) : s_(s) {}

    bool parse(MiniVal& out, std::string* err) {
        skip_ws();
        if (!parse_value(out, 0, err)) return false;
        skip_ws();
        if (pos_ != s_.size()) {
            if (err) *err = "Trailing tokens in specialscene.json";
            return false;
        }
        return true;
    }

private:
    void skip_ws() noexcept {
        while (pos_ < s_.size()) {
            const char c = s_[pos_];
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n') ++pos_;
            else break;
        }
    }

    bool parse_value(MiniVal& out, int depth, std::string* err) {
        if (depth > kMaxLegacyJsonDepth) {
            if (err) *err = "specialscene.json nesting depth exceeded";
            return false;
        }
        skip_ws();
        if (pos_ >= s_.size()) {
            if (err) *err = "Unexpected end of specialscene.json";
            return false;
        }
        const char c = s_[pos_];
        if (c == '{') return parse_obj(out, depth + 1, err);
        if (c == '[') return parse_arr(out, depth + 1, err);
        if (c == '"') {
            std::string str;
            if (!parse_str(str, err)) return false;
            out.v = std::move(str);
            return true;
        }
        if (c == 't' && s_.substr(pos_, 4) == "true") {
            pos_ += 4;
            out.v = true;
            return true;
        }
        if (c == 'f' && s_.substr(pos_, 5) == "false") {
            pos_ += 5;
            out.v = false;
            return true;
        }
        if (c == 'n' && s_.substr(pos_, 4) == "null") {
            pos_ += 4;
            out.v = nullptr;
            return true;
        }
        return parse_num(out, err);
    }

    bool parse_str(std::string& out, std::string* err) {
        if (pos_ >= s_.size() || s_[pos_] != '"') {
            if (err) *err = "Expected string";
            return false;
        }
        ++pos_;
        out.clear();
        while (pos_ < s_.size()) {
            const char c = s_[pos_++];
            if (c == '"') return true;
            if (static_cast<unsigned char>(c) < 0x20u) {
                if (err) *err = "Unescaped control char in string";
                return false;
            }
            if (c != '\\') {
                out.push_back(c);
                continue;
            }
            if (pos_ >= s_.size()) {
                if (err) *err = "Unterminated escape";
                return false;
            }
            const char e = s_[pos_++];
            switch (e) {
                case '"':  out.push_back('"'); break;
                case '\\': out.push_back('\\'); break;
                case '/':  out.push_back('/'); break;
                case 'b':  out.push_back('\b'); break;
                case 'f':  out.push_back('\f'); break;
                case 'n':  out.push_back('\n'); break;
                case 'r':  out.push_back('\r'); break;
                case 't':  out.push_back('\t'); break;
                default:
                    if (err) *err = "Unsupported string escape in specialscene.json";
                    return false;
            }
        }
        if (err) *err = "Unterminated string";
        return false;
    }

    bool parse_num(MiniVal& out, std::string* err) {
        const size_t start = pos_;
        if (pos_ < s_.size() && s_[pos_] == '-') ++pos_;
        if (pos_ >= s_.size() || !std::isdigit(static_cast<unsigned char>(s_[pos_]))) {
            if (err) *err = "Invalid number in specialscene.json";
            return false;
        }
        while (pos_ < s_.size() && std::isdigit(static_cast<unsigned char>(s_[pos_]))) ++pos_;
        if (pos_ < s_.size() && s_[pos_] == '.') {
            ++pos_;
            if (pos_ >= s_.size() || !std::isdigit(static_cast<unsigned char>(s_[pos_]))) {
                if (err) *err = "Invalid decimal in specialscene.json";
                return false;
            }
            while (pos_ < s_.size() && std::isdigit(static_cast<unsigned char>(s_[pos_]))) ++pos_;
        }
        if (pos_ < s_.size() && (s_[pos_] == 'e' || s_[pos_] == 'E')) {
            ++pos_;
            if (pos_ < s_.size() && (s_[pos_] == '+' || s_[pos_] == '-')) ++pos_;
            if (pos_ >= s_.size() || !std::isdigit(static_cast<unsigned char>(s_[pos_]))) {
                if (err) *err = "Invalid exponent in specialscene.json";
                return false;
            }
            while (pos_ < s_.size() && std::isdigit(static_cast<unsigned char>(s_[pos_]))) ++pos_;
        }
        const size_t len = pos_ - start;
        if (len >= 64) {
            if (err) *err = "Number literal too long";
            return false;
        }
        char buf[64]{};
        std::memcpy(buf, s_.data() + start, len);
        char* endp = nullptr;
        const double val = std::strtod(buf, &endp);
        if (endp != buf + len || !std::isfinite(val)) {
            if (err) *err = "Non-finite number in specialscene.json";
            return false;
        }
        out.v = val;
        return true;
    }

    bool parse_arr(MiniVal& out, int depth, std::string* err) {
        ++pos_; // '['
        MiniArr arr;
        skip_ws();
        if (pos_ < s_.size() && s_[pos_] == ']') {
            ++pos_;
            out.v = std::move(arr);
            return true;
        }
        while (true) {
            MiniVal elem;
            if (!parse_value(elem, depth, err)) return false;
            arr.push_back(std::move(elem));
            skip_ws();
            if (pos_ < s_.size() && s_[pos_] == ',') {
                ++pos_;
                continue;
            }
            if (pos_ < s_.size() && s_[pos_] == ']') {
                ++pos_;
                out.v = std::move(arr);
                return true;
            }
            if (err) *err = "Expected ',' or ']' in array";
            return false;
        }
    }

    bool parse_obj(MiniVal& out, int depth, std::string* err) {
        ++pos_; // '{'
        MiniObj obj;
        skip_ws();
        if (pos_ < s_.size() && s_[pos_] == '}') {
            ++pos_;
            out.v = std::move(obj);
            return true;
        }
        while (true) {
            skip_ws();
            std::string key;
            if (!parse_str(key, err)) return false;
            skip_ws();
            if (pos_ >= s_.size() || s_[pos_] != ':') {
                if (err) *err = "Expected ':' in object";
                return false;
            }
            ++pos_;
            MiniVal val;
            if (!parse_value(val, depth, err)) return false;
            obj.insert_or_assign(std::move(key), std::move(val));
            skip_ws();
            if (pos_ < s_.size() && s_[pos_] == ',') {
                ++pos_;
                continue;
            }
            if (pos_ < s_.size() && s_[pos_] == '}') {
                ++pos_;
                out.v = std::move(obj);
                return true;
            }
            if (err) *err = "Expected ',' or '}' in object";
            return false;
        }
    }

    std::string_view s_;
    size_t pos_ = 0;
};

bool parse_action_obj(const MiniVal& obj, LegacySpecialSceneAction& out, std::string* err) {
    if (!obj.is_obj()) {
        if (err) *err = "specialscene action must be an object";
        return false;
    }
    if (const auto* v = obj.find("op"); v && v->is_str()) out.op = std::get<std::string>(v->v);
    if (out.op.empty()) {
        if (err) *err = "specialscene action missing 'op'";
        return false;
    }
    if (const auto* v = obj.find("file"); v && v->is_str()) out.file = std::get<std::string>(v->v);
    if (const auto* v = obj.find("shader"); v && v->is_str()) out.shader = std::get<std::string>(v->v);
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
        out.opacity = static_cast<uint8_t>(std::lround(std::clamp(std::get<double>(v->v), 0.0, 255.0)));
    }
    if (const auto* v = obj.find("textures"); v && v->is_obj()) {
        for (const auto& [k, val] : std::get<MiniObj>(v->v)) {
            if (val.is_str()) out.textures[k] = std::get<std::string>(val.v);
        }
    }

    auto parse_umap = [&](const MiniVal* uobj) {
        if (!uobj || !uobj->is_obj()) return;
        for (const auto& [k, val] : std::get<MiniObj>(uobj->v)) {
            if (val.is_num()) {
                out.floats[k] = static_cast<float>(std::get<double>(val.v));
            } else if (val.is_arr()) {
                const auto& a = std::get<MiniArr>(val.v);
                if (a.size() == 2 && a[0].is_num() && a[1].is_num()) {
                    out.vec2s[k] = {static_cast<float>(std::get<double>(a[0].v)),
                                    static_cast<float>(std::get<double>(a[1].v))};
                } else if (a.size() == 4 && a[0].is_num() && a[1].is_num() &&
                           a[2].is_num() && a[3].is_num()) {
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
    parse_umap(obj.find("uniforms"));
    parse_umap(obj.find("floats"));
    parse_umap(obj.find("vec2s"));
    parse_umap(obj.find("vec4s"));

    for (const char* field : {"title", "artist", "difficulty_text", "jacket", "uniform", "arg"}) {
        if (const auto* v = obj.find(field); v && v->is_str()) {
            out.strings[field] = std::get<std::string>(v->v);
        }
    }
    if (const auto* v = obj.find("value")) {
        auto uit = out.strings.find("uniform");
        const bool has_uname = (uit != out.strings.end() && !uit->second.empty());
        const std::string& target_key = has_uname ? uit->second : std::string("value");
        if (v->is_num()) {
            out.floats[target_key] = static_cast<float>(std::get<double>(v->v));
        } else if (has_uname && v->is_arr()) {
            const auto& a = std::get<MiniArr>(v->v);
            if (a.size() == 2 && a[0].is_num() && a[1].is_num()) {
                out.vec2s[target_key] = {static_cast<float>(std::get<double>(a[0].v)),
                                         static_cast<float>(std::get<double>(a[1].v))};
            } else if (a.size() == 4 && a[0].is_num() && a[1].is_num() &&
                       a[2].is_num() && a[3].is_num()) {
                out.vec4s[target_key] = {static_cast<float>(std::get<double>(a[0].v)),
                                         static_cast<float>(std::get<double>(a[1].v)),
                                         static_cast<float>(std::get<double>(a[2].v)),
                                         static_cast<float>(std::get<double>(a[3].v))};
            }
        } else if (has_uname && v->is_str()) {
            out.textures[target_key] = std::get<std::string>(v->v);
        }
    }
    return true;
}

} // namespace

ScLegacySpecialSceneAdapter::~ScLegacySpecialSceneAdapter() {
    end_song();
}

void ScLegacySpecialSceneAdapter::bind_host_apis(const ArkModContext* ctx,
                                                 const ArkGameplayVisualsAPI* visuals_api,
                                                 const ArkGraphicsMediaAPI* media_api,
                                                 const ArkGraphicsPostAPI* post_api) noexcept {
    ctx_ = ctx;
    visuals_api_ = visuals_api;
    media_api_ = media_api;
    post_api_ = post_api;
}

void ScLegacySpecialSceneAdapter::set_action_observer(ActionObserver observer) {
    observer_ = std::move(observer);
}

std::optional<std::string> ScLegacySpecialSceneAdapter::sanitize_resource_path(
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
    if (raw_path.front() == '/' || raw_path.front() == '\\' ||
        (raw_path.size() >= 2 && raw_path[1] == ':')) {
        if (out_error) *out_error = "Absolute paths are forbidden in specialscene resources";
        return std::nullopt;
    }
    const bool song_local = (raw_path.rfind("./", 0) == 0 || raw_path.rfind(".\\", 0) == 0);
    std::string_view stripped = song_local ? raw_path.substr(2) : raw_path;
    auto norm = normalize_relative_path(stripped);
    if (!norm) {
        if (out_error) *out_error = "Invalid or traversing resource path";
        return std::nullopt;
    }
    if (has_forbidden_extension(*norm)) {
        if (out_error) *out_error = "Forbidden executable extension in specialscene resource";
        return std::nullopt;
    }
    if (song_local) {
        return "songs/" + std::string(song_id) + "/" + *norm;
    }
    return *norm;
}

bool ScLegacySpecialSceneAdapter::parse_v1_json(std::string_view song_id,
                                                std::string_view json_text,
                                                LegacySpecialSceneSpec& out_spec,
                                                std::string* out_error) {
    if (!is_valid_song_id(song_id)) {
        if (out_error) *out_error = "Invalid song_id";
        return false;
    }
    MiniVal root;
    MiniParser parser(json_text);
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

    LegacySpecialSceneSpec spec;
    spec.song_id = std::string(song_id);

    auto sanitize_action = [&](LegacySpecialSceneAction& act) -> bool {
        if (!act.file.empty()) {
            auto s = sanitize_resource_path(song_id, act.file, out_error);
            if (!s) return false;
            act.file = std::move(*s);
        }
        if (!act.shader.empty()) {
            auto s = sanitize_resource_path(song_id, act.shader, out_error);
            if (!s) return false;
            act.shader = std::move(*s);
        }
        for (auto& [u, p] : act.textures) {
            auto s = sanitize_resource_path(song_id, p, out_error);
            if (!s) return false;
            p = std::move(*s);
        }
        return true;
    };

    if (const auto* setup = root.find("on_setup"); setup && setup->is_arr()) {
        for (const auto& item : std::get<MiniArr>(setup->v)) {
            LegacySpecialSceneAction act;
            if (!parse_action_obj(item, act, out_error) || !sanitize_action(act)) return false;
            spec.on_setup.push_back(std::move(act));
        }
    }
    if (const auto* events = root.find("events"); events && events->is_arr()) {
        for (const auto& ev_val : std::get<MiniArr>(events->v)) {
            if (!ev_val.is_obj()) {
                if (out_error) *out_error = "specialscene event must be an object";
                return false;
            }
            LegacySpecialSceneEvent ev{};
            if (const auto* t = ev_val.find("at_ms"); t && t->is_num()) {
                ev.at_ms = static_cast<int32_t>(std::get<double>(t->v));
            } else if (const auto* t2 = ev_val.find("time_ms"); t2 && t2->is_num()) {
                ev.at_ms = static_cast<int32_t>(std::get<double>(t2->v));
            }
            if (const auto* acts = ev_val.find("actions"); acts && acts->is_arr()) {
                for (const auto& a : std::get<MiniArr>(acts->v)) {
                    LegacySpecialSceneAction act;
                    if (!parse_action_obj(a, act, out_error) || !sanitize_action(act)) return false;
                    ev.actions.push_back(std::move(act));
                }
            } else if (ev_val.find("op") != nullptr) {
                LegacySpecialSceneAction act;
                if (!parse_action_obj(ev_val, act, out_error) || !sanitize_action(act)) return false;
                ev.actions.push_back(std::move(act));
            }
            spec.events.push_back(std::move(ev));
        }
    }

    std::stable_sort(spec.events.begin(), spec.events.end(),
                     [](const LegacySpecialSceneEvent& a, const LegacySpecialSceneEvent& b) {
                         return a.at_ms < b.at_ms;
                     });
    out_spec = std::move(spec);
    return true;
}

bool ScLegacySpecialSceneAdapter::load_json(std::string_view song_id,
                                            std::string_view json_text,
                                            std::string* out_error) {
    LegacySpecialSceneSpec spec;
    if (!parse_v1_json(song_id, json_text, spec, out_error)) return false;
    specs_.insert_or_assign(std::string(song_id), std::move(spec));
    return true;
}

bool ScLegacySpecialSceneAdapter::has_song(std::string_view song_id) const {
    return specs_.contains(std::string(song_id));
}

void ScLegacySpecialSceneAdapter::apply_visual_target_visibility(ArkNativeVisualTargetId target_id,
                                                                 const char* name,
                                                                 bool visible) {
    if (!ctx_ || !visuals_api_ ||
        !ARK_API_HAS_FIELD(visuals_api_, ArkGameplayVisualsAPI, attach_native_visual_target) ||
        !visuals_api_->attach_native_visual_target || !visuals_api_->apply_native_target_state) {
        return;
    }
    ArkNativeVisualTargetHandle h{};
    h.struct_size = static_cast<uint32_t>(sizeof(h));
    if (visuals_api_->attach_native_visual_target(ctx_, target_id, name, 0u, &h) == ARK_GAMEPLAY_VISUALS_OK) {
        has_attached_visual_targets_ = true;
        ArkNativeTargetState st{};
        st.struct_size = static_cast<uint32_t>(sizeof(st));
        st.state_mask = ARK_VISUAL_TARGET_STATE_VISIBLE;
        st.visible = visible ? 1u : 0u;
        (void)visuals_api_->apply_native_target_state(ctx_, &h, &st);
    }
}

void ScLegacySpecialSceneAdapter::reset_runtime_state_to_baseline(bool emit_cleanup_actions) {
    const std::string sid = state_.song_id;
    const bool had_shader = !state_.active_screen_shader.empty();
    const bool had_video = !state_.active_video_file.empty() || active_video_handle_.node_handle != 0;

    if (had_shader && media_api_ && media_api_->clear_screen_shader) {
        (void)media_api_->clear_screen_shader();
    }
    if (had_video && ctx_ && visuals_api_ &&
        ARK_API_HAS_FIELD(visuals_api_, ArkGameplayVisualsAPI, release_video_background) &&
        visuals_api_->release_video_background) {
        (void)visuals_api_->release_video_background(ctx_, &active_video_handle_);
    }
    active_video_handle_ = {};

    if (has_attached_visual_targets_ && ctx_ && visuals_api_ &&
        ARK_API_HAS_FIELD(visuals_api_, ArkGameplayVisualsAPI, release_native_visual_targets) &&
        visuals_api_->release_native_visual_targets) {
        (void)visuals_api_->release_native_visual_targets(ctx_);
        has_attached_visual_targets_ = false;
    }

    if (emit_cleanup_actions && media_api_) {
        if (!state_.track_display_visible && media_api_->set_track_display) {
            (void)media_api_->set_track_display(true);
        }
        if (state_.song_info_masked && media_api_->mask_song_info) {
            (void)media_api_->mask_song_info(false);
        }
    }

    if (emit_cleanup_actions && observer_ && had_shader) {
        LegacySpecialSceneAction clr{};
        clr.op = "clear_screen_shader";
        observer_(sid, clr);
    }

    state_.hud_visible = true;
    state_.health_visible = true;
    state_.track_visible = true;
    state_.track_display_visible = true;
    state_.jacket_visible = true;
    state_.song_info_masked = false;
    state_.background_file.clear();
    state_.active_screen_shader.clear();
    state_.active_video_file.clear();
    state_.shader_floats.clear();
    state_.shader_vec2s.clear();
    state_.shader_vec4s.clear();
    state_.shader_textures.clear();
}

void ScLegacySpecialSceneAdapter::execute_action(std::string_view song_id,
                                                 const LegacySpecialSceneAction& act) {
    ++state_.applied_action_count;

    if (act.op == "set_background") {
        state_.background_file = act.file;
    } else if (act.op == "set_jacket_visibility") {
        state_.jacket_visible = act.enabled;
        apply_visual_target_visibility(ARK_VISUAL_TARGET_JACKET, "jacket", act.enabled);
    } else if (act.op == "show_hud") {
        state_.hud_visible = act.enabled;
        apply_visual_target_visibility(ARK_VISUAL_TARGET_HUD, "hud", act.enabled);
    } else if (act.op == "show_health") {
        state_.health_visible = act.enabled;
        apply_visual_target_visibility(ARK_VISUAL_TARGET_HP_BAR, "hp", act.enabled);
    } else if (act.op == "show_track") {
        state_.track_visible = act.enabled;
        apply_visual_target_visibility(ARK_VISUAL_TARGET_TRACK, "track", act.enabled);
    } else if (act.op == "set_track_display") {
        state_.track_display_visible = act.enabled;
        if (media_api_ && media_api_->set_track_display) (void)media_api_->set_track_display(act.enabled);
    } else if (act.op == "mask_song_info") {
        state_.song_info_masked = act.enabled;
        if (media_api_ && media_api_->mask_song_info) (void)media_api_->mask_song_info(act.enabled);
    } else if (act.op == "shader_filter" || act.op == "screen_shader") {
        const std::string key = !act.key.empty() ? act.key : act.shader;
        state_.active_screen_shader = key;
        const bool is_screen_target = act.target.empty() || act.target == "screen";
        ArkNativeVisualTargetHandle tgt_h{};
        bool resolved_handle = false;
        if (!is_screen_target && ctx_ && visuals_api_ && visuals_api_->resolve_native_visual_target) {
            tgt_h.struct_size = static_cast<uint32_t>(sizeof(tgt_h));
            resolved_handle = (visuals_api_->resolve_native_visual_target(
                                   ctx_, ARK_VISUAL_TARGET_NONE, act.target.c_str(), &tgt_h) ==
                               ARK_GAMEPLAY_VISUALS_OK);
        }
        if (media_api_) {
            const bool inline_glsl = (act.shader.find("gl_FragColor") != std::string::npos) ||
                                     (act.shader.find("void main") != std::string::npos);
            if (inline_glsl && media_api_->compile_shader_source) {
                (void)media_api_->compile_shader_source(key.c_str(), act.shader.c_str());
            }
            if (is_screen_target && !key.empty() && media_api_->apply_screen_shader) {
                (void)media_api_->apply_screen_shader(key.c_str());
            } else if (!is_screen_target && resolved_handle && !key.empty() &&
                       ARK_API_HAS_FIELD(media_api_, ArkGraphicsMediaAPI, apply_shader_to_handle) &&
                       media_api_->apply_shader_to_handle) {
                (void)media_api_->apply_shader_to_handle(tgt_h.node_handle, key.c_str());
            }
        }
        const std::string prefix = is_screen_target ? "" : (act.target + ":");
        for (const auto& [u, v] : act.floats) {
            state_.shader_floats[prefix + u] = v;
            if (prefix.empty() && media_api_ && media_api_->set_screen_uniform_float) {
                (void)media_api_->set_screen_uniform_float(u.c_str(), v);
            } else if (resolved_handle && post_api_ && post_api_->set_handle_uniform_float) {
                (void)post_api_->set_handle_uniform_float(ctx_, tgt_h.node_handle, u.c_str(), v);
            }
        }
        for (const auto& [u, v] : act.vec2s) {
            state_.shader_vec2s[prefix + u] = v;
            if (prefix.empty() && media_api_ && media_api_->set_screen_uniform_vec2) {
                (void)media_api_->set_screen_uniform_vec2(u.c_str(), v[0], v[1]);
            } else if (resolved_handle && post_api_ && post_api_->set_handle_uniform_vec2) {
                (void)post_api_->set_handle_uniform_vec2(ctx_, tgt_h.node_handle, u.c_str(), v[0], v[1]);
            }
        }
        for (const auto& [u, v] : act.vec4s) {
            state_.shader_vec4s[prefix + u] = v;
            if (prefix.empty() && media_api_ && media_api_->set_screen_uniform_vec4) {
                (void)media_api_->set_screen_uniform_vec4(u.c_str(), v[0], v[1], v[2], v[3]);
            } else if (resolved_handle && post_api_ && post_api_->set_handle_uniform_vec4) {
                (void)post_api_->set_handle_uniform_vec4(ctx_, tgt_h.node_handle, u.c_str(), v[0], v[1], v[2], v[3]);
            }
        }
        for (const auto& [u, p] : act.textures) {
            state_.shader_textures[prefix + u] = p;
            if (prefix.empty() && media_api_ && media_api_->set_screen_uniform_texture) {
                (void)media_api_->set_screen_uniform_texture(u.c_str(), p.c_str());
            } else if (resolved_handle && post_api_ && post_api_->set_handle_uniform_texture) {
                (void)post_api_->set_handle_uniform_texture(ctx_, tgt_h.node_handle, u.c_str(), p.c_str());
            }
        }
    } else if (act.op == "clear_screen_shader") {
        state_.active_screen_shader.clear();
        state_.shader_floats.clear();
        state_.shader_vec2s.clear();
        state_.shader_vec4s.clear();
        state_.shader_textures.clear();
        if (media_api_ && media_api_->clear_screen_shader) {
            (void)media_api_->clear_screen_shader();
        }
    } else if (act.op == "set_shader_uniform") {
        const std::string prefix = (act.target.empty() || act.target == "screen") ? "" : (act.target + ":");
        ArkNativeVisualTargetHandle tgt_h{};
        bool resolved_handle = false;
        if (!prefix.empty() && ctx_ && visuals_api_ && visuals_api_->resolve_native_visual_target) {
            tgt_h.struct_size = static_cast<uint32_t>(sizeof(tgt_h));
            resolved_handle = (visuals_api_->resolve_native_visual_target(
                                   ctx_, ARK_VISUAL_TARGET_NONE, act.target.c_str(), &tgt_h) ==
                               ARK_GAMEPLAY_VISUALS_OK);
        }
        for (const auto& [u, v] : act.floats) {
            state_.shader_floats[prefix + u] = v;
            if (prefix.empty() && media_api_ && media_api_->set_screen_uniform_float) {
                (void)media_api_->set_screen_uniform_float(u.c_str(), v);
            } else if (resolved_handle && post_api_ && post_api_->set_handle_uniform_float) {
                (void)post_api_->set_handle_uniform_float(ctx_, tgt_h.node_handle, u.c_str(), v);
            }
        }
        for (const auto& [u, v] : act.vec2s) {
            state_.shader_vec2s[prefix + u] = v;
            if (prefix.empty() && media_api_ && media_api_->set_screen_uniform_vec2) {
                (void)media_api_->set_screen_uniform_vec2(u.c_str(), v[0], v[1]);
            } else if (resolved_handle && post_api_ && post_api_->set_handle_uniform_vec2) {
                (void)post_api_->set_handle_uniform_vec2(ctx_, tgt_h.node_handle, u.c_str(), v[0], v[1]);
            }
        }
        for (const auto& [u, v] : act.vec4s) {
            state_.shader_vec4s[prefix + u] = v;
            if (prefix.empty() && media_api_ && media_api_->set_screen_uniform_vec4) {
                (void)media_api_->set_screen_uniform_vec4(u.c_str(), v[0], v[1], v[2], v[3]);
            } else if (resolved_handle && post_api_ && post_api_->set_handle_uniform_vec4) {
                (void)post_api_->set_handle_uniform_vec4(ctx_, tgt_h.node_handle, u.c_str(), v[0], v[1], v[2], v[3]);
            }
        }
        for (const auto& [u, p] : act.textures) {
            state_.shader_textures[prefix + u] = p;
            if (prefix.empty() && media_api_ && media_api_->set_screen_uniform_texture) {
                (void)media_api_->set_screen_uniform_texture(u.c_str(), p.c_str());
            } else if (resolved_handle && post_api_ && post_api_->set_handle_uniform_texture) {
                (void)post_api_->set_handle_uniform_texture(ctx_, tgt_h.node_handle, u.c_str(), p.c_str());
            }
        }
    } else if (act.op == "play_video" && !act.file.empty()) {
        state_.active_video_file = act.file;
        if (ctx_ && visuals_api_ &&
            ARK_API_HAS_FIELD(visuals_api_, ArkGameplayVisualsAPI, attach_video_background) &&
            visuals_api_->attach_video_background) {
            ArkNativeVisualTargetHandle vh{};
            vh.struct_size = static_cast<uint32_t>(sizeof(vh));
            if (visuals_api_->attach_video_background(ctx_, act.file.c_str(), act.offset_ms, &vh) ==
                ARK_GAMEPLAY_VISUALS_OK) {
                active_video_handle_ = vh;
            }
        } else if (media_api_ && media_api_->play_video) {
            (void)media_api_->play_video(act.file.c_str(), act.offset_ms);
        }
    }

    if (observer_) {
        observer_(song_id, act);
    }
}

bool ScLegacySpecialSceneAdapter::begin_song(std::string_view song_id) {
    end_song();
    auto it = specs_.find(std::string(song_id));
    if (it == specs_.end()) return false;

    state_.active = true;
    state_.song_id = it->first;
    last_time_ms_ = std::numeric_limits<int32_t>::min();
    for (const auto& act : it->second.on_setup) {
        execute_action(state_.song_id, act);
    }
    return true;
}

size_t ScLegacySpecialSceneAdapter::tick_song(int32_t cur_ms) {
    if (!state_.active) return 0u;
    auto it = specs_.find(state_.song_id);
    if (it == specs_.end()) return 0u;
    const auto& spec = it->second;

    size_t fired = 0;
    if (last_time_ms_ != std::numeric_limits<int32_t>::min() && cur_ms < last_time_ms_) {
        // Exact deterministic rewind rebuild: restore clean baseline, then replay on_setup + events <= cur_ms!
        ++state_.rewind_rebuild_count;
        reset_runtime_state_to_baseline(/*emit_cleanup_actions=*/true);
        for (const auto& act : spec.on_setup) {
            execute_action(spec.song_id, act);
            ++fired;
        }
        for (const auto& ev : spec.events) {
            if (ev.at_ms <= cur_ms) {
                for (const auto& act : ev.actions) {
                    execute_action(spec.song_id, act);
                    ++fired;
                }
            }
        }
        last_time_ms_ = cur_ms;
        return fired;
    }

    const int32_t prev_ms = last_time_ms_;
    last_time_ms_ = cur_ms;
    for (const auto& ev : spec.events) {
        if (ev.at_ms > prev_ms && ev.at_ms <= cur_ms) {
            for (const auto& act : ev.actions) {
                execute_action(spec.song_id, act);
                ++fired;
            }
        }
    }
    return fired;
}

void ScLegacySpecialSceneAdapter::end_song() {
    if (!state_.active) return;
    ++state_.cleanup_count;
    reset_runtime_state_to_baseline(/*emit_cleanup_actions=*/true);
    state_.active = false;
    state_.song_id.clear();
    last_time_ms_ = std::numeric_limits<int32_t>::min();
}

void ScLegacySpecialSceneAdapter::clear_all() {
    end_song();
    specs_.clear();
}

} // namespace ark_scenecontrol_ext
