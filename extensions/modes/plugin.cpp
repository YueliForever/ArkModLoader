/**
 * Standalone First-Party Extended Modes Extension (`ark.modes`).
 *
 * Compiles strictly against `sdk/c_api/` ONLY with zero links to any internal
 * ArkModLoader library. Exports ONLY the three frozen plugin entry symbols:
 * `ark_mod_min_api_version`, `ark_mod_init`, `ark_mod_shutdown`.
 */

#include "modes_engine.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iomanip>
#include <limits>
#include <sstream>
#include <unordered_set>

namespace ark_modes_ext {
namespace {

constexpr uint32_t kAccessTierStandard = 0u;
constexpr uint32_t kAccessTierOfflineNotSaved = 1u;
constexpr uint8_t kNoteKindArc = 2u;
constexpr uint8_t kNoteKindArcTap = 3u;
constexpr float kLaneFarZ = -8700.0f;
constexpr const char* kCallbackOwnerId = "ark.modes";
constexpr const char* kPresentationPoint = "ark:modes.course_presentation";

std::atomic<StandaloneModesExtension*> g_ext{nullptr};
std::unique_ptr<StandaloneModesExtension> g_owned_ext;

bool fail(std::string* out_error, std::string_view msg) {
    if (out_error) *out_error = std::string(msg);
    return false;
}

bool is_safe_id(std::string_view id) noexcept {
    if (id.empty() || id.size() > 120) return false;
    for (unsigned char c : id) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                        (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.' || c == ':';
        if (!ok) return false;
    }
    return true;
}

uint64_t splitmix64(uint64_t& x) noexcept {
    uint64_t z = (x += 0x9e3779b97f4a7c15ULL);
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
    return z ^ (z >> 31);
}

uint64_t hash_fnv1a64(std::string_view s) noexcept {
    uint64_t h = 14695981039346656037ULL;
    for (unsigned char c : s) {
        h ^= static_cast<uint64_t>(c);
        h *= 1099511628211ULL;
    }
    return h;
}

int64_t now_unix_sec() noexcept {
    using namespace std::chrono;
    return duration_cast<seconds>(system_clock::now().time_since_epoch()).count();
}

float parse_finite_float(std::string_view s, float fallback) noexcept {
    if (s.empty()) return fallback;
    std::string tmp(s);
    char* end = nullptr;
    const float v = std::strtof(tmp.c_str(), &end);
    if (end == tmp.c_str() || !std::isfinite(v)) return fallback;
    return v;
}

int32_t parse_i32(std::string_view s, int32_t fallback) noexcept {
    if (s.empty()) return fallback;
    std::string tmp(s);
    char* end = nullptr;
    const long v = std::strtol(tmp.c_str(), &end, 10);
    if (end == tmp.c_str()) return fallback;
    return static_cast<int32_t>(v);
}

std::string storage_key_for_course(std::string_view course_id) {
    return "course." + std::string(course_id);
}

std::string setting_id_for_modifier(std::string_view modifier_id) {
    std::string out = "modes.mod.";
    for (char c : modifier_id) {
        out.push_back((c == ':') ? '.' : c);
    }
    return out;
}

/* ---------- AFF Chart Modifier Preprocessor (Mirror / Random / S-Random) ---------- */

bool is_ident_char(char c) noexcept {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
           (c >= '0' && c <= '9') || c == '_';
}

bool is_ws_char(char c) noexcept {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

std::string format_aff_float(float v) {
    if (!std::isfinite(v)) return "0.00";
    if (std::fabs(v) < 1e-5f) v = 0.0f;
    char buf[48]{};
    const float scaled100 = v * 100.0f;
    const bool exact_2dp = std::fabs(scaled100 - std::round(scaled100)) < 1e-3f;
    const int n = std::snprintf(buf, sizeof(buf), exact_2dp ? "%.2f" : "%.4f", static_cast<double>(v));
    if (n <= 0) return "0.00";
    for (int i = 0; i < n; ++i) {
        if (buf[i] == ',') buf[i] = '.';
    }
    return std::string(buf, static_cast<size_t>(n));
}

struct AffTokenSpan {
    size_t pos = 0;
    size_t len = 0;
    [[nodiscard]] std::string_view slice(std::string_view src) const noexcept {
        return (pos <= src.size() && pos + len <= src.size()) ? src.substr(pos, len) : std::string_view{};
    }
};

struct AffBytePatch {
    size_t pos = 0;
    size_t len = 0;
    std::string replacement;
};

struct AffGroundNoteSpan {
    int32_t start_ms = 0;
    int32_t end_ms = 0;
    size_t lane_pos = 0;
    size_t lane_len = 0;
    size_t orig_order = 0;
    int32_t lane_int = -1;
    float lane_float = 0.0f;
    bool is_int = false;
};

bool parse_strict_i32(std::string_view sv, int32_t& out) noexcept {
    if (sv.empty()) return false;
    std::string tmp(sv);
    char* end = nullptr;
    const long v = std::strtol(tmp.c_str(), &end, 10);
    if (end != tmp.c_str() + tmp.size()) return false;
    out = static_cast<int32_t>(v);
    return true;
}

bool parse_strict_f32(std::string_view sv, float& out) noexcept {
    if (sv.empty()) return false;
    std::string tmp(sv);
    char* end = nullptr;
    const float v = std::strtof(tmp.c_str(), &end);
    if (end != tmp.c_str() + tmp.size() || !std::isfinite(v)) return false;
    out = v;
    return true;
}

/* Parses balanced `(...)` argument list starting at `open_paren`, splitting top-level comma args. */
bool parse_paren_args(std::string_view src,
                      size_t open_paren,
                      std::vector<AffTokenSpan>& out_args,
                      size_t& out_after_close) {
    out_args.clear();
    if (open_paren >= src.size() || src[open_paren] != '(') return false;
    size_t i = open_paren + 1;
    int depth = 1;
    size_t tok_start = i;
    auto flush_arg = [&](size_t end_pos) {
        size_t s = tok_start;
        size_t e = end_pos;
        while (s < e && is_ws_char(src[s])) ++s;
        while (e > s && is_ws_char(src[e - 1])) --e;
        out_args.push_back(AffTokenSpan{s, e - s});
    };
    while (i < src.size()) {
        const char c = src[i];
        if (c == '(') {
            ++depth;
        } else if (c == ')') {
            --depth;
            if (depth == 0) {
                flush_arg(i);
                out_after_close = i + 1;
                return true;
            }
        } else if (c == ',' && depth == 1) {
            flush_arg(i);
            tok_start = i + 1;
        }
        ++i;
    }
    return false;
}

std::optional<std::string> transform_aff_for_modifiers(std::string_view aff,
                                                       bool want_mirror,
                                                       bool want_random,
                                                       bool want_s_random) {
    if (aff.empty() || (!want_mirror && !want_random && !want_s_random)) return std::nullopt;

    // Locate the `-` header/body separator line.
    size_t body_pos = 0;
    bool found_sep = false;
    size_t line_start = 0;
    while (line_start < aff.size()) {
        size_t nl = aff.find('\n', line_start);
        const size_t line_end = (nl == std::string_view::npos) ? aff.size() : nl;
        size_t s = line_start;
        size_t e = line_end;
        while (s < e && is_ws_char(aff[s])) ++s;
        while (e > s && is_ws_char(aff[e - 1])) --e;
        if (e - s == 1 && aff[s] == '-') {
            body_pos = (nl == std::string_view::npos) ? aff.size() : (nl + 1);
            found_sep = true;
            break;
        }
        if (nl == std::string_view::npos) break;
        line_start = nl + 1;
    }
    if (!found_sep || body_pos >= aff.size()) return std::nullopt;

    std::vector<AffGroundNoteSpan> ground_notes;
    std::vector<AffBytePatch> patches;
    std::vector<AffTokenSpan> args;
    size_t i = body_pos;
    size_t order_counter = 0;

    while (i < aff.size()) {
        const char c = aff[i];
        if (is_ws_char(c) || c == ';' || c == '{' || c == '}' || c == '[' || c == ']' || c == ',') {
            ++i;
            continue;
        }
        if (c == '/' && i + 1 < aff.size() && aff[i + 1] == '/') {
            const size_t nl = aff.find('\n', i + 2);
            i = (nl == std::string_view::npos) ? aff.size() : (nl + 1);
            continue;
        }
        if (c == '(') {
            size_t after = i + 1;
            if (parse_paren_args(aff, i, args, after) && args.size() == 2) {
                int32_t t_ms = 0;
                int32_t lane_i = -1;
                float lane_f = 0.0f;
                const std::string_view lane_sv = args[1].slice(aff);
                if (parse_strict_i32(args[0].slice(aff), t_ms)) {
                    if (parse_strict_i32(lane_sv, lane_i)) {
                        ground_notes.push_back(AffGroundNoteSpan{
                            t_ms, t_ms, args[1].pos, args[1].len, order_counter++, lane_i,
                            static_cast<float>(lane_i), true});
                    } else if (parse_strict_f32(lane_sv, lane_f)) {
                        ground_notes.push_back(AffGroundNoteSpan{
                            t_ms, t_ms, args[1].pos, args[1].len, order_counter++, -1, lane_f, false});
                    }
                }
            }
            i = after;
            continue;
        }
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_') {
            const size_t kw_start = i;
            while (i < aff.size() && is_ident_char(aff[i])) ++i;
            const std::string_view kw = aff.substr(kw_start, i - kw_start);
            while (i < aff.size() && (aff[i] == ' ' || aff[i] == '\t')) ++i;
            if (i < aff.size() && aff[i] == '(') {
                size_t after = i + 1;
                if (parse_paren_args(aff, i, args, after)) {
                    if (kw == "hold" && args.size() == 3) {
                        int32_t t1 = 0, t2 = 0, lane_i = -1;
                        float lane_f = 0.0f;
                        const std::string_view lane_sv = args[2].slice(aff);
                        if (parse_strict_i32(args[0].slice(aff), t1) &&
                            parse_strict_i32(args[1].slice(aff), t2)) {
                            if (parse_strict_i32(lane_sv, lane_i)) {
                                ground_notes.push_back(AffGroundNoteSpan{
                                    t1, std::max(t1, t2), args[2].pos, args[2].len, order_counter++,
                                    lane_i, static_cast<float>(lane_i), true});
                            } else if (parse_strict_f32(lane_sv, lane_f)) {
                                ground_notes.push_back(AffGroundNoteSpan{
                                    t1, std::max(t1, t2), args[2].pos, args[2].len, order_counter++,
                                    -1, lane_f, false});
                            }
                        }
                    } else if (want_mirror && kw == "arc" && args.size() >= 10) {
                        float x1 = 0.0f, x2 = 0.0f;
                        int32_t color = 0;
                        if (parse_strict_f32(args[2].slice(aff), x1) &&
                            parse_strict_f32(args[3].slice(aff), x2)) {
                            patches.push_back(AffBytePatch{args[2].pos, args[2].len, format_aff_float(1.0f - x1)});
                            patches.push_back(AffBytePatch{args[3].pos, args[3].len, format_aff_float(1.0f - x2)});
                        }
                        const std::string_view sky = args[9].slice(aff);
                        const bool is_solid = (sky == "false" || sky == "0");
                        if (is_solid && parse_strict_i32(args[7].slice(aff), color) &&
                            (color == 0 || color == 1)) {
                            patches.push_back(AffBytePatch{args[7].pos, args[7].len, color == 0 ? "1" : "0"});
                        }
                    } else if (want_mirror && kw == "flick" && args.size() >= 5) {
                        float x = 0.0f, vx = 0.0f;
                        if (parse_strict_f32(args[1].slice(aff), x)) {
                            patches.push_back(AffBytePatch{args[1].pos, args[1].len, format_aff_float(1.0f - x)});
                        }
                        if (parse_strict_f32(args[3].slice(aff), vx)) {
                            patches.push_back(AffBytePatch{args[3].pos, args[3].len, format_aff_float(-vx)});
                        }
                    }
                }
                i = after;
                continue;
            }
            continue;
        }
        ++i;
    }

    if (want_mirror) {
        for (const auto& g : ground_notes) {
            if (g.is_int && g.lane_int >= 0 && g.lane_int <= 5) {
                patches.push_back(AffBytePatch{g.lane_pos, g.lane_len, std::to_string(5 - g.lane_int)});
            } else if (!g.is_int) {
                patches.push_back(AffBytePatch{g.lane_pos, g.lane_len, format_aff_float(5.0f - g.lane_float)});
            }
        }
    } else if (want_random) {
        // Pick deterministically from the 23 non-identity permutations of lanes {1, 2, 3, 4}.
        std::array<int32_t, 4> p{1, 2, 3, 4};
        std::vector<std::array<int32_t, 4>> perms;
        perms.reserve(23);
        while (std::next_permutation(p.begin(), p.end())) {
            perms.push_back(p);
        }
        const auto& chosen = perms[static_cast<size_t>(hash_fnv1a64(aff) % perms.size())];
        for (const auto& g : ground_notes) {
            if (g.is_int && g.lane_int >= 1 && g.lane_int <= 4) {
                patches.push_back(AffBytePatch{
                    g.lane_pos, g.lane_len, std::to_string(chosen[static_cast<size_t>(g.lane_int - 1)])});
            }
        }
    } else if (want_s_random) {
        std::vector<size_t> idxs;
        idxs.reserve(ground_notes.size());
        for (size_t k = 0; k < ground_notes.size(); ++k) {
            if (ground_notes[k].is_int && ground_notes[k].lane_int >= 1 && ground_notes[k].lane_int <= 4) {
                idxs.push_back(k);
            }
        }
        std::sort(idxs.begin(), idxs.end(), [&](size_t a, size_t b) {
            const auto& na = ground_notes[a];
            const auto& nb = ground_notes[b];
            if (na.start_ms != nb.start_ms) return na.start_ms < nb.start_ms;
            if (na.end_ms != nb.end_ms) return na.end_ms < nb.end_ms;
            return na.orig_order < nb.orig_order;
        });

        uint64_t rng = hash_fnv1a64(aff) ^ 0x5352414E444F4D55ULL;
        std::array<int32_t, 4> busy_until{-1000000, -1000000, -1000000, -1000000};
        size_t pos = 0;
        while (pos < idxs.size()) {
            const int32_t chord_t = ground_notes[idxs[pos]].start_ms;
            size_t end_grp = pos + 1;
            while (end_grp < idxs.size() && (ground_notes[idxs[end_grp]].start_ms - chord_t) <= 2) {
                ++end_grp;
            }
            uint8_t used_mask = 0;
            for (size_t k = pos; k < end_grp; ++k) {
                const auto& n = ground_notes[idxs[k]];
                std::vector<int32_t> tier1;
                std::vector<int32_t> tier2;
                std::vector<int32_t> tier3;
                int32_t min_busy = std::numeric_limits<int32_t>::max();
                for (int32_t l = 0; l < 4; ++l) {
                    if ((used_mask & (1u << l)) != 0) continue;
                    if (n.start_ms >= busy_until[static_cast<size_t>(l)] + 160) {
                        tier1.push_back(l);
                    } else if (n.start_ms >= busy_until[static_cast<size_t>(l)] + 20) {
                        tier2.push_back(l);
                    }
                    min_busy = std::min(min_busy, busy_until[static_cast<size_t>(l)]);
                }
                for (int32_t l = 0; l < 4; ++l) {
                    if ((used_mask & (1u << l)) == 0 && busy_until[static_cast<size_t>(l)] == min_busy) {
                        tier3.push_back(l);
                    }
                }
                const auto& pool = !tier1.empty() ? tier1 : (!tier2.empty() ? tier2 : tier3);
                int32_t lane0 = n.lane_int - 1;
                if (!pool.empty()) {
                    lane0 = pool[static_cast<size_t>(splitmix64(rng) % pool.size())];
                }
                used_mask |= static_cast<uint8_t>(1u << lane0);
                busy_until[static_cast<size_t>(lane0)] =
                    std::max(busy_until[static_cast<size_t>(lane0)], n.end_ms);
                patches.push_back(AffBytePatch{n.lane_pos, n.lane_len, std::to_string(lane0 + 1)});
            }
            pos = end_grp;
        }
    }

    if (patches.empty()) return std::nullopt;
    std::sort(patches.begin(), patches.end(), [](const AffBytePatch& a, const AffBytePatch& b) {
        return a.pos < b.pos;
    });

    std::string out;
    out.reserve(aff.size() + patches.size() * 4);
    size_t cursor = 0;
    for (const auto& p : patches) {
        if (p.pos < cursor || p.pos + p.len > aff.size()) continue;
        out.append(aff.data() + cursor, p.pos - cursor);
        out.append(p.replacement);
        cursor = p.pos + p.len;
    }
    out.append(aff.data() + cursor, aff.size() - cursor);
    if (out == aff) return std::nullopt;
    return out;
}

float evaluate_visibility_factor(bool want_sudden,
                                 float cutoff_z,
                                 float fade_start_z,
                                 float fade_end_z,
                                 float z,
                                 uint8_t kind) noexcept {
    if (want_sudden) {
        const float hide_edge = cutoff_z - 150.0f;
        const float show_edge = cutoff_z + 250.0f;
        if (z <= hide_edge) return 0.0f;
        if (z >= show_edge) return 1.0f;
        return std::clamp((z - hide_edge) / (show_edge - hide_edge), 0.0f, 1.0f);
    }
    // Hidden+: notes fade from fade_start_z (more negative) down to fade_end_z (closer to 0).
    const float min_a = (kind == kNoteKindArc) ? 0.20f : 0.0f;
    if (z <= fade_start_z) return 1.0f;
    if (z >= fade_end_z) return min_a;
    const float denom = std::max(1.0f, fade_end_z - fade_start_z);
    const float t = std::clamp((z - fade_start_z) / denom, 0.0f, 1.0f);
    return std::max(min_a, 1.0f - t);
}

void copy_cstr(char* dst, size_t cap, std::string_view src) noexcept {
    if (!dst || cap == 0) return;
    const size_t n = std::min(src.size(), cap - 1);
    if (n > 0) std::memcpy(dst, src.data(), n);
    dst[n] = '\0';
}

// ============================================================================
// C-ABI ModBus Trampolines ("ark:modes" v1.1)
// ============================================================================

bool capi_is_ready(void) {
    return g_ext.load(std::memory_order_acquire) != nullptr;
}

bool capi_is_course_scene_active(void) {
    auto* svc = g_ext.load(std::memory_order_acquire);
    return svc && svc->is_course_scene_active();
}

bool capi_set_modifier_enabled(const char* modifier_id, bool enabled, bool replace_conflicts) {
    auto* svc = g_ext.load(std::memory_order_acquire);
    if (!svc || !modifier_id || !modifier_id[0]) return false;
    return svc->set_modifier_enabled(modifier_id, enabled, replace_conflicts).ok;
}

bool capi_is_modifier_enabled(const char* modifier_id) {
    auto* svc = g_ext.load(std::memory_order_acquire);
    if (!svc || !modifier_id || !modifier_id[0]) return false;
    return svc->is_modifier_enabled(modifier_id);
}

size_t capi_active_modifier_count(void) {
    auto* svc = g_ext.load(std::memory_order_acquire);
    return svc ? svc->active_modifier_ids().size() : 0;
}

bool capi_has_gameplay_affecting_modifiers(void) {
    auto* svc = g_ext.load(std::memory_order_acquire);
    return svc && svc->has_gameplay_affecting_modifiers();
}

bool capi_set_modifier_config(const char* modifier_id, const char* key, const char* value) {
    auto* svc = g_ext.load(std::memory_order_acquire);
    if (!svc || !modifier_id || !key || !value) return false;
    return svc->set_modifier_config(modifier_id, key, value);
}

bool capi_get_modifier_config(const char* modifier_id, const char* key, char* out_buf, size_t out_cap) {
    auto* svc = g_ext.load(std::memory_order_acquire);
    if (!svc || !modifier_id || !key || !out_buf || out_cap == 0) return false;
    const auto v = svc->get_modifier_config(modifier_id, key);
    if (!v) return false;
    copy_cstr(out_buf, out_cap, *v);
    return true;
}

size_t capi_course_count(void) {
    auto* svc = g_ext.load(std::memory_order_acquire);
    return svc ? svc->list_courses().size() : 0;
}

bool capi_start_course(const char* course_id, uint64_t seed) {
    auto* svc = g_ext.load(std::memory_order_acquire);
    if (!svc || !course_id || !course_id[0]) return false;
    return svc->start_course(course_id, seed, true);
}

bool capi_abort_course(void) {
    auto* svc = g_ext.load(std::memory_order_acquire);
    return svc && svc->abort_course("c_abi_abort");
}

bool capi_get_active_course_run(ArkCourseRunSnapshot* out_snapshot) {
    auto* svc = g_ext.load(std::memory_order_acquire);
    if (!svc || !out_snapshot) return false;
    std::memset(out_snapshot, 0, sizeof(*out_snapshot));
    const auto run = svc->active_course_run();
    if (!run) return false;
    out_snapshot->active = run->active;
    out_snapshot->completed = run->completed;
    out_snapshot->failed = run->failed;
    out_snapshot->run_id = run->run_id;
    out_snapshot->stage_index = run->stage_index;
    out_snapshot->stage_count = static_cast<int32_t>(run->resolved_stages.size());
    out_snapshot->current_hp = run->current_hp;
    out_snapshot->total_score = run->total_score;
    out_snapshot->max_combo = run->max_combo;
    out_snapshot->total_max_pure = run->total_max_pure;
    out_snapshot->total_pure = run->total_pure;
    out_snapshot->total_far = run->total_far;
    out_snapshot->total_lost = run->total_lost;
    copy_cstr(out_snapshot->course_id, sizeof(out_snapshot->course_id), run->course_id);
    if (run->stage_index >= 0 && static_cast<size_t>(run->stage_index) < run->resolved_stages.size()) {
        const auto& st = run->resolved_stages[static_cast<size_t>(run->stage_index)];
        copy_cstr(out_snapshot->current_song_id, sizeof(out_snapshot->current_song_id), st.song_id);
        out_snapshot->current_difficulty = st.difficulty;
    }
    return true;
}

void capi_unregister_mod(const char* mod_id) {
    auto* svc = g_ext.load(std::memory_order_acquire);
    if (svc && mod_id && mod_id[0]) svc->unregister_mod(mod_id);
}

void capi_visit_active_modifiers(ArkActiveModifierVisitor visitor, void* user_data) {
    auto* svc = g_ext.load(std::memory_order_acquire);
    if (!svc || !visitor) return;
    for (const auto& id : svc->active_modifier_ids()) {
        visitor(id.c_str(), user_data);
    }
}

const ArkModesAPI kModesApi = {
    ARK_MODES_API_VERSION,
    static_cast<uint32_t>(sizeof(ArkModesAPI)),
    &capi_is_ready,
    &capi_is_course_scene_active,
    &capi_set_modifier_enabled,
    &capi_is_modifier_enabled,
    &capi_active_modifier_count,
    &capi_has_gameplay_affecting_modifiers,
    &capi_set_modifier_config,
    &capi_get_modifier_config,
    &capi_course_count,
    &capi_start_course,
    &capi_abort_course,
    &capi_get_active_course_run,
    &capi_unregister_mod,
    &capi_visit_active_modifiers,
    [](const char* const* ids, size_t count, const ArkReplayModifierConfig* config, size_t config_count) {
        auto* svc = g_ext.load(std::memory_order_acquire);
        return svc && svc->begin_replay_modifiers(ids, count, config, config_count);
    },
    [] {
        if (auto* svc = g_ext.load(std::memory_order_acquire)) svc->end_replay_modifiers();
    },
};

constexpr ArkModMetadata kMetadata{
    "ark.modes",
    "Ark Custom Courses & Composable Modifiers Extension",
    "1.0.0",
    ARK_CAP_HUD_OVERLAY | ARK_CAP_CUSTOM_CHART | ARK_CAP_SONG_SELECT,
    0,
};

} // namespace

StandaloneModesExtension* active_extension() noexcept {
    return g_ext.load(std::memory_order_acquire);
}

// ============================================================================
// Static Helpers
// ============================================================================

std::string StandaloneModesExtension::compute_course_grade(int32_t total_score, int32_t stage_count) {
    const int32_t stages = std::max<int32_t>(1, stage_count);
    const int32_t avg = total_score / stages;
    if (avg >= 9900000) return "EX+";
    if (avg >= 9800000) return "EX";
    if (avg >= 9500000) return "AA";
    if (avg >= 9200000) return "A";
    if (avg >= 8900000) return "B";
    if (avg >= 8600000) return "C";
    return "D";
}

std::string_view StandaloneModesExtension::category_name(ArkModifierCategory cat) noexcept {
    switch (cat) {
        case ARK_MOD_CAT_VISUAL:    return "visual";
        case ARK_MOD_CAT_CHART:     return "chart";
        case ARK_MOD_CAT_TIMING:    return "timing";
        case ARK_MOD_CAT_GAUGE:     return "gauge";
        case ARK_MOD_CAT_ASSIST:    return "assist";
        case ARK_MOD_CAT_CHALLENGE: return "challenge";
    }
    return "challenge";
}

std::optional<ArkModifierCategory> StandaloneModesExtension::parse_category(std::string_view s) noexcept {
    if (s == "visual")    return ARK_MOD_CAT_VISUAL;
    if (s == "chart")     return ARK_MOD_CAT_CHART;
    if (s == "timing")    return ARK_MOD_CAT_TIMING;
    if (s == "gauge")     return ARK_MOD_CAT_GAUGE;
    if (s == "assist")    return ARK_MOD_CAT_ASSIST;
    if (s == "challenge") return ARK_MOD_CAT_CHALLENGE;
    return std::nullopt;
}

std::string_view StandaloneModesExtension::gauge_mode_name(ArkCourseGaugeMode mode) noexcept {
    switch (mode) {
        case ARK_COURSE_GAUGE_NORMAL:    return "normal";
        case ARK_COURSE_GAUGE_HARD:      return "hard";
        case ARK_COURSE_GAUGE_TEMPEST:   return "tempest";
        case ARK_COURSE_GAUGE_FATALIS:   return "fatalis";
        case ARK_COURSE_GAUGE_CARRYOVER: return "carryover";
    }
    return "carryover";
}

std::optional<ArkCourseGaugeMode> StandaloneModesExtension::parse_gauge_mode(std::string_view s) noexcept {
    if (s == "normal")    return ARK_COURSE_GAUGE_NORMAL;
    if (s == "hard")      return ARK_COURSE_GAUGE_HARD;
    if (s == "tempest")   return ARK_COURSE_GAUGE_TEMPEST;
    if (s == "fatalis")   return ARK_COURSE_GAUGE_FATALIS;
    if (s == "carryover") return ARK_COURSE_GAUGE_CARRYOVER;
    return std::nullopt;
}

// ============================================================================
// Init / Shutdown & Event Callbacks
// ============================================================================

bool StandaloneModesExtension::init(const ArkModContext* ctx, const ArkHostAPI* host) {
    if (!sdk_.bind(ctx, host) || !sdk_.lifecycle() || !sdk_.lua()) return false;

    chart_pipeline_ = sdk_.import_api<ArkChartPipelineAPI>(ARK_CHART_PIPELINE_API_MOD_ID,
                                                           ARK_CHART_PIPELINE_API_NAME,
                                                           (1u << 16) | 0u);
    gameplay_ = sdk_.import_api<ArkGameplayAPI>(ARK_GAMEPLAY_API_MOD_ID, ARK_GAMEPLAY_API_NAME,
                                                ARK_GAMEPLAY_API_VERSION);
    input_pipeline_ = sdk_.import_api<ArkInputPipelineAPI>(ARK_INPUT_PIPELINE_API_MOD_ID,
                                                           ARK_INPUT_PIPELINE_API_NAME,
                                                           (1u << 16) | 0u);
    ui_tree_ = sdk_.import_api<ArkUiTreeAPI>(ARK_UI_TREE_API_MOD_ID, ARK_UI_TREE_API_NAME,
                                             ARK_UI_TREE_API_VERSION);
    services_ = sdk_.import_api<ArkRuntimeServicesAPI>(ARK_RUNTIME_SERVICES_API_MOD_ID,
                                                       ARK_RUNTIME_SERVICES_API_NAME,
                                                       (1u << 16) | 3u);
    platform_ = sdk_.import_api<ArkPlatformBridgeAPI>(ARK_PLATFORM_BRIDGE_API_MOD_ID,
                                                      ARK_PLATFORM_BRIDGE_API_NAME,
                                                      ARK_PLATFORM_BRIDGE_API_VERSION);

    sandbox_mode_.store(sdk_.sandbox_mode(), std::memory_order_release);

    seed_builtin_modifiers();
    register_mod_settings();
    sync_chart_compile_modifiers();

    if (services_ && services_->hooks_set_default_fallback) {
        (void)services_->hooks_set_default_fallback(kPresentationPoint,
                                                    &StandaloneModesExtension::on_presentation_fallback_cb,
                                                    this);
    }

    api_export_ = sdk_.export_api(ARK_MODES_API_NAME, ARK_MODES_API_VERSION, &kModesApi,
                                  static_cast<uint32_t>(sizeof(ArkModesAPI)));

    subs_.add(sdk_.on_scene_enter(&StandaloneModesExtension::on_scene_enter_cb, this));
    subs_.add(sdk_.on_scene_exit(&StandaloneModesExtension::on_scene_exit_cb, this));
    subs_.add(sdk_.on_binary_event(ARK_EVENT_TOPIC_SANDBOX_CHANGED,
                                   &StandaloneModesExtension::on_sandbox_changed_cb, this));
    subs_.add(sdk_.on_binary_event(ARK_EVENT_TOPIC_MOD_UNLOADED,
                                   &StandaloneModesExtension::on_mod_unloaded_cb, this));
    subs_.add(sdk_.on_binary_event(ARK_GAMEPLAY_TOPIC_CHART_READY,
                                   &StandaloneModesExtension::on_chart_ready_cb, this));
    subs_.add(sdk_.on_binary_event(ARK_GAMEPLAY_TOPIC_SETTLE,
                                   &StandaloneModesExtension::on_settle_cb, this));

    (void)register_modes_lua_bridge(sdk_.ctx(), sdk_.lua(), this);
    return true;
}

void StandaloneModesExtension::shutdown() {
    clear_chart_compile_modifiers();
    clear_builtin_gameplay_modifiers();
    clear_course_overlay();

    // Release retained Lua callbacks cleanly before unregistering namespace.
    std::vector<ArkLuaCallbackRef> to_release;
    {
        std::lock_guard lock(mutex_);
        for (const auto& e : mod_listeners_) to_release.push_back(e.cb_ref);
        for (const auto& e : course_listeners_) to_release.push_back(e.cb_ref);
        mod_listeners_.clear();
        course_listeners_.clear();
    }
    if (sdk_.bound() && sdk_.lua() && sdk_.lua()->lua_release_callback) {
        for (const auto ref : to_release) {
            if (ref != ARK_INVALID_LUA_CALLBACK_REF) sdk_.lua()->lua_release_callback(sdk_.ctx(), ref);
        }
    }

    if (services_ && services_->settings_unregister_callback_owner) {
        services_->settings_unregister_callback_owner(kCallbackOwnerId);
    }
    if (services_ && ARK_API_HAS_FIELD(services_, ArkRuntimeServicesAPI, settings_mod_clear_items) &&
        services_->settings_mod_clear_items) {
        (void)services_->settings_mod_clear_items(kCallbackOwnerId, nullptr, nullptr);
    }
    {
        std::lock_guard lock(mutex_);
        setting_bindings_.clear();
        builtin_setting_bindings_.clear();
    }

    if (sdk_.bound()) {
        unregister_modes_lua_bridge(sdk_.ctx(), sdk_.lua());
    }
    subs_.clear();
    api_export_.reset();
    if (services_ && services_->hooks_set_default_fallback) {
        (void)services_->hooks_set_default_fallback(kPresentationPoint, nullptr, nullptr);
    }

    chart_pipeline_ = nullptr;
    gameplay_ = nullptr;
    input_pipeline_ = nullptr;
    ui_tree_ = nullptr;
    services_ = nullptr;
    platform_ = nullptr;
    sdk_.reset();
}

void StandaloneModesExtension::on_scene_enter_cb(const ArkSceneEventInfo* ev, void* ud) {
    auto* self = static_cast<StandaloneModesExtension*>(ud);
    if (!self || !ev || !ev->scene_name) return;
    const uint64_t handle = ev->root_node_handle;
    const std::string_view name(ev->scene_name);
    if (name == "CourseSelectScene") {
        void* raw = (self->ui_tree_ && self->ui_tree_->raw_node_of) ? self->ui_tree_->raw_node_of(handle) : nullptr;
        if (!raw && handle != kInvalidNodeHandle) {
            raw = reinterpret_cast<void*>(static_cast<uintptr_t>(handle));
        }
        if (raw) self->attach_course_scene(raw, handle);
    }
}

void StandaloneModesExtension::on_scene_exit_cb(const ArkSceneEventInfo* ev, void* ud) {
    auto* self = static_cast<StandaloneModesExtension*>(ud);
    if (!self || !ev || !ev->scene_name) return;
    if (std::string_view(ev->scene_name) != "CourseSelectScene") return;
    const uint64_t handle = ev->root_node_handle;
    void* raw = (self->ui_tree_ && self->ui_tree_->raw_node_of) ? self->ui_tree_->raw_node_of(handle) : nullptr;
    if (!raw && handle != kInvalidNodeHandle) {
        raw = reinterpret_cast<void*>(static_cast<uintptr_t>(handle));
    }
    {
        std::lock_guard lock(self->mutex_);
        if (raw == nullptr && self->active_course_root_ == handle) {
            raw = self->active_course_scene_;
        }
    }
    self->detach_course_scene(raw);
}

void StandaloneModesExtension::on_sandbox_changed_cb(const ArkModBinaryEvent* ev, void* ud) {
    auto* self = static_cast<StandaloneModesExtension*>(ud);
    if (!self || !ev || ev->type_tag != ARK_EVENT_TAG_SANDBOX_CHANGED ||
        !ev->payload_data || ev->struct_size < sizeof(ArkSandboxChangedEvent)) return;
    const auto* payload = static_cast<const ArkSandboxChangedEvent*>(ev->payload_data);
    self->set_sandbox_mode(payload->mode);
}

void StandaloneModesExtension::on_mod_unloaded_cb(const ArkModBinaryEvent* ev, void* ud) {
    auto* self = static_cast<StandaloneModesExtension*>(ud);
    if (!self || !ev || ev->type_tag != ARK_EVENT_TAG_MOD_UNLOADED ||
        !ev->payload_data || ev->struct_size < sizeof(ArkModUnloadedEvent)) return;
    const auto* payload = static_cast<const ArkModUnloadedEvent*>(ev->payload_data);
    self->unregister_mod(std::string_view(payload->mod_id, strnlen(payload->mod_id, sizeof(payload->mod_id))));
}

void StandaloneModesExtension::on_chart_ready_cb(const ArkModBinaryEvent* ev, void* ud) {
    auto* self = static_cast<StandaloneModesExtension*>(ud);
    if (!self || !ev || ev->type_tag != ARK_GAMEPLAY_TAG_CHART_READY ||
        !ev->payload_data || ev->struct_size < sizeof(ArkGameplayChartReadyEvent)) return;
    const auto* payload = static_cast<const ArkGameplayChartReadyEvent*>(ev->payload_data);
    self->on_gameplay_enter(payload->root_node_handle,
                            std::string_view(payload->song_id, strnlen(payload->song_id, sizeof(payload->song_id))),
                            payload->difficulty);
}

void StandaloneModesExtension::on_settle_cb(const ArkModBinaryEvent* ev, void* ud) {
    auto* self = static_cast<StandaloneModesExtension*>(ud);
    if (!self || !ev || ev->type_tag != ARK_GAMEPLAY_TAG_SETTLE ||
        !ev->payload_data || ev->struct_size < sizeof(ArkGameplaySettleEvent)) return;
    const auto* payload = static_cast<const ArkGameplaySettleEvent*>(ev->payload_data);
    if (!payload->active_game) return;
    if (!payload->has_result) {
        self->on_gameplay_exit(payload->root_node_handle, nullptr);
        return;
    }
    PlayResultInfo r{};
    r.song_id.assign(payload->result_song_id, strnlen(payload->result_song_id, sizeof(payload->result_song_id)));
    r.difficulty = payload->result_difficulty;
    r.score = payload->score;
    r.hp = payload->hp;
    r.combo = payload->max_combo;
    r.max_pure = payload->max_pure;
    r.pure = payload->pure;
    r.far = payload->far;
    r.lost = payload->lost;
    r.cleared = (payload->cleared != 0);
    r.track_lost = (payload->track_lost != 0);
    self->on_gameplay_exit(payload->root_node_handle, &r);
}

void StandaloneModesExtension::on_presentation_fallback_cb(void* ud) {
    if (auto* self = static_cast<StandaloneModesExtension*>(ud)) {
        self->clear_course_overlay();
        (void)self->set_native_course_ui_hidden(false);
    }
}

void StandaloneModesExtension::on_setting_toggled_cb(int32_t opt, void* ud) {
    auto* binding = static_cast<SettingToggleBinding*>(ud);
    if (binding && binding->self) {
        (void)binding->self->set_modifier_enabled(binding->modifier_id, opt != 0, true);
    }
}

void StandaloneModesExtension::visibility_render_transform_cb(ArkNoteRenderTransformCtx* ctx, void* ud) {
    auto* params = static_cast<VisibilityTransformParams*>(ud);
    if (!ctx || !params) return;
    if (params->opacity_hook_active.load(std::memory_order_acquire) &&
        (ctx->kind == kNoteKindArc || ctx->kind == kNoteKindArcTap)) {
        return;
    }
    const bool want_sudden = params->want_sudden.load(std::memory_order_acquire);
    const float cutoff_z = params->cutoff_z.load(std::memory_order_acquire);
    const float fade_start_z = params->fade_start_z.load(std::memory_order_acquire);
    const float fade_end_z = params->fade_end_z.load(std::memory_order_acquire);
    const float factor = evaluate_visibility_factor(
        want_sudden, cutoff_z, fade_start_z, fade_end_z, ctx->pos_z, ctx->kind);
    if (factor < 0.999f) {
        ctx->alpha *= factor;
        if (ctx->alpha <= 0.01f) {
            ctx->alpha = 0.0f;
            ctx->hidden = 1;
        }
    }
}

float StandaloneModesExtension::visibility_opacity_hook_cb(void* /*logic_note*/,
                                                           int32_t progress_z,
                                                           uint8_t note_kind,
                                                           void* ud) {
    auto* params = static_cast<VisibilityTransformParams*>(ud);
    if (!params) return 1.0f;
    if (note_kind != kNoteKindArc && note_kind != kNoteKindArcTap) return 1.0f;
    const bool want_sudden = params->want_sudden.load(std::memory_order_acquire);
    const float cutoff_z = params->cutoff_z.load(std::memory_order_acquire);
    const float fade_start_z = params->fade_start_z.load(std::memory_order_acquire);
    const float fade_end_z = params->fade_end_z.load(std::memory_order_acquire);
    return evaluate_visibility_factor(
        want_sudden, cutoff_z, fade_start_z, fade_end_z, static_cast<float>(progress_z), note_kind);
}

bool StandaloneModesExtension::chart_aff_preprocess_cb(const char* aff_text,
                                                       size_t aff_len,
                                                       ArkAffWriteFn write_out,
                                                       void* write_ctx,
                                                       void* ud) {
    auto* self = static_cast<StandaloneModesExtension*>(ud);
    if (!self || !aff_text || aff_len == 0 || !write_out) return false;
    if (self->sandbox_mode_.load(std::memory_order_acquire) != ARK_SANDBOX_OFFLINE) return false;

    bool want_mirror = false;
    bool want_random = false;
    bool want_s_random = false;
    {
        std::lock_guard lock(self->mutex_);
        want_mirror = self->effective_modifier_enabled_locked("ark:mirror");
        want_random = self->effective_modifier_enabled_locked("ark:random_lanes");
        want_s_random = self->effective_modifier_enabled_locked("ark:s_random");
    }
    if (!want_mirror && !want_random && !want_s_random) return false;

    const auto transformed = transform_aff_for_modifiers(
        std::string_view(aff_text, aff_len), want_mirror, want_random, want_s_random);
    if (!transformed || transformed->empty()) return false;
    return write_out(transformed->data(), transformed->size(), write_ctx);
}

size_t StandaloneModesExtension::chart_sky_flip_ranges_cb(const char* /*song_id*/,
                                                          int32_t /*last_note_ms*/,
                                                          ArkChartTimeRange* out_ranges,
                                                          size_t max_ranges,
                                                          void* ud) {
    auto* self = static_cast<StandaloneModesExtension*>(ud);
    if (!self || !out_ranges || max_ranges == 0) return 0;
    if (self->sandbox_mode_.load(std::memory_order_acquire) != ARK_SANDBOX_OFFLINE) return 0;
    std::lock_guard lock(self->mutex_);
    if (!self->effective_modifier_enabled_locked("ark:sky_flip")) return 0;
    out_ranges[0] = ArkChartTimeRange{0, std::numeric_limits<int32_t>::max()};
    return 1;
}

void StandaloneModesExtension::seed_builtin_modifiers() {
    auto add = [&](std::string id,
                   std::string name,
                   std::string desc,
                   ArkModifierCategory cat,
                   std::string conflict_group,
                   std::unordered_map<std::string, std::string> cfg = {}) {
        ModifierState st;
        st.spec.id = std::move(id);
        st.spec.owner_mod_id = "ark";
        st.spec.name = std::move(name);
        st.spec.description = std::move(desc);
        st.spec.category = cat;
        st.spec.affects_gameplay = true;
        st.spec.builtin = true;
        st.spec.conflict_group = std::move(conflict_group);
        st.spec.default_config = cfg;
        st.config = std::move(cfg);
        st.enabled = false;
        modifiers_.insert_or_assign(st.spec.id, std::move(st));
    };

    add("ark:sudden_plus", "Sudden+", "Hides approaching notes near the far lane horizon",
        ARK_MOD_CAT_VISUAL, "visibility", {{"ratio", "0.40"}});
    add("ark:hidden_plus", "Hidden+", "Fades approaching notes before reaching the judgement line",
        ARK_MOD_CAT_VISUAL, "visibility", {{"ratio", "0.35"}});
    add("ark:mirror", "Mirror", "Mirrors ground lanes and sky X coordinates",
        ARK_MOD_CAT_CHART, "lane_layout");
    add("ark:sky_flip", "Sky Flip", "Flips ground notes to sky and inverts arc heights",
        ARK_MOD_CAT_CHART, "");
    add("ark:random_lanes", "Random", "Permutes ground lane columns deterministically per chart",
        ARK_MOD_CAT_CHART, "lane_layout");
    add("ark:s_random", "S-Random", "Randomizes per-note lanes while avoiding jack collisions",
        ARK_MOD_CAT_CHART, "lane_layout");
    add("ark:autoplay", "Autoplay", "Offline deterministic bot play (always latches NOT SAVED)",
        ARK_MOD_CAT_ASSIST, "", {{"target_delta_ms", "0"}});
    add("ark:strict_timing", "Strict Timing", "Tightens Pure/Far/Lost timing windows for accuracy training",
        ARK_MOD_CAT_TIMING, "timing_window", {{"pure_ms", "35"}, {"far_ms", "75"}, {"lost_ms", "100"}});
}

void StandaloneModesExtension::register_mod_settings() {
    if (!services_ || !ARK_API_HAS_FIELD(services_, ArkRuntimeServicesAPI, settings_mod_register_category) ||
        !services_->settings_mod_register_category || !services_->settings_mod_register_toggle ||
        !services_->settings_mod_register_action) {
        return;
    }
    services_->settings_mod_register_category(kCallbackOwnerId, "modifiers", "内置玩法修改器", 10);

    struct BuiltinUiItem {
        const char* mod_id;
        const char* item_id;
        const char* title;
        const char* desc;
    };
    static constexpr BuiltinUiItem kItems[] = {
        {"ark:sudden_plus", "builtin_sudden_plus", "Sudden+ 上隐", "隐藏远端下落音符（需离线沙盒，与 Hidden+ 互斥）。"},
        {"ark:hidden_plus", "builtin_hidden_plus", "Hidden+ 下隐", "音符接近判定线前渐隐（需离线沙盒，与 Sudden+ 互斥）。"},
        {"ark:mirror", "builtin_mirror", "Mirror 左右镜像", "左右镜像翻转地面轨道（1↔4, 2↔3）、天空 X 坐标与蓝红蛇色（需离线沙盒）。"},
        {"ark:sky_flip", "builtin_sky_flip", "Sky Flip 天地翻转", "将地面音符翻转为天空音符并上下反转蛇轨高度（需离线沙盒）。"},
        {"ark:random_lanes", "builtin_random_lanes", "Random 随机轨", "按曲目确定性随机重排地面四轨（需离线沙盒）。"},
        {"ark:s_random", "builtin_s_random", "S-Random 逐键随机", "逐音符随机分轨并避免连续纵连冲突（需离线沙盒）。"},
        {"ark:autoplay", "builtin_autoplay", "Autoplay 自动演示", "离线确定性自动游玩，强制锁存 NOT SAVED（需离线沙盒）。"},
        {"ark:strict_timing", "builtin_strict_timing", "Strict Timing 严判", "收紧 Pure/Far/Lost 判定窗口用于准度训练（需离线沙盒）。"},
    };
    static const char* kToggleOpts[2] = {"关闭", "开启"};

    builtin_setting_bindings_.clear();
    for (const auto& it : kItems) {
        if (sandbox_mode() == ARK_SANDBOX_OFFLINE && services_->storage_get_bool) {
            bool saved_en = false;
            if (services_->storage_get_bool(kCallbackOwnerId, it.item_id, &saved_en) && saved_en) {
                (void)set_modifier_enabled(it.mod_id, true, true);
            }
        }
        auto binding = std::make_unique<SettingToggleBinding>();
        binding->self = this;
        binding->modifier_id = it.mod_id;
        SettingToggleBinding* raw = binding.get();
        builtin_setting_bindings_.push_back(std::move(binding));

        services_->settings_mod_register_toggle(
            kCallbackOwnerId, it.item_id, "modifiers", it.title, it.desc,
            kToggleOpts, 2, is_modifier_enabled(it.mod_id) ? 1 : 0, nullptr,
            [](int32_t opt, void* ud) {
                auto* b = static_cast<SettingToggleBinding*>(ud);
                if (!b || !b->self) return;
                const auto res = b->self->set_modifier_enabled(b->modifier_id, opt != 0, true);
                if (res.ok && b->self->services_ && b->self->services_->storage_set_bool) {
                    for (const auto& item : kItems) {
                        (void)b->self->services_->storage_set_bool(
                            kCallbackOwnerId, item.item_id, b->self->is_modifier_enabled(item.mod_id));
                    }
                    if (b->self->services_->storage_save) {
                        (void)b->self->services_->storage_save(kCallbackOwnerId);
                    }
                }
                if (b->self->platform_ && b->self->platform_->show_toast) {
                    if (!res.ok) {
                        const std::string msg = res.error.empty() ? "切换失败（需先切至离线沙盒）" : res.error;
                        b->self->platform_->show_toast(msg.c_str(), 1);
                    } else if (!res.disabled_conflicts.empty()) {
                        b->self->platform_->show_toast("已启用并自动关闭互斥修改器", 0);
                    }
                }
            },
            raw);
    }

    if (ARK_API_HAS_FIELD(services_, ArkRuntimeServicesAPI, settings_mod_register_slider) &&
        services_->settings_mod_register_slider) {
        float saved_ratio = 0.40f;
        if (const auto s = storage_get_str(kCallbackOwnerId, "visibility_ratio")) {
            saved_ratio = std::clamp(parse_finite_float(*s, 0.40f), 0.15f, 0.80f);
            (void)set_modifier_config("ark:sudden_plus", "ratio", format_aff_float(saved_ratio));
            (void)set_modifier_config("ark:hidden_plus", "ratio", format_aff_float(saved_ratio));
        }
        services_->settings_mod_register_slider(
            kCallbackOwnerId, "visibility_ratio", "modifiers", "遮罩范围比例 (上隐/下隐)",
            "调整 Sudden+（上隐）与 Hidden+（下隐）的轨道遮挡比例（0.15 - 0.80）。",
            0.15f, 0.80f, saved_ratio, nullptr,
            [](float v, void* ud) {
                auto* self = static_cast<StandaloneModesExtension*>(ud);
                if (!self) return;
                const float clamped = std::clamp(v, 0.15f, 0.80f);
                const std::string s = format_aff_float(clamped);
                (void)self->set_modifier_config("ark:sudden_plus", "ratio", s);
                (void)self->set_modifier_config("ark:hidden_plus", "ratio", s);
                if (self->services_ && self->services_->storage_set_string) {
                    (void)self->services_->storage_set_string(kCallbackOwnerId, "visibility_ratio", s.c_str());
                    if (self->services_->storage_save) {
                        (void)self->services_->storage_save(kCallbackOwnerId);
                    }
                }
            },
            this);
    }

    services_->settings_mod_register_action(
        kCallbackOwnerId, "view_active_mods", "modifiers", "查看当前生效修改器",
        "显示当前处于启用状态的玩法修改器与沙盒状态。",
        "查看", nullptr,
        [](void* ud) {
            auto* self = static_cast<StandaloneModesExtension*>(ud);
            if (!self || !self->platform_ || !self->platform_->show_alert) return;
            const auto active = self->active_modifier_ids();
            std::ostringstream oss;
            oss << "当前沙盒模式: "
                << (self->sandbox_mode() == ARK_SANDBOX_OFFLINE ? "离线沙盒" : "标准模式") << "\n"
                << "已生效修改器 (" << active.size() << "): ";
            if (active.empty()) {
                oss << "无";
            } else {
                for (size_t i = 0; i < active.size(); ++i) {
                    if (i > 0) oss << ", ";
                    oss << active[i];
                }
            }
            self->platform_->show_alert(kCallbackOwnerId, "修改器状态", oss.str().c_str(), "确定", nullptr, nullptr);
        },
        this);

    services_->settings_mod_register_action(
        kCallbackOwnerId, "reset_all_modifiers", "modifiers", "关闭全部修改器",
        "一键关闭当前所有已启用的内置与扩展玩法修改器。",
        "全部关闭", nullptr,
        [](void* ud) {
            auto* self = static_cast<StandaloneModesExtension*>(ud);
            if (!self) return;
            const auto active = self->active_modifier_ids();
            for (const auto& id : active) {
                (void)self->set_modifier_enabled(id, false, true);
            }
            if (self->services_ && self->services_->storage_set_bool) {
                for (const auto& item : kItems) {
                    (void)self->services_->storage_set_bool(kCallbackOwnerId, item.item_id, false);
                }
                if (self->services_->storage_save) {
                    (void)self->services_->storage_save(kCallbackOwnerId);
                }
            }
            if (self->platform_ && self->platform_->show_toast) {
                const std::string msg = "已关闭 " + std::to_string(active.size()) + " 个修改器";
                self->platform_->show_toast(msg.c_str(), 0);
            }
        },
        this);
}

void StandaloneModesExtension::set_sandbox_mode(ArkSandboxMode mode) noexcept {
    sandbox_mode_.store(mode, std::memory_order_release);
    sync_chart_compile_modifiers();
}

ArkSandboxMode StandaloneModesExtension::sandbox_mode() const noexcept {
    return sandbox_mode_.load(std::memory_order_acquire);
}

// ============================================================================
// CourseSelectScene Lifecycle & Presentation
// ============================================================================

void StandaloneModesExtension::attach_course_scene(void* scene_ptr, uint64_t root_handle) {
    std::lock_guard lock(mutex_);
    active_course_scene_ = scene_ptr;
    active_course_root_ = root_handle;
    if (selected_course_id_.empty() && !courses_.empty()) {
        selected_course_id_ = courses_.begin()->first;
    }
}

void StandaloneModesExtension::detach_course_scene(void* scene_ptr) {
    std::vector<uint64_t> nodes;
    std::vector<std::pair<uint64_t, bool>> restore_native;
    {
        std::lock_guard lock(mutex_);
        if (scene_ptr && active_course_scene_ != scene_ptr) return;
        active_course_scene_ = nullptr;
        active_course_root_ = kInvalidNodeHandle;
        nodes.swap(overlay_nodes_);
        restore_native.swap(hidden_native_children_);
        presentation_ = {};
        presentation_owner_mod_.clear();
    }
    teardown_overlay_handles(std::move(nodes), std::move(restore_native));
}

bool StandaloneModesExtension::is_course_scene_active() const {
    std::lock_guard lock(mutex_);
    return active_course_scene_ != nullptr && active_course_root_ != kInvalidNodeHandle;
}

uint64_t StandaloneModesExtension::active_course_root() const {
    std::lock_guard lock(mutex_);
    return active_course_root_;
}

bool StandaloneModesExtension::select_course(std::string_view course_id) {
    std::lock_guard lock(mutex_);
    if (!courses_.contains(std::string(course_id))) return false;
    selected_course_id_ = std::string(course_id);
    presentation_.selected_course_id = selected_course_id_;
    return true;
}

std::string StandaloneModesExtension::selected_course_id() const {
    std::lock_guard lock(mutex_);
    return selected_course_id_;
}

void StandaloneModesExtension::teardown_overlay_handles(
    std::vector<uint64_t> nodes,
    std::vector<std::pair<uint64_t, bool>> restore_native) {
    if (!ui_tree_) return;
    for (auto it = nodes.rbegin(); it != nodes.rend(); ++it) {
        if (*it != kInvalidNodeHandle && ui_tree_->is_handle_valid && ui_tree_->is_handle_valid(*it)) {
            if (ui_tree_->remove_handle_node) (void)ui_tree_->remove_handle_node(*it);
        }
    }
    for (const auto& [child, was_visible] : restore_native) {
        if (child != kInvalidNodeHandle && ui_tree_->is_handle_valid && ui_tree_->is_handle_valid(child)) {
            if (ui_tree_->set_handle_visible) (void)ui_tree_->set_handle_visible(child, was_visible);
        }
    }
}

bool StandaloneModesExtension::set_native_course_ui_hidden(bool hidden) {
    if (!ui_tree_ || !ui_tree_->is_handle_valid || !ui_tree_->set_handle_visible) return false;
    uint64_t root = kInvalidNodeHandle;
    std::unordered_set<uint64_t> managed;
    std::vector<std::pair<uint64_t, bool>> to_restore;
    {
        std::lock_guard lock(mutex_);
        if (active_course_root_ == kInvalidNodeHandle) return false;
        root = active_course_root_;
        managed.insert(overlay_nodes_.begin(), overlay_nodes_.end());
        if (!hidden) {
            to_restore.swap(hidden_native_children_);
            presentation_.native_ui_hidden = false;
        }
    }

    if (!hidden) {
        for (const auto& [child, was_visible] : to_restore) {
            if (ui_tree_->is_handle_valid(child)) (void)ui_tree_->set_handle_visible(child, was_visible);
        }
        return true;
    }

    std::vector<uint64_t> children;
    if (ui_tree_->get_handle_children) {
        const size_t n = ui_tree_->get_handle_children(root, nullptr, 0);
        if (n > 0) {
            children.resize(n);
            const size_t got = ui_tree_->get_handle_children(root, children.data(), children.size());
            children.resize(std::min(got, children.size()));
        }
    }
    std::vector<std::pair<uint64_t, bool>> newly_hidden;
    for (const auto child : children) {
        if (child == kInvalidNodeHandle || managed.contains(child)) continue;
        bool was_vis = true;
        if (ui_tree_->is_handle_visible) (void)ui_tree_->is_handle_visible(child, &was_vis);
        newly_hidden.emplace_back(child, was_vis);
        (void)ui_tree_->set_handle_visible(child, false);
    }

    std::lock_guard lock(mutex_);
    if (hidden_native_children_.empty()) {
        hidden_native_children_ = std::move(newly_hidden);
    }
    presentation_.native_ui_hidden = true;
    return true;
}

void StandaloneModesExtension::clear_course_overlay() {
    std::vector<uint64_t> nodes;
    std::vector<std::pair<uint64_t, bool>> restore_native;
    {
        std::lock_guard lock(mutex_);
        nodes.swap(overlay_nodes_);
        restore_native.swap(hidden_native_children_);
        presentation_ = {};
        presentation_owner_mod_.clear();
    }
    teardown_overlay_handles(std::move(nodes), std::move(restore_native));
}

bool StandaloneModesExtension::render_course_overlay(std::string_view owner_mod_id,
                                                     const CoursePresentationOptions& opts,
                                                     std::string* out_error) {
    if (!ui_tree_ || !ui_tree_->create_draw_node || !ui_tree_->draw_solid_rect ||
        !ui_tree_->draw_rect || !ui_tree_->create_label || !ui_tree_->set_handle_position) {
        return fail(out_error, "Course presentation requires CocosBridge");
    }
    if (owner_mod_id.empty()) return fail(out_error, "owner_mod_id required");

    uint64_t scene_root = kInvalidNodeHandle;
    std::vector<CourseSpec> ordered;
    std::vector<CourseProgressRecord> progress_list;
    std::string sel_id;
    size_t active_mod_cnt = 0;
    {
        std::lock_guard lock(mutex_);
        if (active_course_root_ == kInvalidNodeHandle) {
            return fail(out_error, "CourseSelectScene is not active");
        }
        scene_root = active_course_root_;
        sel_id = selected_course_id_;
        ordered.reserve(courses_.size());
        for (const auto& [_, spec] : courses_) ordered.push_back(spec);
        std::sort(ordered.begin(), ordered.end(), [](const CourseSpec& a, const CourseSpec& b) {
            if (a.tier != b.tier) return a.tier < b.tier;
            return a.id < b.id;
        });
        progress_list.reserve(ordered.size());
        for (const auto& c : ordered) {
            progress_list.push_back(load_progress_locked(c.id));
        }
        for (const auto& [_, st] : modifiers_) {
            if (st.enabled) ++active_mod_cnt;
        }
    }

    clear_course_overlay();

    ArkUiVisibleRect vr{0.0f, 0.0f, 1280.0f, 720.0f};
    if (ui_tree_->get_visible_rect) (void)ui_tree_->get_visible_rect(&vr);
    const float panel_w = std::clamp(std::isfinite(opts.width) ? opts.width : 840.0f,
                                     360.0f, std::max(360.0f, vr.width - 64.0f));
    const float panel_h = std::clamp(std::isfinite(opts.height) ? opts.height : 480.0f,
                                     240.0f, std::max(240.0f, vr.height - 64.0f));
    const float panel_x = vr.origin_x + (vr.width - panel_w) * 0.5f;
    const float panel_y = vr.origin_y + (vr.height - panel_h) * 0.5f;

    const std::string owner_str(owner_mod_id);
    const uint64_t canvas = ui_tree_->create_draw_node(owner_str.c_str(), scene_root, opts.z_order);
    if (canvas == kInvalidNodeHandle) {
        return fail(out_error, "failed to create CourseSelect overlay DrawNode");
    }

    std::vector<uint64_t> created;
    created.push_back(canvas);

    (void)ui_tree_->draw_solid_rect(canvas, panel_x, panel_y, panel_w, panel_h, 14, 18, 32, 224);
    (void)ui_tree_->draw_rect(canvas, panel_x, panel_y, panel_w, panel_h, 2.0f, 120, 210, 255, 210);

    {
        std::ostringstream hdr;
        hdr << "OFFLINE CUSTOM COURSES (" << ordered.size() << ")  |  ACTIVE MODIFIERS: " << active_mod_cnt;
        const std::string hdr_str = hdr.str();
        const auto lbl = ui_tree_->create_label(owner_str.c_str(), canvas, hdr_str.c_str(), 0.68f, 2);
        if (lbl != kInvalidNodeHandle) {
            (void)ui_tree_->set_handle_position(lbl, panel_x + panel_w * 0.5f, panel_y + panel_h - 32.0f);
            created.push_back(lbl);
        }
    }

    const int32_t max_cards = std::clamp(opts.max_visible_cards, 1, 10);
    const size_t show_cnt = std::min(ordered.size(), static_cast<size_t>(max_cards));
    const float card_h = 56.0f;
    const float card_gap = 10.0f;
    const float card_w = panel_w - 44.0f;
    const float start_y = panel_y + panel_h - 72.0f - card_h;

    for (size_t i = 0; i < show_cnt; ++i) {
        const auto& c = ordered[i];
        const auto& pr = progress_list[i];
        const float cx = panel_x + 22.0f;
        const float cy = start_y - static_cast<float>(i) * (card_h + card_gap);
        const bool is_sel = (!sel_id.empty() && sel_id == c.id);
        const uint8_t fr = pr.cleared ? 24 : (is_sel ? 42 : 24);
        const uint8_t fg = pr.cleared ? 66 : (is_sel ? 54 : 28);
        const uint8_t fb = pr.cleared ? 78 : (is_sel ? 96 : 46);
        const uint8_t fa = pr.cleared ? 225 : (is_sel ? 235 : 215);
        const uint8_t br = is_sel ? 255 : (pr.cleared ? 90 : 95);
        const uint8_t bg = is_sel ? 220 : (pr.cleared ? 235 : 110);
        const uint8_t bb = is_sel ? 95 : (pr.cleared ? 220 : 145);
        const uint8_t ba = is_sel ? 255 : (pr.cleared ? 225 : 180);

        (void)ui_tree_->draw_solid_rect(canvas, cx, cy, card_w, card_h, fr, fg, fb, fa);
        (void)ui_tree_->draw_rect(canvas, cx, cy, card_w, card_h, is_sel ? 2.5f : 1.5f, br, bg, bb, ba);

        std::ostringstream line;
        line << "[T" << c.tier << "] " << (c.title.empty() ? c.id : c.title)
             << " (" << c.stages.size() << " stages, " << gauge_mode_name(c.gauge_mode) << ")";
        if (pr.cleared) {
            line << "  CLEAR " << pr.best_grade << " " << pr.best_total_score;
        } else if (!c.badge_label.empty()) {
            line << "  [" << c.badge_label << "]";
        }
        const std::string line_str = line.str();
        const auto clbl = ui_tree_->create_label(owner_str.c_str(), canvas, line_str.c_str(), 0.56f, 2);
        if (clbl != kInvalidNodeHandle) {
            (void)ui_tree_->set_handle_position(clbl, cx + card_w * 0.5f, cy + card_h * 0.5f);
            created.push_back(clbl);
        }
    }

    {
        std::lock_guard lock(mutex_);
        overlay_nodes_ = std::move(created);
        presentation_owner_mod_ = owner_str;
        presentation_.active = true;
        presentation_.visible_course_count = show_cnt;
        presentation_.selected_course_id = sel_id;
        presentation_.root_node = canvas;
    }

    if (opts.hide_native_ui) {
        (void)set_native_course_ui_hidden(true);
    }
    return true;
}

CoursePresentationState StandaloneModesExtension::presentation_state() const {
    std::lock_guard lock(mutex_);
    return presentation_;
}

// ============================================================================
// Custom Course / Medley Registry & State Machine
// ============================================================================

bool StandaloneModesExtension::register_course(CourseSpec spec, std::string* out_error) {
    if (!is_safe_id(spec.id)) return fail(out_error, "invalid course id");
    if (spec.owner_mod_id.empty()) return fail(out_error, "course owner_mod_id is required");
    if (spec.id.starts_with("ark:")) return fail(out_error, "course id cannot use reserved 'ark:' namespace");
    if (spec.stages.empty() || spec.stages.size() > 16) return fail(out_error, "course must define between 1 and 16 stages");
    if (!std::isfinite(spec.initial_hp) || spec.initial_hp <= 0.0f || spec.initial_hp > 100.0f) {
        return fail(out_error, "course initial_hp must be finite in (0, 100]");
    }
    if (!std::isfinite(spec.min_hp_clear) || spec.min_hp_clear < 0.0f || spec.min_hp_clear > 100.0f) {
        return fail(out_error, "course min_hp_clear must be finite in [0, 100]");
    }
    for (const auto& st : spec.stages) {
        if (st.song_id.empty() && st.random_pool.empty()) {
            return fail(out_error, "every course stage requires song_id or non-empty random_pool");
        }
        if (st.scroll_speed_override &&
            (!std::isfinite(*st.scroll_speed_override) || *st.scroll_speed_override <= 0.0f ||
             *st.scroll_speed_override > 10.0f)) {
            return fail(out_error, "course stage scroll_speed_override must be finite in (0, 10]");
        }
        for (const auto& pe : st.random_pool) {
            if (pe.song_id.empty()) return fail(out_error, "course random_pool entry missing song_id");
        }
    }

    const std::string cid = spec.id;
    const std::string owner = spec.owner_mod_id;
    const std::string title = spec.title.empty() ? spec.id : spec.title;
    {
        std::lock_guard lock(mutex_);
        if (auto it = courses_.find(cid); it != courses_.end() && it->second.owner_mod_id != owner) {
            return fail(out_error, "course id already registered by another mod");
        }
        courses_.insert_or_assign(cid, std::move(spec));
        if (selected_course_id_.empty()) selected_course_id_ = cid;
    }

    if (services_ && services_->registry_register_descriptor) {
        const std::string qid = (cid.find(':') != std::string::npos) ? cid : (owner + ":" + cid);
        ArkRegistryDescriptorSpec desc{};
        desc.base_id = "ark:course";
        desc.description = title.c_str();
        desc.access_tier = kAccessTierOfflineNotSaved;
        (void)services_->registry_register_descriptor(owner.c_str(), "course", qid.c_str(),
                                                      &desc, true, nullptr, 0);
    }
    return true;
}

bool StandaloneModesExtension::unregister_course(std::string_view owner_mod_id, std::string_view course_id) {
    bool removed = false;
    bool abort_active = false;
    std::string reg_id;
    {
        std::lock_guard lock(mutex_);
        auto it = courses_.find(std::string(course_id));
        if (it == courses_.end()) return false;
        if (!owner_mod_id.empty() && it->second.owner_mod_id != owner_mod_id) return false;
        reg_id = (it->first.find(':') != std::string::npos)
            ? it->first
            : (it->second.owner_mod_id + ":" + it->first);
        courses_.erase(it);
        if (selected_course_id_ == course_id) {
            selected_course_id_ = courses_.empty() ? std::string{} : courses_.begin()->first;
        }
        if (active_run_ && active_run_->active && active_run_->course_id == course_id) {
            abort_active = true;
        }
        removed = true;
    }
    if (abort_active) (void)abort_course("course_unregistered");
    if (removed && services_ && services_->registry_unregister_descriptor && !reg_id.empty()) {
        const std::string owner_str(owner_mod_id);
        (void)services_->registry_unregister_descriptor("course", reg_id.c_str(), owner_str.c_str());
    }
    return removed;
}

std::vector<CourseSpec> StandaloneModesExtension::list_courses() const {
    std::lock_guard lock(mutex_);
    std::vector<CourseSpec> out;
    out.reserve(courses_.size());
    for (const auto& [_, spec] : courses_) out.push_back(spec);
    std::sort(out.begin(), out.end(), [](const CourseSpec& a, const CourseSpec& b) {
        if (a.tier != b.tier) return a.tier < b.tier;
        return a.id < b.id;
    });
    return out;
}

std::optional<CourseSpec> StandaloneModesExtension::get_course(std::string_view course_id) const {
    std::lock_guard lock(mutex_);
    auto it = courses_.find(std::string(course_id));
    if (it == courses_.end()) return std::nullopt;
    return it->second;
}

std::optional<std::string> StandaloneModesExtension::storage_get_str(std::string_view bucket,
                                                                     std::string_view key) const {
    if (!services_ || !services_->storage_get_string) return std::nullopt;
    const std::string b(bucket);
    const std::string k(key);
    size_t len = 0;
    char stack_buf[512]{};
    if (!services_->storage_get_string(b.c_str(), k.c_str(), stack_buf, sizeof(stack_buf), &len)) {
        return std::nullopt;
    }
    if (len < sizeof(stack_buf)) return std::string(stack_buf, len);
    std::string out(len + 1, '\0');
    size_t len2 = 0;
    if (!services_->storage_get_string(b.c_str(), k.c_str(), out.data(), out.size(), &len2)) {
        return std::nullopt;
    }
    out.resize(std::min(len2, out.size() - 1));
    return out;
}

CourseProgressRecord StandaloneModesExtension::load_progress_locked(std::string_view course_id) const {
    CourseProgressRecord rec;
    rec.course_id = std::string(course_id);
    const auto raw = storage_get_str("ark.modes_courses", storage_key_for_course(course_id));
    if (!raw || raw->empty()) return rec;

    std::vector<std::string> parts;
    std::string cur;
    for (char c : *raw) {
        if (c == '|') {
            parts.push_back(cur);
            cur.clear();
        } else {
            cur.push_back(c);
        }
    }
    parts.push_back(cur);
    if (parts.size() >= 7) {
        rec.cleared = (parts[0] == "1");
        rec.attempts = parse_i32(parts[1], 0);
        rec.best_total_score = parse_i32(parts[2], 0);
        rec.best_remaining_hp = parse_finite_float(parts[3], 0.0f);
        rec.best_grade = parts[4];
        rec.badge_earned = parts[5];
        rec.last_played_at = static_cast<int64_t>(std::strtoll(parts[6].c_str(), nullptr, 10));
    }
    return rec;
}

bool StandaloneModesExtension::save_progress_locked(const CourseProgressRecord& rec) const {
    if (!services_ || !services_->storage_set_string || !services_->storage_save) return false;
    auto clean_pipe = [](std::string s) {
        for (char& c : s) {
            if (c == '|' || c == '\n' || c == '\r') c = '_';
        }
        return s;
    };
    std::ostringstream oss;
    oss << (rec.cleared ? "1" : "0") << "|"
        << rec.attempts << "|"
        << rec.best_total_score << "|"
        << std::fixed << std::setprecision(2) << rec.best_remaining_hp << "|"
        << clean_pipe(rec.best_grade) << "|"
        << clean_pipe(rec.badge_earned) << "|"
        << rec.last_played_at;
    const std::string key = storage_key_for_course(rec.course_id);
    const std::string val = oss.str();
    (void)services_->storage_set_string("ark.modes_courses", key.c_str(), val.c_str());
    return services_->storage_save("ark.modes_courses");
}

std::optional<CourseProgressRecord> StandaloneModesExtension::get_course_progress(std::string_view course_id) const {
    std::lock_guard lock(mutex_);
    if (!courses_.contains(std::string(course_id))) return std::nullopt;
    return load_progress_locked(course_id);
}

bool StandaloneModesExtension::reset_course_progress(std::string_view owner_mod_id,
                                                     std::string_view course_id,
                                                     std::string* out_error) {
    std::lock_guard lock(mutex_);
    auto it = courses_.find(std::string(course_id));
    if (it == courses_.end()) return fail(out_error, "unknown course id");
    if (!owner_mod_id.empty() && it->second.owner_mod_id != owner_mod_id) {
        return fail(out_error, "only the owning mod may reset this course's progress");
    }
    if (services_ && services_->storage_remove_key && services_->storage_save) {
        const std::string key = storage_key_for_course(course_id);
        (void)services_->storage_remove_key("ark.modes_courses", key.c_str());
        (void)services_->storage_save("ark.modes_courses");
    }
    return true;
}

std::vector<ResolvedCourseStage> StandaloneModesExtension::resolve_course_stages(
    const CourseSpec& spec, uint64_t seed) const {
    uint64_t rng = (seed != 0) ? seed : hash_fnv1a64(spec.id);
    std::unordered_set<std::string> used_songs;
    std::vector<ResolvedCourseStage> out;
    out.reserve(spec.stages.size());

    for (const auto& st : spec.stages) {
        ResolvedCourseStage rs;
        rs.title_override = st.title_override;
        rs.scroll_speed_override = st.scroll_speed_override;
        rs.aff_override = st.aff_override;

        if (!st.random_pool.empty()) {
            std::vector<const CoursePoolEntry*> fresh;
            fresh.reserve(st.random_pool.size());
            for (const auto& pe : st.random_pool) {
                if (!used_songs.contains(pe.song_id)) fresh.push_back(&pe);
            }
            if (!fresh.empty()) {
                const size_t idx = static_cast<size_t>(splitmix64(rng) % fresh.size());
                rs.song_id = fresh[idx]->song_id;
                rs.difficulty = fresh[idx]->difficulty;
            } else {
                const size_t idx = static_cast<size_t>(splitmix64(rng) % st.random_pool.size());
                rs.song_id = st.random_pool[idx].song_id;
                rs.difficulty = st.random_pool[idx].difficulty;
            }
        } else {
            rs.song_id = st.song_id;
            rs.difficulty = st.difficulty;
        }
        used_songs.insert(rs.song_id);
        out.push_back(std::move(rs));
    }
    return out;
}

bool StandaloneModesExtension::launch_stage_unlocked(const ResolvedCourseStage& stage,
                                                     const ActiveCourseRun& run,
                                                     std::string* out_error) {
    if (gameplay_ && gameplay_->latch_chart_not_saved) {
        (void)gameplay_->latch_chart_not_saved("modes:custom_course");
    }
    if (!gameplay_ || !gameplay_->launch_song_ex) return true;

    std::string title;
    if (!stage.title_override.empty()) {
        title = stage.title_override;
    } else if (!run.title.empty()) {
        title = run.title + " [" + std::to_string(run.stage_index + 1) + "/" +
                std::to_string(run.resolved_stages.size()) + "]";
    }

    ArkPlayLaunchOptions opts{};
    opts.game_mode = 0;
    if (stage.scroll_speed_override) {
        opts.has_scroll_speed = 1;
        opts.scroll_speed = *stage.scroll_speed_override;
    }
    opts.aff_override = stage.aff_override.empty() ? nullptr : stage.aff_override.c_str();
    opts.title_override = title.empty() ? nullptr : title.c_str();

    char err_buf[256]{};
    if (!gameplay_->launch_song_ex(stage.song_id.c_str(), stage.difficulty, &opts, err_buf, sizeof(err_buf))) {
        return fail(out_error, err_buf[0] ? std::string_view(err_buf) : "failed to launch course stage song");
    }
    return true;
}

bool StandaloneModesExtension::start_course(std::string_view course_id,
                                            uint64_t seed,
                                            bool auto_launch_stage,
                                            std::string* out_error) {
    if (sandbox_mode_.load(std::memory_order_acquire) != ARK_SANDBOX_OFFLINE) {
        return fail(out_error, "custom courses require ARK_SANDBOX_OFFLINE");
    }

    ActiveCourseRun run_copy;
    ResolvedCourseStage first_stage;
    {
        std::lock_guard lock(mutex_);
        auto it = courses_.find(std::string(course_id));
        if (it == courses_.end()) return fail(out_error, "unknown custom course id");
        if (active_run_ && active_run_->active) return fail(out_error, "another custom course run is already active");

        const CourseSpec& spec = it->second;
        ActiveCourseRun run;
        run.active = true;
        run.run_id = next_run_id_++;
        run.seed = (seed != 0) ? seed : hash_fnv1a64(spec.id);
        run.course_id = spec.id;
        run.owner_mod_id = spec.owner_mod_id;
        run.title = spec.title.empty() ? spec.id : spec.title;
        run.badge_label = spec.badge_label;
        run.gauge_mode = spec.gauge_mode;
        run.carryover_hp = spec.carryover_hp;
        run.initial_hp = spec.initial_hp;
        run.min_hp_clear = spec.min_hp_clear;
        run.min_total_score = spec.min_total_score;
        run.stage_index = 0;
        run.current_hp = spec.initial_hp;
        run.resolved_stages = resolve_course_stages(spec, run.seed);
        if (run.resolved_stages.empty()) return fail(out_error, "course resolved to zero stages");
        first_stage = run.resolved_stages[0];
        active_run_ = run;
        run_copy = std::move(run);
    }

    if (gameplay_ && gameplay_->latch_chart_not_saved) {
        (void)gameplay_->latch_chart_not_saved("modes:custom_course");
    }

    if (auto_launch_stage) {
        std::string launch_err;
        if (!launch_stage_unlocked(first_stage, run_copy, &launch_err)) {
            std::lock_guard lock(mutex_);
            if (active_run_ && active_run_->run_id == run_copy.run_id) {
                active_run_.reset();
            }
            return fail(out_error, launch_err);
        }
    }

    notify_course_event("course_started", run_copy);
    return true;
}

bool StandaloneModesExtension::advance_next_stage(std::string* out_error) {
    ActiveCourseRun run_copy;
    ResolvedCourseStage next_stage;
    {
        std::lock_guard lock(mutex_);
        if (!active_run_ || !active_run_->active || !active_run_->awaiting_next_stage) {
            return fail(out_error, "no pending next course stage to launch");
        }
        if (active_run_->stage_index < 0 ||
            static_cast<size_t>(active_run_->stage_index) >= active_run_->resolved_stages.size()) {
            return fail(out_error, "course stage index out of range");
        }
        active_run_->awaiting_next_stage = false;
        next_stage = active_run_->resolved_stages[static_cast<size_t>(active_run_->stage_index)];
        run_copy = *active_run_;
    }

    std::string launch_err;
    if (!launch_stage_unlocked(next_stage, run_copy, &launch_err)) {
        std::lock_guard lock(mutex_);
        if (active_run_ && active_run_->run_id == run_copy.run_id) {
            active_run_->awaiting_next_stage = true;
        }
        return fail(out_error, launch_err);
    }

    notify_course_event("stage_launched", run_copy);
    return true;
}

bool StandaloneModesExtension::abort_course(std::string_view) {
    ActiveCourseRun ended;
    {
        std::lock_guard lock(mutex_);
        if (!active_run_ || !active_run_->active) return false;
        active_run_->active = false;
        active_run_->failed = true;
        active_run_->awaiting_next_stage = false;
        active_run_->active_root = kInvalidNodeHandle;
        ended = *active_run_;
        last_run_ = ended;
        active_run_.reset();
    }
    notify_course_event("course_aborted", ended);
    return true;
}

std::optional<ActiveCourseRun> StandaloneModesExtension::active_course_run() const {
    std::lock_guard lock(mutex_);
    if (!active_run_ || !active_run_->active) return std::nullopt;
    return active_run_;
}

std::optional<ActiveCourseRun> StandaloneModesExtension::last_course_run() const {
    std::lock_guard lock(mutex_);
    return last_run_;
}

// ============================================================================
// Composable Modifier Registry
// ============================================================================

bool StandaloneModesExtension::modifiers_conflict_locked(const ModifierSpec& a, const ModifierSpec& b) const {
    if (a.id == b.id) return false;
    if (!a.conflict_group.empty() && a.conflict_group == b.conflict_group) return true;
    for (const auto& cid : a.conflicts_with) {
        if (cid == b.id) return true;
    }
    for (const auto& cid : b.conflicts_with) {
        if (cid == a.id) return true;
    }
    return false;
}

bool StandaloneModesExtension::register_modifier(ModifierSpec spec, std::string* out_error) {
    if (!is_safe_id(spec.id)) return fail(out_error, "invalid modifier id");
    if (spec.owner_mod_id.empty()) return fail(out_error, "modifier owner_mod_id is required");
    if (!spec.builtin && spec.id.starts_with("ark:")) {
        return fail(out_error, "custom modifier id cannot use reserved 'ark:' namespace");
    }
    if (spec.category != ARK_MOD_CAT_VISUAL) spec.affects_gameplay = true;

    const std::string mid = spec.id;
    const std::string owner = spec.owner_mod_id;
    const std::string mname = spec.name.empty() ? spec.id : spec.name;
    const std::string mdesc = spec.description;
    const bool expose_settings = spec.expose_in_settings;
    const bool affects_gp = spec.affects_gameplay;
    const std::string setting_id = setting_id_for_modifier(mid);

    SettingToggleBinding* binding_ptr = nullptr;
    {
        std::lock_guard lock(mutex_);
        if (auto it = modifiers_.find(mid); it != modifiers_.end()) {
            if (it->second.spec.builtin || it->second.spec.owner_mod_id != owner) {
                return fail(out_error, "modifier id already registered");
            }
        }
        ModifierState st;
        st.config = spec.default_config;
        st.spec = std::move(spec);
        st.enabled = false;
        modifiers_.insert_or_assign(mid, std::move(st));
        if (expose_settings) {
            auto binding = std::make_unique<SettingToggleBinding>(SettingToggleBinding{this, mid});
            binding_ptr = binding.get();
            setting_bindings_[setting_id] = std::move(binding);
        }
    }

    if (services_ && services_->registry_register_descriptor) {
        const std::string qid = (mid.find(':') != std::string::npos) ? mid : (owner + ":" + mid);
        const std::string& desc_str = mdesc.empty() ? mname : mdesc;
        ArkRegistryDescriptorSpec desc{};
        desc.base_id = "ark:modifier";
        desc.description = desc_str.c_str();
        desc.access_tier = affects_gp ? kAccessTierOfflineNotSaved : kAccessTierStandard;
        (void)services_->registry_register_descriptor(owner.c_str(), "modifier", qid.c_str(),
                                                      &desc, true, nullptr, 0);
    }

    if (expose_settings && binding_ptr && services_ &&
        services_->settings_register_category && services_->settings_register_toggle) {
        (void)services_->settings_register_category("modifiers", "Modifiers", 130);
        (void)services_->settings_register_toggle(
            kCallbackOwnerId, owner.c_str(), setting_id.c_str(), "modifiers",
            mname.c_str(), mdesc.c_str(), 0,
            &StandaloneModesExtension::on_setting_toggled_cb, binding_ptr);
    }
    return true;
}

bool StandaloneModesExtension::unregister_modifier(std::string_view owner_mod_id, std::string_view modifier_id) {
    bool was_enabled = false;
    std::string reg_id;
    std::string setting_id;
    std::vector<std::string> active_after;
    std::unique_ptr<SettingToggleBinding> removed_binding;
    {
        std::lock_guard lock(mutex_);
        auto it = modifiers_.find(std::string(modifier_id));
        if (it == modifiers_.end() || it->second.spec.builtin) return false;
        if (!owner_mod_id.empty() && it->second.spec.owner_mod_id != owner_mod_id) return false;
        was_enabled = it->second.enabled;
        reg_id = (it->first.find(':') != std::string::npos)
            ? it->first
            : (it->second.spec.owner_mod_id + ":" + it->first);
        setting_id = setting_id_for_modifier(it->first);
        if (auto sit = setting_bindings_.find(setting_id); sit != setting_bindings_.end()) {
            removed_binding = std::move(sit->second);
            setting_bindings_.erase(sit);
        }
        modifiers_.erase(it);

        for (auto& [_, st] : modifiers_) {
            if (!st.enabled) continue;
            for (const auto& req : st.spec.requires_ids) {
                if (req == modifier_id) {
                    st.enabled = false;
                    was_enabled = true;
                    break;
                }
            }
        }
        if (was_enabled) {
            for (const auto& [id, st] : modifiers_) {
                if (st.enabled) active_after.push_back(id);
            }
            std::sort(active_after.begin(), active_after.end());
        }
    }

    if (removed_binding && services_ && services_->settings_unregister_item) {
        (void)services_->settings_unregister_item(setting_id.c_str());
    }
    if (services_ && services_->registry_unregister_descriptor && !reg_id.empty()) {
        const std::string owner_str(owner_mod_id);
        (void)services_->registry_unregister_descriptor("modifier", reg_id.c_str(), owner_str.c_str());
    }
    if (was_enabled) notify_modifiers_changed(active_after);
    return true;
}

std::vector<ModifierState> StandaloneModesExtension::list_modifiers(
    std::optional<ArkModifierCategory> filter) const {
    std::lock_guard lock(mutex_);
    std::vector<ModifierState> out;
    for (const auto& [_, st] : modifiers_) {
        if (filter && st.spec.category != *filter) continue;
        out.push_back(st);
    }
    std::sort(out.begin(), out.end(), [](const ModifierState& a, const ModifierState& b) {
        if (a.spec.priority != b.spec.priority) return a.spec.priority < b.spec.priority;
        return a.spec.id < b.spec.id;
    });
    return out;
}

std::optional<ModifierState> StandaloneModesExtension::get_modifier(std::string_view modifier_id) const {
    std::lock_guard lock(mutex_);
    auto it = modifiers_.find(std::string(modifier_id));
    if (it == modifiers_.end()) return std::nullopt;
    return it->second;
}

std::vector<std::string> StandaloneModesExtension::active_modifier_ids() const {
    std::lock_guard lock(mutex_);
    std::vector<std::string> out;
    for (const auto& [id, st] : modifiers_) {
        if (st.enabled) out.push_back(id);
    }
    std::sort(out.begin(), out.end());
    return out;
}

bool StandaloneModesExtension::is_modifier_enabled(std::string_view modifier_id) const {
    std::lock_guard lock(mutex_);
    auto it = modifiers_.find(std::string(modifier_id));
    return it != modifiers_.end() && it->second.enabled;
}

bool StandaloneModesExtension::has_gameplay_affecting_modifiers() const {
    std::lock_guard lock(mutex_);
    for (const auto& [_, st] : modifiers_) {
        if (st.enabled && st.spec.affects_gameplay) return true;
    }
    return false;
}

std::vector<std::string> StandaloneModesExtension::list_conflicts_for(std::string_view modifier_id) const {
    std::lock_guard lock(mutex_);
    std::vector<std::string> out;
    auto it = modifiers_.find(std::string(modifier_id));
    if (it == modifiers_.end()) return out;
    for (const auto& [other_id, other] : modifiers_) {
        if (modifiers_conflict_locked(it->second.spec, other.spec)) out.push_back(other_id);
    }
    std::sort(out.begin(), out.end());
    return out;
}

ModifierToggleResult StandaloneModesExtension::set_modifier_enabled(std::string_view modifier_id,
                                                                    bool enabled,
                                                                    bool replace_conflicts) {
    ModifierToggleResult res;
    std::vector<std::string> active_after;
    std::vector<ModifierState> active_states;
    bool need_reapply_gameplay = false;
    bool need_latch_not_saved = false;

    {
        std::lock_guard lock(mutex_);
        auto it = modifiers_.find(std::string(modifier_id));
        if (it == modifiers_.end()) {
            res.error = "unknown modifier id";
            return res;
        }
        ModifierState& target = it->second;

        if (enabled) {
            if (target.spec.affects_gameplay &&
                sandbox_mode_.load(std::memory_order_acquire) != ARK_SANDBOX_OFFLINE) {
                res.error = "offline sandbox required for gameplay-affecting modifier";
                return res;
            }
            for (const auto& req : target.spec.requires_ids) {
                auto rit = modifiers_.find(req);
                if (rit == modifiers_.end() || !rit->second.enabled) {
                    res.error = "missing required active modifier: " + req;
                    return res;
                }
            }
            std::vector<std::string> conflicts;
            for (const auto& [other_id, other] : modifiers_) {
                if (other.enabled && modifiers_conflict_locked(target.spec, other.spec)) {
                    conflicts.push_back(other_id);
                }
            }
            std::sort(conflicts.begin(), conflicts.end());
            if (!conflicts.empty() && !replace_conflicts) {
                res.error = "modifier conflicts with active modifier: " + conflicts.front();
                return res;
            }
            for (const auto& cid : conflicts) {
                modifiers_[cid].enabled = false;
                res.disabled_conflicts.push_back(cid);
            }
            target.enabled = true;
            if (target.spec.affects_gameplay && gameplay_active_) {
                need_latch_not_saved = true;
            }
        } else {
            target.enabled = false;
            bool changed = true;
            while (changed) {
                changed = false;
                for (auto& [other_id, other] : modifiers_) {
                    if (!other.enabled) continue;
                    for (const auto& req : other.spec.requires_ids) {
                        auto rit = modifiers_.find(req);
                        if (rit == modifiers_.end() || !rit->second.enabled) {
                            other.enabled = false;
                            res.disabled_dependents.push_back(other_id);
                            changed = true;
                            break;
                        }
                    }
                }
            }
            std::sort(res.disabled_dependents.begin(), res.disabled_dependents.end());
        }

        for (const auto& [id, st] : modifiers_) {
            if (st.enabled) {
                active_after.push_back(id);
                active_states.push_back(st);
            }
        }
        std::sort(active_after.begin(), active_after.end());
        need_reapply_gameplay = gameplay_active_ && !replay_modifiers_;
        res.ok = true;
    }

    if (need_latch_not_saved && gameplay_ && gameplay_->latch_chart_not_saved) {
        (void)gameplay_->latch_chart_not_saved("modes:modifier");
    }
    sync_chart_compile_modifiers();
    if (need_reapply_gameplay) {
        clear_builtin_gameplay_modifiers();
        apply_builtin_gameplay_modifiers(active_states);
    }
    notify_modifiers_changed(active_after);
    return res;
}

bool StandaloneModesExtension::set_modifier_config(std::string_view modifier_id,
                                                   std::string_view key,
                                                   std::string_view value,
                                                   std::string* out_error) {
    if (key.empty() || key.size() > 64) return fail(out_error, "invalid modifier config key");
    if (value.size() > 256) return fail(out_error, "modifier config value too long");

    if (key == "ratio" || key == "pure_ms" || key == "far_ms" || key == "lost_ms" ||
        key == "target_delta_ms" || key == "scroll_speed_mul" || key == "score_multiplier") {
        std::string tmp(value);
        char* end = nullptr;
        const float v = std::strtof(tmp.c_str(), &end);
        if (end == tmp.c_str() || !std::isfinite(v)) return fail(out_error, "numeric modifier config must be finite");
        if (key == "ratio" && (v < 0.0f || v > 0.95f)) {
            return fail(out_error, "visibility ratio must be in [0.0, 0.95]");
        }
    }

    bool reapply = false;
    std::vector<ModifierState> active_states;
    {
        std::lock_guard lock(mutex_);
        auto it = modifiers_.find(std::string(modifier_id));
        if (it == modifiers_.end()) return fail(out_error, "unknown modifier id");
        it->second.config[std::string(key)] = std::string(value);
        if (gameplay_active_ && !replay_modifiers_ && it->second.enabled) {
            reapply = true;
            for (const auto& [_, st] : modifiers_) {
                if (st.enabled) active_states.push_back(st);
            }
        }
    }

    if (reapply) {
        clear_builtin_gameplay_modifiers();
        apply_builtin_gameplay_modifiers(active_states);
    }
    return true;
}

std::optional<std::string> StandaloneModesExtension::get_modifier_config(std::string_view modifier_id,
                                                                         std::string_view key) const {
    std::lock_guard lock(mutex_);
    auto it = modifiers_.find(std::string(modifier_id));
    if (it == modifiers_.end()) return std::nullopt;
    auto kit = it->second.config.find(std::string(key));
    if (kit == it->second.config.end()) return std::nullopt;
    return kit->second;
}

bool StandaloneModesExtension::begin_replay_modifiers(const char* const* ids, size_t count,
                                                     const ArkReplayModifierConfig* config, size_t config_count) {
    if ((count && !ids) || (config_count && !config) || count > 64 || config_count > 256 ||
        sandbox_mode() != ARK_SANDBOX_OFFLINE) return false;
    {
        std::lock_guard lock(mutex_);
        if (replay_modifiers_ || (active_run_ && active_run_->active)) return false;
        std::vector<ModifierState> recorded;
        for (size_t i = 0; i < count; ++i) {
            if (!ids[i]) return false;
            const auto it = modifiers_.find(ids[i]);
            if (it == modifiers_.end() || !it->second.spec.builtin) continue;
            if (std::ranges::any_of(recorded, [&](const auto& state) { return state.spec.id == ids[i]; })) continue;
            ModifierState state = it->second;
            state.enabled = true;
            state.config = state.spec.default_config;
            for (size_t j = 0; j < config_count; ++j) {
                const auto& item = config[j];
                if (!item.modifier_id || !item.key || !item.value || state.spec.id != item.modifier_id) continue;
                if (auto setting = state.config.find(item.key); setting != state.config.end()) {
                    setting->second = item.value;
                }
            }
            recorded.push_back(std::move(state));
        }
        replay_modifiers_ = std::move(recorded);
    }
    sync_chart_compile_modifiers();
    return true;
}

void StandaloneModesExtension::end_replay_modifiers() {
    {
        std::lock_guard lock(mutex_);
        if (!replay_modifiers_) return;
        replay_modifiers_.reset();
    }
    clear_builtin_gameplay_modifiers();
    sync_chart_compile_modifiers();
}

bool StandaloneModesExtension::effective_modifier_enabled_locked(std::string_view id) const {
    if (replay_modifiers_) {
        return std::ranges::any_of(*replay_modifiers_, [&](const auto& state) { return state.spec.id == id; });
    }
    const auto it = modifiers_.find(std::string(id));
    return it != modifiers_.end() && it->second.enabled;
}

void StandaloneModesExtension::sync_chart_compile_modifiers() {
    if (!chart_pipeline_) return;
    const bool offline = (sandbox_mode_.load(std::memory_order_acquire) == ARK_SANDBOX_OFFLINE);
    bool want_aff = false;
    bool want_sky = false;
    uint64_t cur_aff = 0;
    uint64_t cur_sky = 0;
    {
        std::lock_guard lock(mutex_);
        auto is_on = [&](const char* id) { return effective_modifier_enabled_locked(id); };
        want_aff = offline && (is_on("ark:mirror") || is_on("ark:random_lanes") || is_on("ark:s_random"));
        want_sky = offline && is_on("ark:sky_flip");
        cur_aff = aff_preprocessor_handle_;
        cur_sky = sky_ranges_handle_;
    }

    if (want_aff && cur_aff == 0 &&
        ARK_API_HAS_FIELD(chart_pipeline_, ArkChartPipelineAPI, register_aff_preprocessor) &&
        chart_pipeline_->register_aff_preprocessor) {
        const uint64_t h = chart_pipeline_->register_aff_preprocessor(
            kCallbackOwnerId, 100, &StandaloneModesExtension::chart_aff_preprocess_cb, this);
        std::lock_guard lock(mutex_);
        aff_preprocessor_handle_ = h;
    } else if (!want_aff && cur_aff != 0 && chart_pipeline_->unregister_callback) {
        (void)chart_pipeline_->unregister_callback(kCallbackOwnerId, cur_aff);
        std::lock_guard lock(mutex_);
        if (aff_preprocessor_handle_ == cur_aff) aff_preprocessor_handle_ = 0;
    }

    if (want_sky && cur_sky == 0 &&
        ARK_API_HAS_FIELD(chart_pipeline_, ArkChartPipelineAPI, register_sky_ranges) &&
        chart_pipeline_->register_sky_ranges) {
        const uint64_t h = chart_pipeline_->register_sky_ranges(
            kCallbackOwnerId, &StandaloneModesExtension::chart_sky_flip_ranges_cb, this);
        std::lock_guard lock(mutex_);
        sky_ranges_handle_ = h;
    } else if (!want_sky && cur_sky != 0 && chart_pipeline_->unregister_callback) {
        (void)chart_pipeline_->unregister_callback(kCallbackOwnerId, cur_sky);
        std::lock_guard lock(mutex_);
        if (sky_ranges_handle_ == cur_sky) sky_ranges_handle_ = 0;
    }
}

void StandaloneModesExtension::clear_chart_compile_modifiers() {
    uint64_t cur_aff = 0;
    uint64_t cur_sky = 0;
    {
        std::lock_guard lock(mutex_);
        cur_aff = aff_preprocessor_handle_;
        cur_sky = sky_ranges_handle_;
        aff_preprocessor_handle_ = 0;
        sky_ranges_handle_ = 0;
    }
    if (chart_pipeline_ && chart_pipeline_->unregister_callback) {
        if (cur_aff != 0) (void)chart_pipeline_->unregister_callback(kCallbackOwnerId, cur_aff);
        if (cur_sky != 0) (void)chart_pipeline_->unregister_callback(kCallbackOwnerId, cur_sky);
    }
}

// ============================================================================
// Gameplay Lifecycle Integration
// ============================================================================

void StandaloneModesExtension::apply_builtin_gameplay_modifiers(const std::vector<ModifierState>& active_mods) {
    bool want_autoplay = false;
    int32_t autoplay_delta = 0;
    bool want_timing = false;
    ArkTimingWindowOverride timing_ov{};
    bool want_sudden = false;
    bool want_hidden = false;
    float vis_ratio = 0.40f;
    bool any_gameplay = false;

    for (const auto& st : active_mods) {
        if (!st.enabled) continue;
        if (st.spec.affects_gameplay) any_gameplay = true;
        if (st.spec.id == "ark:autoplay") {
            want_autoplay = true;
            if (auto it = st.config.find("target_delta_ms"); it != st.config.end()) {
                autoplay_delta = std::clamp(parse_i32(it->second, 0), -100, 100);
            }
        } else if (st.spec.id == "ark:strict_timing") {
            want_timing = true;
            timing_ov.max_pure_ms = 18;
            timing_ov.pure_ms = 35;
            timing_ov.far_ms = 75;
            timing_ov.lost_ms = 100;
            if (auto it = st.config.find("pure_ms"); it != st.config.end()) {
                timing_ov.pure_ms = std::clamp(parse_i32(it->second, 35), 10, 120);
                timing_ov.max_pure_ms = std::max<int32_t>(5, timing_ov.pure_ms / 2);
            }
            if (auto it = st.config.find("far_ms"); it != st.config.end()) {
                timing_ov.far_ms = std::clamp(parse_i32(it->second, 75), timing_ov.pure_ms, 200);
            }
            if (auto it = st.config.find("lost_ms"); it != st.config.end()) {
                timing_ov.lost_ms = std::clamp(parse_i32(it->second, 100), timing_ov.far_ms, 250);
            }
        } else if (st.spec.id == "ark:sudden_plus") {
            want_sudden = true;
            if (auto it = st.config.find("ratio"); it != st.config.end()) {
                vis_ratio = std::clamp(parse_finite_float(it->second, 0.40f), 0.05f, 0.90f);
            }
        } else if (st.spec.id == "ark:hidden_plus") {
            want_hidden = true;
            if (auto it = st.config.find("ratio"); it != st.config.end()) {
                vis_ratio = std::clamp(parse_finite_float(it->second, 0.35f), 0.05f, 0.90f);
            }
        }
    }

    if (want_autoplay && gameplay_ && gameplay_->latch_chart_not_saved) {
        (void)gameplay_->latch_chart_not_saved("modes:autoplay");
    }
    if (any_gameplay && gameplay_ && gameplay_->latch_chart_not_saved) {
        (void)gameplay_->latch_chart_not_saved("modes:modifier");
    }

    if (want_autoplay && input_pipeline_ && input_pipeline_->set_autoplay &&
        sandbox_mode_.load(std::memory_order_acquire) == ARK_SANDBOX_OFFLINE) {
        if (input_pipeline_->set_autoplay(kCallbackOwnerId, true, autoplay_delta)) {
            std::lock_guard lock(mutex_);
            applied_autoplay_ = true;
        }
    }

    if (want_timing && input_pipeline_ && input_pipeline_->set_timing_window_override &&
        sandbox_mode_.load(std::memory_order_acquire) == ARK_SANDBOX_OFFLINE) {
        if (input_pipeline_->set_timing_window_override(kCallbackOwnerId, &timing_ov)) {
            std::lock_guard lock(mutex_);
            applied_timing_override_ = true;
        }
    }

    if ((want_sudden || want_hidden) && gameplay_ && gameplay_->add_note_render_transform) {
        const float cutoff_z = kLaneFarZ * (1.0f - vis_ratio);
        const float fade_start_z = kLaneFarZ * std::clamp(vis_ratio + 0.25f, 0.30f, 0.95f);
        const float fade_end_z = kLaneFarZ * std::clamp(vis_ratio * 0.35f, 0.05f, 0.50f);
        vis_params_.want_sudden.store(want_sudden, std::memory_order_release);
        vis_params_.cutoff_z.store(cutoff_z, std::memory_order_release);
        vis_params_.fade_start_z.store(fade_start_z, std::memory_order_release);
        vis_params_.fade_end_z.store(fade_end_z, std::memory_order_release);

        uint64_t oh = 0;
        if (chart_pipeline_ && chart_pipeline_->is_ready && chart_pipeline_->is_ready() &&
            chart_pipeline_->register_note_opacity_hook) {
            oh = chart_pipeline_->register_note_opacity_hook(
                kCallbackOwnerId, &StandaloneModesExtension::visibility_opacity_hook_cb, &vis_params_);
        }
        vis_params_.opacity_hook_active.store(oh != 0, std::memory_order_release);

        const uint64_t tid = gameplay_->add_note_render_transform(
            kCallbackOwnerId, 50, &StandaloneModesExtension::visibility_render_transform_cb, &vis_params_);
        std::lock_guard lock(mutex_);
        visibility_render_transform_id_ = tid;
        visibility_opacity_hook_id_ = oh;
    }
}

void StandaloneModesExtension::clear_builtin_gameplay_modifiers() {
    bool undo_autoplay = false;
    bool undo_timing = false;
    uint64_t tid = 0;
    uint64_t oh = 0;
    {
        std::lock_guard lock(mutex_);
        undo_autoplay = applied_autoplay_;
        undo_timing = applied_timing_override_;
        tid = visibility_render_transform_id_;
        oh = visibility_opacity_hook_id_;
        applied_autoplay_ = false;
        applied_timing_override_ = false;
        visibility_render_transform_id_ = 0;
        visibility_opacity_hook_id_ = 0;
    }
    vis_params_.opacity_hook_active.store(false, std::memory_order_release);
    if (undo_autoplay && input_pipeline_ && input_pipeline_->set_autoplay) {
        (void)input_pipeline_->set_autoplay(kCallbackOwnerId, false, 0);
    }
    if (undo_timing && input_pipeline_ && input_pipeline_->clear_timing_window_override) {
        (void)input_pipeline_->clear_timing_window_override(kCallbackOwnerId);
    }
    if (tid != 0 && gameplay_ && gameplay_->remove_note_render_transform) {
        (void)gameplay_->remove_note_render_transform(kCallbackOwnerId, tid);
    }
    if (oh != 0 && chart_pipeline_ && chart_pipeline_->unregister_callback) {
        (void)chart_pipeline_->unregister_callback(kCallbackOwnerId, oh);
    }
}

void StandaloneModesExtension::on_gameplay_enter(uint64_t root, std::string_view song_id, int32_t difficulty) {
    std::vector<ModifierState> active_mods;
    bool course_bound = false;
    float apply_hp = -1.0f;
    {
        std::lock_guard lock(mutex_);
        gameplay_active_ = true;
        if (replay_modifiers_) {
            active_mods = *replay_modifiers_;
        } else {
            for (const auto& [_, st] : modifiers_) {
                if (st.enabled) active_mods.push_back(st);
            }
        }
        if (active_run_ && active_run_->active &&
            active_run_->stage_index >= 0 &&
            static_cast<size_t>(active_run_->stage_index) < active_run_->resolved_stages.size()) {
            const auto& st = active_run_->resolved_stages[static_cast<size_t>(active_run_->stage_index)];
            if (st.song_id == song_id && st.difficulty == difficulty) {
                active_run_->active_root = root;
                active_run_->awaiting_next_stage = false;
                course_bound = true;
                if (active_run_->carryover_hp) apply_hp = active_run_->current_hp;
            }
        }
    }

    if (course_bound && gameplay_ && gameplay_->latch_chart_not_saved) {
        (void)gameplay_->latch_chart_not_saved("modes:custom_course");
    }
    if (course_bound && apply_hp >= 0.0f && gameplay_ && gameplay_->get_gameplay_snapshot && gameplay_->set_hp) {
        ArkGameplaySnapshot snap{};
        if (gameplay_->get_gameplay_snapshot(&snap) && snap.active) {
            (void)gameplay_->set_hp(apply_hp);
        }
    }
    if (!active_mods.empty()) {
        apply_builtin_gameplay_modifiers(active_mods);
    }
}

void StandaloneModesExtension::on_gameplay_exit(uint64_t root, const PlayResultInfo* result) {
    clear_builtin_gameplay_modifiers();

    std::optional<std::pair<std::string, ActiveCourseRun>> event_to_emit;
    {
        std::lock_guard lock(mutex_);
        gameplay_active_ = false;
        if (active_run_ && active_run_->active &&
            active_run_->active_root != kInvalidNodeHandle &&
            active_run_->active_root == root) {
            active_run_->active_root = kInvalidNodeHandle;
            if (!result) {
                active_run_->active = false;
                active_run_->failed = true;
                active_run_->awaiting_next_stage = false;
                auto prog = load_progress_locked(active_run_->course_id);
                prog.attempts += 1;
                prog.last_played_at = now_unix_sec();
                (void)save_progress_locked(prog);
                last_run_ = *active_run_;
                event_to_emit = std::make_pair(std::string("course_failed"), *active_run_);
                active_run_.reset();
            } else {
                const int32_t st_idx = active_run_->stage_index;
                CourseStageResult sr;
                sr.stage_index = st_idx;
                sr.song_id = result->song_id;
                sr.difficulty = result->difficulty;
                sr.score = result->score;
                sr.hp = std::clamp(std::isfinite(result->hp) ? result->hp : 0.0f, 0.0f, 100.0f);
                sr.max_combo = result->combo;
                sr.max_pure = result->max_pure;
                sr.pure = result->pure;
                sr.far = result->far;
                sr.lost = result->lost;

                const bool stage_survived = (active_run_->gauge_mode == ARK_COURSE_GAUGE_NORMAL)
                    ? (sr.hp >= 70.0f && result->cleared)
                    : (sr.hp > 0.0f && !result->track_lost);
                sr.cleared = stage_survived;

                active_run_->stage_results.push_back(sr);
                active_run_->total_score += sr.score;
                active_run_->max_combo = std::max(active_run_->max_combo, sr.max_combo);
                active_run_->total_max_pure += sr.max_pure;
                active_run_->total_pure += sr.pure;
                active_run_->total_far += sr.far;
                active_run_->total_lost += sr.lost;
                active_run_->current_hp = sr.hp;

                const size_t total_stages = active_run_->resolved_stages.size();
                if (!stage_survived) {
                    active_run_->active = false;
                    active_run_->failed = true;
                    active_run_->completed = false;
                    active_run_->grade = compute_course_grade(
                        active_run_->total_score, static_cast<int32_t>(total_stages));
                    auto prog = load_progress_locked(active_run_->course_id);
                    prog.attempts += 1;
                    prog.last_played_at = now_unix_sec();
                    (void)save_progress_locked(prog);
                    last_run_ = *active_run_;
                    event_to_emit = std::make_pair(std::string("course_failed"), *active_run_);
                    active_run_.reset();
                } else if (static_cast<size_t>(st_idx + 1) < total_stages) {
                    active_run_->stage_index = st_idx + 1;
                    active_run_->awaiting_next_stage = true;
                    event_to_emit = std::make_pair(std::string("stage_cleared"), *active_run_);
                } else {
                    const bool passed_final =
                        (active_run_->current_hp >= active_run_->min_hp_clear) &&
                        (active_run_->total_score >= active_run_->min_total_score);
                    active_run_->active = false;
                    active_run_->completed = passed_final;
                    active_run_->failed = !passed_final;
                    active_run_->awaiting_next_stage = false;
                    active_run_->grade = compute_course_grade(
                        active_run_->total_score, static_cast<int32_t>(total_stages));

                    auto prog = load_progress_locked(active_run_->course_id);
                    prog.attempts += 1;
                    prog.last_played_at = now_unix_sec();
                    if (passed_final) {
                        prog.cleared = true;
                        if (active_run_->total_score >= prog.best_total_score) {
                            prog.best_total_score = active_run_->total_score;
                            prog.best_grade = active_run_->grade;
                        }
                        if (active_run_->current_hp > prog.best_remaining_hp) {
                            prog.best_remaining_hp = active_run_->current_hp;
                        }
                        if (!active_run_->badge_label.empty()) {
                            prog.badge_earned = active_run_->badge_label;
                        }
                    }
                    (void)save_progress_locked(prog);
                    last_run_ = *active_run_;
                    event_to_emit = std::make_pair(
                        std::string(passed_final ? "course_cleared" : "course_failed"),
                        *active_run_);
                    active_run_.reset();
                }
            }
        }
    }

    if (event_to_emit) {
        notify_course_event(event_to_emit->first, event_to_emit->second);
    }
}

// ============================================================================
// Lua Callback Listeners & Mod Teardown
// ============================================================================

uint64_t StandaloneModesExtension::add_modifiers_changed_lua_listener(std::string mod_id, ArkLuaCallbackRef cb_ref) {
    if (cb_ref == ARK_INVALID_LUA_CALLBACK_REF) return 0;
    std::lock_guard lock(mutex_);
    const uint64_t id = next_listener_id_++;
    mod_listeners_.push_back({id, std::move(mod_id), cb_ref});
    return id;
}

bool StandaloneModesExtension::remove_modifiers_changed_lua_listener(uint64_t handle) {
    ArkLuaCallbackRef to_release = ARK_INVALID_LUA_CALLBACK_REF;
    {
        std::lock_guard lock(mutex_);
        for (auto it = mod_listeners_.begin(); it != mod_listeners_.end(); ++it) {
            if (it->id == handle) {
                to_release = it->cb_ref;
                mod_listeners_.erase(it);
                break;
            }
        }
    }
    if (to_release == ARK_INVALID_LUA_CALLBACK_REF) return false;
    if (sdk_.bound() && sdk_.lua() && sdk_.lua()->lua_release_callback) {
        sdk_.lua()->lua_release_callback(sdk_.ctx(), to_release);
    }
    return true;
}

uint64_t StandaloneModesExtension::add_course_event_lua_listener(std::string mod_id, ArkLuaCallbackRef cb_ref) {
    if (cb_ref == ARK_INVALID_LUA_CALLBACK_REF) return 0;
    std::lock_guard lock(mutex_);
    const uint64_t id = next_listener_id_++;
    course_listeners_.push_back({id, std::move(mod_id), cb_ref});
    return id;
}

bool StandaloneModesExtension::remove_course_event_lua_listener(uint64_t handle) {
    ArkLuaCallbackRef to_release = ARK_INVALID_LUA_CALLBACK_REF;
    {
        std::lock_guard lock(mutex_);
        for (auto it = course_listeners_.begin(); it != course_listeners_.end(); ++it) {
            if (it->id == handle) {
                to_release = it->cb_ref;
                course_listeners_.erase(it);
                break;
            }
        }
    }
    if (to_release == ARK_INVALID_LUA_CALLBACK_REF) return false;
    if (sdk_.bound() && sdk_.lua() && sdk_.lua()->lua_release_callback) {
        sdk_.lua()->lua_release_callback(sdk_.ctx(), to_release);
    }
    return true;
}

void StandaloneModesExtension::notify_modifiers_changed(const std::vector<std::string>& active_ids) {
    if (!sdk_.bound() || !sdk_.lua() || !sdk_.lua()->lua_invoke_callback) return;
    std::vector<ArkLuaCallbackRef> refs;
    {
        std::lock_guard lock(mutex_);
        refs.reserve(mod_listeners_.size());
        for (const auto& e : mod_listeners_) refs.push_back(e.cb_ref);
    }
    struct Payload {
        const ArkHostLuaBridgeAPI* lua;
        const std::vector<std::string>* ids;
    } payload{sdk_.lua(), &active_ids};

    for (const auto ref : refs) {
        (void)sdk_.lua()->lua_invoke_callback(
            sdk_.ctx(), ref,
            [](ArkLuaCallContext* call, void* ud) {
                auto* p = static_cast<Payload*>(ud);
                push_string_array_arg(call, p->lua, *p->ids);
            },
            &payload);
    }
}

void StandaloneModesExtension::notify_course_event(std::string_view event_type, const ActiveCourseRun& run) {
    if (!sdk_.bound() || !sdk_.lua() || !sdk_.lua()->lua_invoke_callback) return;
    std::vector<ArkLuaCallbackRef> refs;
    {
        std::lock_guard lock(mutex_);
        refs.reserve(course_listeners_.size());
        for (const auto& e : course_listeners_) refs.push_back(e.cb_ref);
    }
    struct Payload {
        const ArkHostLuaBridgeAPI* lua;
        std::string_view ev_type;
        const ActiveCourseRun* run;
    } payload{sdk_.lua(), event_type, &run};

    for (const auto ref : refs) {
        (void)sdk_.lua()->lua_invoke_callback(
            sdk_.ctx(), ref,
            [](ArkLuaCallContext* call, void* ud) {
                auto* p = static_cast<Payload*>(ud);
                const ArkValue ev = ark::sdk::val::string(p->ev_type);
                (void)p->lua->lua_push_result(call, &ev);
                push_course_run_arg(call, p->lua, *p->run);
            },
            &payload);
    }
}

void StandaloneModesExtension::unregister_mod(std::string_view mod_id) {
    if (mod_id.empty()) return;

    bool clear_overlay = false;
    bool abort_active = false;
    bool mods_changed = false;
    std::vector<std::string> active_after;
    std::vector<std::pair<std::string, std::string>> reg_removals;
    std::vector<std::pair<std::string, std::unique_ptr<SettingToggleBinding>>> removed_settings;
    std::vector<ArkLuaCallbackRef> release_refs;
    {
        std::lock_guard lock(mutex_);
        for (auto it = mod_listeners_.begin(); it != mod_listeners_.end();) {
            if (it->owner_mod_id == mod_id) {
                release_refs.push_back(it->cb_ref);
                it = mod_listeners_.erase(it);
            } else {
                ++it;
            }
        }
        for (auto it = course_listeners_.begin(); it != course_listeners_.end();) {
            if (it->owner_mod_id == mod_id) {
                release_refs.push_back(it->cb_ref);
                it = course_listeners_.erase(it);
            } else {
                ++it;
            }
        }
        if (presentation_owner_mod_ == mod_id) clear_overlay = true;
        if (active_run_ && active_run_->active && active_run_->owner_mod_id == mod_id) abort_active = true;

        for (auto it = courses_.begin(); it != courses_.end();) {
            if (it->second.owner_mod_id == mod_id) {
                const std::string rid = (it->first.find(':') != std::string::npos)
                    ? it->first
                    : (std::string(mod_id) + ":" + it->first);
                reg_removals.emplace_back("course", rid);
                if (selected_course_id_ == it->first) selected_course_id_.clear();
                it = courses_.erase(it);
            } else {
                ++it;
            }
        }
        if (selected_course_id_.empty() && !courses_.empty()) {
            selected_course_id_ = courses_.begin()->first;
        }

        std::unordered_set<std::string> removed_mods;
        for (auto it = modifiers_.begin(); it != modifiers_.end();) {
            if (!it->second.spec.builtin && it->second.spec.owner_mod_id == mod_id) {
                if (it->second.enabled) mods_changed = true;
                removed_mods.insert(it->first);
                const std::string sid = setting_id_for_modifier(it->first);
                if (auto sit = setting_bindings_.find(sid); sit != setting_bindings_.end()) {
                    removed_settings.emplace_back(sid, std::move(sit->second));
                    setting_bindings_.erase(sit);
                }
                const std::string rid = (it->first.find(':') != std::string::npos)
                    ? it->first
                    : (std::string(mod_id) + ":" + it->first);
                reg_removals.emplace_back("modifier", rid);
                it = modifiers_.erase(it);
            } else {
                ++it;
            }
        }
        if (!removed_mods.empty()) {
            for (auto& [_, st] : modifiers_) {
                if (!st.enabled) continue;
                for (const auto& req : st.spec.requires_ids) {
                    if (removed_mods.contains(req)) {
                        st.enabled = false;
                        mods_changed = true;
                        break;
                    }
                }
            }
        }
        if (mods_changed) {
            for (const auto& [id, st] : modifiers_) {
                if (st.enabled) active_after.push_back(id);
            }
            std::sort(active_after.begin(), active_after.end());
        }
    }

    if (sdk_.bound() && sdk_.lua() && sdk_.lua()->lua_release_callback) {
        for (const auto ref : release_refs) {
            if (ref != ARK_INVALID_LUA_CALLBACK_REF) sdk_.lua()->lua_release_callback(sdk_.ctx(), ref);
        }
    }
    if (services_ && services_->settings_unregister_item) {
        for (const auto& [sid, _] : removed_settings) {
            (void)services_->settings_unregister_item(sid.c_str());
        }
    }
    if (clear_overlay) clear_course_overlay();
    if (abort_active) (void)abort_course("mod_unloaded");
    if (services_ && services_->registry_unregister_descriptor) {
        const std::string owner_str(mod_id);
        for (const auto& [kind, rid] : reg_removals) {
            (void)services_->registry_unregister_descriptor(kind.c_str(), rid.c_str(), owner_str.c_str());
        }
    }
    if (mods_changed) notify_modifiers_changed(active_after);
}

} // namespace ark_modes_ext

ARK_SDK_PLUGIN_EXPORT uint32_t ark_mod_min_api_version(void) {
    return ARK_API_MAKE_VERSION(2u, 0u);
}

ARK_SDK_PLUGIN_EXPORT bool ark_mod_init(const ArkModContext* ctx,
                                        const ArkHostAPI* host,
                                        const ArkModMetadata** out_meta) {
    if (!ctx || !host || !out_meta ||
        !ARK_API_HAS_FIELD(host, ArkHostAPI, import_mod_api) ||
        !host->import_mod_api || !host->export_mod_api) {
        return false;
    }

    auto inst = std::make_unique<ark_modes_ext::StandaloneModesExtension>();
    ark_modes_ext::g_ext.store(inst.get(), std::memory_order_release);
    if (!inst->init(ctx, host)) {
        ark_modes_ext::g_ext.store(nullptr, std::memory_order_release);
        return false;
    }
    ark_modes_ext::g_owned_ext = std::move(inst);
    *out_meta = &ark_modes_ext::kMetadata;
    return true;
}

ARK_SDK_PLUGIN_EXPORT void ark_mod_shutdown(void) {
    auto inst = std::move(ark_modes_ext::g_owned_ext);
    ark_modes_ext::g_ext.store(nullptr, std::memory_order_release);
    if (inst) {
        inst->shutdown();
    }
}
