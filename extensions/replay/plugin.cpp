/**
 * Standalone First-Party Replay Recorder, Offline Player & Ghost/PB Pace Extension.
 *
 * Architectural invariant:
 *  - Compiles strictly against public C-ABI headers under `sdk/c_api/` ONLY.
 *  - ZERO includes from `core/`, `runtime/`, `bindings/`, or `lua.h`.
 *  - ZERO link dependencies against `ark_fabric`, `ark_loader`, `ark_kernel`, or `ark_runtime`.
 *  - Consumes kernel services exclusively via `ArkHostAPI` v2.0 (host-issued `ArkModContext*`,
 *    generation-checked `ArkSceneHandle`, zero-JSON binary ModBus events, and `ark:lua_bridge`)
 *    and ModBus domain tables (`ark:gameplay`, `ark:input_pipeline`, `ark:ui_tree`, `ark:geometry`,
 *    `ark:modes`).
 *  - Exports `("ark", "replay")` (`ArkReplayAPI` v1.0) onto ModBus, registers full `ark.replay.*`
 *    (27 functions) into Lua via `ark:lua_bridge`, and writes bit-exact `ARKREP01` v1 `.arkrep`
 *    binary archives (with IEEE 802.3 CRC32) & `pb_index.dat`.
 */

#include "replay_engine.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <memory>
#include <sstream>
#include <utility>

namespace ark_replay_ext {
namespace {

namespace fs = std::filesystem;

constexpr char kReplayMagic[8] = {'A', 'R', 'K', 'R', 'E', 'P', '0', '1'};
constexpr uint32_t kMaxSongIdBytes = 256;
constexpr uint32_t kMaxModifierIdBytes = 128;

bool fail(std::string* out_error, std::string_view msg) {
    if (out_error) *out_error = std::string(msg);
    return false;
}

uint32_t crc32_compute(const uint8_t* data, size_t len) noexcept {
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < len; ++i) {
        crc ^= data[i];
        for (int b = 0; b < 8; ++b) {
            const uint32_t mask = (crc & 1u) ? 0xEDB88320u : 0u;
            crc = (crc >> 1) ^ mask;
        }
    }
    return ~crc;
}

int64_t now_unix_sec() noexcept {
    using namespace std::chrono;
    return duration_cast<seconds>(system_clock::now().time_since_epoch()).count();
}

int32_t compute_ex_score(int32_t max_pure, int32_t pure) noexcept {
    return std::max<int32_t>(0, max_pure) * 2 + std::max<int32_t>(0, pure);
}

std::string difficulty_label(int32_t diff) {
    switch (diff) {
        case 0: return "PST";
        case 1: return "PRS";
        case 2: return "FTR";
        case 3: return "BYD";
        case 4: return "ETR";
        default: return "D" + std::to_string(diff);
    }
}

std::string format_score_grouped(int32_t score) {
    const bool neg = score < 0;
    const std::string raw = std::to_string(neg ? -static_cast<int64_t>(score) : static_cast<int64_t>(score));
    std::string out;
    out.reserve(raw.size() + raw.size() / 3 + 1);
    if (neg) out.push_back('-');
    const size_t n = raw.size();
    for (size_t i = 0; i < n; ++i) {
        if (i > 0 && ((n - i) % 3) == 0) out.push_back(',');
        out.push_back(raw[i]);
    }
    return out;
}

std::string format_duration_mmss(int32_t ms) {
    const int32_t sec = std::max<int32_t>(0, ms / 1000);
    const int32_t m = sec / 60;
    const int32_t s = sec % 60;
    char buf[32]{};
    std::snprintf(buf, sizeof(buf), "%02d:%02d", m, s);
    return std::string(buf);
}

std::string format_timestamp_short(int64_t unix_sec) {
    if (unix_sec <= 0) return "--";
    const std::time_t tt = static_cast<std::time_t>(unix_sec);
    std::tm tm_val{};
#if defined(_WIN32)
    if (localtime_s(&tm_val, &tt) != 0) return "--";
#else
    if (!localtime_r(&tt, &tm_val)) return "--";
#endif
    char buf[32]{};
    if (std::strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M", &tm_val) == 0) return "--";
    return std::string(buf);
}

std::string format_one_decimal(float v) {
    if (!std::isfinite(v)) return "0.0";
    char buf[32]{};
    std::snprintf(buf, sizeof(buf), "%.1f", static_cast<double>(v));
    return std::string(buf);
}

std::string gauge_mode_label(int32_t gauge_type) {
    // Native Arcaea gauge_type enum (0=Normal, 1=Easy, 2=Hard, 5=Conditional, 6..13=Survival variants).
    switch (gauge_type) {
        case 0: return "Normal";
        case 1: return "Easy";
        case 2: return "Hard";
        case 5: return "Conditional";
        case 6: return "Tempest";
        case 7: return "Fatalis";
        case 10: return "Insight";
        default:
            if (gauge_type < 0) return "未记录";
            return "Mode #" + std::to_string(gauge_type);
    }
}

bool has_recorded_gauge_context(const ReplaySummary& s) noexcept {
    return s.partner_id >= 0 || s.skill_sealed >= 0 || s.skill_active >= 0 ||
           s.scene_gauge_type >= 0 || s.effective_gauge_type >= 0;
}

bool is_survival_gauge_mode(int32_t gauge_type) noexcept {
    return gauge_type == 2 || (gauge_type >= 6 && gauge_type <= 13);
}

void copy_cstr(char* dst, size_t cap, std::string_view src) noexcept {
    if (!dst || cap == 0) return;
    const size_t n = std::min(src.size(), cap - 1);
    if (n > 0) std::memcpy(dst, src.data(), n);
    dst[n] = '\0';
}

bool is_safe_replay_id(std::string_view id) noexcept {
    if (id.empty() || id.size() > 96) return false;
    if (id.front() == '.' || id.find("..") != std::string_view::npos) return false;
    for (unsigned char c : id) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                        (c >= '0' && c <= '9') || c == '_' || c == '-';
        if (!ok) return false;
    }
    return true;
}

std::string sanitize_song_slug(std::string_view song_id) {
    std::string out;
    out.reserve(std::min<size_t>(song_id.size(), 32));
    for (unsigned char c : song_id) {
        if (out.size() >= 32) break;
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9') || c == '_' || c == '-') {
            out.push_back(static_cast<char>(c));
        } else {
            out.push_back('_');
        }
    }
    return out.empty() ? "song" : out;
}

std::string pb_key(std::string_view song_id, int32_t difficulty) {
    return std::string(song_id) + "#" + std::to_string(difficulty);
}

bool replace_replay_file(const fs::path& dst, std::string_view bytes) {
    auto tmp = dst;
    tmp += ".tmp";
    std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
    if (!out) return false;
    if (!bytes.empty()) out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    out.close();

    std::error_code ec;
    if (out) {
        fs::rename(tmp, dst, ec);
        if (!ec) return true;
    }
    fs::remove(tmp, ec);
    return false;
}

void write_u8(std::vector<uint8_t>& buf, uint8_t v) { buf.push_back(v); }
void write_u32(std::vector<uint8_t>& buf, uint32_t v) {
    buf.push_back(static_cast<uint8_t>(v & 0xFFu));
    buf.push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
    buf.push_back(static_cast<uint8_t>((v >> 16) & 0xFFu));
    buf.push_back(static_cast<uint8_t>((v >> 24) & 0xFFu));
}
void write_i32(std::vector<uint8_t>& buf, int32_t v) { write_u32(buf, static_cast<uint32_t>(v)); }
void write_u64(std::vector<uint8_t>& buf, uint64_t v) {
    for (int i = 0; i < 8; ++i) buf.push_back(static_cast<uint8_t>((v >> (i * 8)) & 0xFFu));
}
void write_i64(std::vector<uint8_t>& buf, int64_t v) { write_u64(buf, static_cast<uint64_t>(v)); }
void write_f32(std::vector<uint8_t>& buf, float v) {
    const float safe = std::isfinite(v) ? v : 0.0f;
    uint32_t bits = 0;
    std::memcpy(&bits, &safe, sizeof(bits));
    write_u32(buf, bits);
}
void write_str(std::vector<uint8_t>& buf, std::string_view s) {
    write_u32(buf, static_cast<uint32_t>(s.size()));
    buf.insert(buf.end(), s.begin(), s.end());
}

bool validate_recording_ids(std::string_view song_id, const std::vector<std::string>& modifiers,
                            std::string* out_error = nullptr) {
    if (song_id.empty()) return fail(out_error, "song_id required for replay recording");
    if (song_id.size() > kMaxSongIdBytes) {
        return fail(out_error, "song_id exceeds the 256-byte replay limit");
    }
    if (std::any_of(modifiers.begin(), modifiers.end(), [](const std::string& id) {
            return id.size() > kMaxModifierIdBytes;
        })) {
        return fail(out_error, "modifier_id exceeds the 128-byte replay limit");
    }
    return true;
}

struct BinReader {
    const uint8_t* data = nullptr;
    size_t size = 0;
    size_t pos = 0;

    bool read_u8(uint8_t& out) noexcept {
        if (pos + 1 > size) return false;
        out = data[pos++];
        return true;
    }
    bool read_u32(uint32_t& out) noexcept {
        if (pos + 4 > size) return false;
        out = static_cast<uint32_t>(data[pos]) |
              (static_cast<uint32_t>(data[pos + 1]) << 8) |
              (static_cast<uint32_t>(data[pos + 2]) << 16) |
              (static_cast<uint32_t>(data[pos + 3]) << 24);
        pos += 4;
        return true;
    }
    bool read_i32(int32_t& out) noexcept {
        uint32_t u = 0;
        if (!read_u32(u)) return false;
        out = static_cast<int32_t>(u);
        return true;
    }
    bool read_u64(uint64_t& out) noexcept {
        if (pos + 8 > size) return false;
        uint64_t v = 0;
        for (int i = 0; i < 8; ++i) v |= (static_cast<uint64_t>(data[pos + i]) << (i * 8));
        pos += 8;
        out = v;
        return true;
    }
    bool read_i64(int64_t& out) noexcept {
        uint64_t u = 0;
        if (!read_u64(u)) return false;
        out = static_cast<int64_t>(u);
        return true;
    }
    bool read_f32(float& out) noexcept {
        uint32_t bits = 0;
        if (!read_u32(bits)) return false;
        float v = 0.0f;
        std::memcpy(&v, &bits, sizeof(v));
        out = std::isfinite(v) ? v : 0.0f;
        return true;
    }
    bool read_str(std::string& out, uint32_t max_len = 65535) {
        uint32_t len = 0;
        if (!read_u32(len) || len > max_len || pos + len > size) return false;
        out.assign(reinterpret_cast<const char*>(data + pos), len);
        pos += len;
        return true;
    }
};

std::vector<uint8_t> serialize_binary(const ReplayData& data) {
    if (!is_safe_replay_id(data.summary.replay_id) ||
        !validate_recording_ids(data.summary.song_id, data.summary.active_modifiers)) {
        return {};
    }
    std::vector<uint8_t> payload;
    payload.reserve(256 + data.touches.size() * 21 + data.judgements.size() * 45 + data.checkpoints.size() * 36);
    write_u32(payload, kFormatVersion);
    write_str(payload, data.summary.replay_id);
    write_str(payload, data.summary.song_id);
    write_i32(payload, data.summary.difficulty);
    write_i64(payload, data.summary.recorded_at_unix);
    write_i32(payload, data.summary.duration_ms);
    write_u64(payload, data.summary.chart_revision);

    const uint32_t mod_cnt = static_cast<uint32_t>(std::min<size_t>(data.summary.active_modifiers.size(), 64));
    write_u32(payload, mod_cnt);
    for (uint32_t i = 0; i < mod_cnt; ++i) write_str(payload, data.summary.active_modifiers[i]);

    write_i32(payload, data.summary.total_score);
    write_i32(payload, data.summary.ex_score);
    write_i32(payload, data.summary.max_combo);
    write_i32(payload, data.summary.max_pure);
    write_i32(payload, data.summary.pure);
    write_i32(payload, data.summary.far);
    write_i32(payload, data.summary.lost);
    write_f32(payload, data.summary.final_hp);
    write_u8(payload, data.summary.cleared ? 1 : 0);
    write_f32(payload, data.summary.mean_delta_ms);
    write_f32(payload, data.summary.unstable_rate);

    const uint32_t t_cnt = static_cast<uint32_t>(std::min(data.touches.size(), kMaxTouchSamples));
    write_u32(payload, t_cnt);
    for (uint32_t i = 0; i < t_cnt; ++i) {
        const auto& t = data.touches[i];
        write_i32(payload, t.time_ms);
        write_u8(payload, t.phase);
        write_i64(payload, t.touch_id);
        write_f32(payload, t.x);
        write_f32(payload, t.y);
    }

    const uint32_t j_cnt = static_cast<uint32_t>(std::min(data.judgements.size(), kMaxJudgeSamples));
    write_u32(payload, j_cnt);
    for (uint32_t i = 0; i < j_cnt; ++i) {
        const auto& j = data.judgements[i];
        write_i32(payload, j.time_ms);
        write_i32(payload, j.note_time_ms);
        write_i32(payload, j.delta_ms);
        write_i32(payload, j.judge_type);
        write_i32(payload, j.early_late);
        write_u8(payload, j.note_kind);
        write_i32(payload, j.lane);
        write_i32(payload, j.score);
        write_i32(payload, j.combo);
        write_f32(payload, j.hp);
        write_f32(payload, j.x);
        write_f32(payload, j.y);
    }

    const uint32_t cp_cnt = static_cast<uint32_t>(std::min(data.checkpoints.size(), kMaxJudgeSamples));
    write_u32(payload, cp_cnt);
    for (uint32_t i = 0; i < cp_cnt; ++i) {
        const auto& cp = data.checkpoints[i];
        write_i32(payload, cp.time_ms);
        write_i32(payload, cp.score);
        write_i32(payload, cp.ex_score);
        write_i32(payload, cp.combo);
        write_f32(payload, cp.hp);
        write_i32(payload, cp.max_pure);
        write_i32(payload, cp.pure);
        write_i32(payload, cp.far);
        write_i32(payload, cp.lost);
    }

    // Format v2 trailer: partner character, skill seal/active state, and gauge mode.
    write_i32(payload, data.summary.partner_id);
    write_u8(payload, static_cast<uint8_t>(data.summary.skill_sealed));
    write_u8(payload, static_cast<uint8_t>(data.summary.skill_active));
    write_i32(payload, data.summary.scene_gauge_type);
    write_i32(payload, data.summary.effective_gauge_type);
    write_i32(payload, data.summary.gauge_visual);

    if (data.summary.format_version >= 3) {
        write_u8(payload, data.summary.not_saved ? 1u : 0u);
        write_u32(payload, static_cast<uint32_t>(data.summary.modifier_config.size()));
        for (const auto& item : data.summary.modifier_config) {
            write_str(payload, item.modifier_id);
            write_str(payload, item.key);
            write_str(payload, item.value);
        }
    }

    const uint32_t crc = crc32_compute(payload.data(), payload.size());
    std::vector<uint8_t> out;
    out.reserve(12 + payload.size());
    out.insert(out.end(), std::begin(kReplayMagic), std::end(kReplayMagic));
    write_u32(out, crc);
    out.insert(out.end(), payload.begin(), payload.end());
    return out;
}

std::optional<ReplayData> deserialize_binary(const uint8_t* bytes, size_t size, std::string* out_error = nullptr) {
    if (!bytes || size < 16) {
        fail(out_error, "replay data too short");
        return std::nullopt;
    }
    if (std::memcmp(bytes, kReplayMagic, sizeof(kReplayMagic)) != 0) {
        fail(out_error, "invalid replay magic header");
        return std::nullopt;
    }
    BinReader hdr{bytes + 8, size - 8, 0};
    uint32_t expected_crc = 0;
    if (!hdr.read_u32(expected_crc)) {
        fail(out_error, "truncated replay header");
        return std::nullopt;
    }
    if (crc32_compute(bytes + 12, size - 12) != expected_crc) {
        fail(out_error, "replay CRC32 integrity mismatch");
        return std::nullopt;
    }

    BinReader r{bytes + 12, size - 12, 0};
    ReplayData out;
    if (!r.read_u32(out.summary.format_version) ||
        out.summary.format_version < kMinSupportedFormatVersion ||
        out.summary.format_version > kFormatVersion) {
        fail(out_error, "unsupported replay format version");
        return std::nullopt;
    }
    if (!r.read_str(out.summary.replay_id, 128) ||
        !r.read_str(out.summary.song_id, kMaxSongIdBytes) ||
        !r.read_i32(out.summary.difficulty) ||
        !r.read_i64(out.summary.recorded_at_unix) ||
        !r.read_i32(out.summary.duration_ms) ||
        !r.read_u64(out.summary.chart_revision)) {
        fail(out_error, "corrupt replay metadata");
        return std::nullopt;
    }
    if (!is_safe_replay_id(out.summary.replay_id)) {
        fail(out_error, "unsafe replay_id in binary payload");
        return std::nullopt;
    }

    uint32_t mod_cnt = 0;
    if (!r.read_u32(mod_cnt) || mod_cnt > 64) {
        fail(out_error, "invalid modifier count in replay");
        return std::nullopt;
    }
    out.summary.active_modifiers.reserve(mod_cnt);
    for (uint32_t i = 0; i < mod_cnt; ++i) {
        std::string m;
        if (!r.read_str(m, kMaxModifierIdBytes)) {
            fail(out_error, "truncated modifier id in replay");
            return std::nullopt;
        }
        out.summary.active_modifiers.push_back(std::move(m));
    }

    uint8_t cleared_u8 = 0;
    if (!r.read_i32(out.summary.total_score) ||
        !r.read_i32(out.summary.ex_score) ||
        !r.read_i32(out.summary.max_combo) ||
        !r.read_i32(out.summary.max_pure) ||
        !r.read_i32(out.summary.pure) ||
        !r.read_i32(out.summary.far) ||
        !r.read_i32(out.summary.lost) ||
        !r.read_f32(out.summary.final_hp) ||
        !r.read_u8(cleared_u8) ||
        !r.read_f32(out.summary.mean_delta_ms) ||
        !r.read_f32(out.summary.unstable_rate)) {
        fail(out_error, "truncated replay summary");
        return std::nullopt;
    }
    out.summary.cleared = (cleared_u8 != 0);

    uint32_t t_cnt = 0;
    if (!r.read_u32(t_cnt) || t_cnt > kMaxTouchSamples) {
        fail(out_error, "invalid touch sample count");
        return std::nullopt;
    }
    out.touches.reserve(t_cnt);
    for (uint32_t i = 0; i < t_cnt; ++i) {
        ReplayTouchSample t;
        if (!r.read_i32(t.time_ms) || !r.read_u8(t.phase) || !r.read_i64(t.touch_id) ||
            !r.read_f32(t.x) || !r.read_f32(t.y)) {
            fail(out_error, "truncated touch stream");
            return std::nullopt;
        }
        out.touches.push_back(t);
    }

    uint32_t j_cnt = 0;
    if (!r.read_u32(j_cnt) || j_cnt > kMaxJudgeSamples) {
        fail(out_error, "invalid judgement sample count");
        return std::nullopt;
    }
    out.judgements.reserve(j_cnt);
    for (uint32_t i = 0; i < j_cnt; ++i) {
        ReplayJudgeSample j;
        if (!r.read_i32(j.time_ms) || !r.read_i32(j.note_time_ms) || !r.read_i32(j.delta_ms) ||
            !r.read_i32(j.judge_type) || !r.read_i32(j.early_late) || !r.read_u8(j.note_kind) ||
            !r.read_i32(j.lane) || !r.read_i32(j.score) || !r.read_i32(j.combo) ||
            !r.read_f32(j.hp) || !r.read_f32(j.x) || !r.read_f32(j.y)) {
            fail(out_error, "truncated judgement stream");
            return std::nullopt;
        }
        out.judgements.push_back(j);
    }

    uint32_t cp_cnt = 0;
    if (!r.read_u32(cp_cnt) || cp_cnt > kMaxJudgeSamples) {
        fail(out_error, "invalid checkpoint count");
        return std::nullopt;
    }
    out.checkpoints.reserve(cp_cnt);
    for (uint32_t i = 0; i < cp_cnt; ++i) {
        ReplayCheckpoint cp;
        if (!r.read_i32(cp.time_ms) || !r.read_i32(cp.score) || !r.read_i32(cp.ex_score) ||
            !r.read_i32(cp.combo) || !r.read_f32(cp.hp) || !r.read_i32(cp.max_pure) ||
            !r.read_i32(cp.pure) || !r.read_i32(cp.far) || !r.read_i32(cp.lost)) {
            fail(out_error, "truncated checkpoint stream");
            return std::nullopt;
        }
        out.checkpoints.push_back(cp);
    }

    if (out.summary.format_version >= 2) {
        uint8_t sealed_u8 = static_cast<uint8_t>(-1);
        uint8_t active_u8 = static_cast<uint8_t>(-1);
        if (!r.read_i32(out.summary.partner_id) ||
            !r.read_u8(sealed_u8) ||
            !r.read_u8(active_u8) ||
            !r.read_i32(out.summary.scene_gauge_type) ||
            !r.read_i32(out.summary.effective_gauge_type) ||
            !r.read_i32(out.summary.gauge_visual)) {
            fail(out_error, "truncated v2 replay gauge metadata");
            return std::nullopt;
        }
        out.summary.skill_sealed = static_cast<int8_t>(sealed_u8);
        out.summary.skill_active = static_cast<int8_t>(active_u8);
    }
    if (out.summary.format_version >= 3) {
        uint8_t not_saved = 0;
        uint32_t config_count = 0;
        if (!r.read_u8(not_saved) || not_saved > 1 || !r.read_u32(config_count) || config_count > 256) {
            fail(out_error, "invalid replay modifier metadata");
            return std::nullopt;
        }
        out.summary.not_saved = not_saved != 0;
        for (uint32_t i = 0; i < config_count; ++i) {
            ReplayModifierConfig item;
            if (!r.read_str(item.modifier_id, kMaxModifierIdBytes) || !r.read_str(item.key, 64) ||
                !r.read_str(item.value, 256)) {
                fail(out_error, "truncated replay modifier metadata");
                return std::nullopt;
            }
            out.summary.modifier_config.push_back(std::move(item));
        }
    }

    std::stable_sort(out.touches.begin(), out.touches.end(), [](const auto& a, const auto& b) {
        return a.time_ms < b.time_ms;
    });
    std::stable_sort(out.judgements.begin(), out.judgements.end(), [](const auto& a, const auto& b) {
        return a.time_ms < b.time_ms;
    });
    std::stable_sort(out.checkpoints.begin(), out.checkpoints.end(), [](const auto& a, const auto& b) {
        return a.time_ms < b.time_ms;
    });

    out.summary.touch_count = out.touches.size();
    out.summary.judge_count = out.judgements.size();
    return out;
}

ReplayCheckpoint sample_checkpoint_at(const std::vector<ReplayCheckpoint>& cps, int32_t time_ms) noexcept {
    ReplayCheckpoint zero{};
    if (cps.empty()) return zero;
    auto it = std::upper_bound(
        cps.begin(), cps.end(), time_ms,
        [](int32_t t, const ReplayCheckpoint& cp) { return t < cp.time_ms; });
    if (it == cps.begin()) return zero;
    return *(it - 1);
}

void count_judgement(JudgementCounts& counts, int32_t type, int32_t direction) {
    // Native judgement codes: MAX PURE, PURE, FAR, LOST. Direction: none, early, late.
    const bool early = direction == 1;
    switch (type) {
        case 0: ++counts[3]; break;
        case 1: ++counts[early ? 4 : direction == 2 ? 2 : 3]; break;
        case 2: ++counts[early ? 5 : 1]; break;
        case 3: ++counts[early ? 6 : 0]; break;
    }
}

std::atomic<StandaloneReplayExtension*> g_ext{nullptr};
std::unique_ptr<StandaloneReplayExtension> g_owned_ext;

} // namespace

StandaloneReplayExtension* active_extension() noexcept {
    return g_ext.load(std::memory_order_acquire);
}

bool StandaloneReplayExtension::init(const ArkModContext* ctx, const ArkHostAPI* host) {
    if (!sdk_.bind(ctx, host) || !sdk_.lifecycle()) return false;
    sandbox_mode_.store(sdk_.sandbox_mode(), std::memory_order_release);

    const std::string_view dir = sdk_.data_dir();
    if (!dir.empty()) {
        std::lock_guard lock(mutex_);
        default_replays_dir_ = std::string(dir);
        replays_dir_ = default_replays_dir_;
        std::error_code ec;
        fs::create_directories(replays_dir_, ec);
        load_pb_index_locked();
    }

    if (!refresh_domain_apis()) {
        sdk_.reset();
        return false;
    }

    auto se_sub = sdk_.on_scene_enter(
        [](const ArkSceneEventInfo* ev, void* ud) {
            if (ev && ud) static_cast<StandaloneReplayExtension*>(ud)->on_scene_enter(*ev);
        },
        this);
    auto sx_sub = sdk_.on_scene_exit(
        [](const ArkSceneEventInfo* ev, void* ud) {
            if (ev && ud) static_cast<StandaloneReplayExtension*>(ud)->on_scene_exit(*ev);
        },
        this);

    auto sub_bin = [&](const char* topic, ArkModBinaryEventCallback cb) -> bool {
        auto sub = sdk_.on_binary_event(topic, cb, this);
        if (!sub) return false;
        subs_.add(std::move(sub));
        return true;
    };

    const bool ok_scene = static_cast<bool>(se_sub) && static_cast<bool>(sx_sub);
    subs_.add(std::move(se_sub));
    subs_.add(std::move(sx_sub));

    const bool ok_subs =
        ok_scene &&
        sub_bin(ARK_EVENT_TOPIC_SANDBOX_CHANGED,
                [](const ArkModBinaryEvent* ev, void* ud) {
                    if (const auto* p = ark::sdk::decode_binary_event<ArkSandboxChangedEvent, ARK_EVENT_TAG_SANDBOX_CHANGED>(ev); p && ud) {
                        auto* self = static_cast<StandaloneReplayExtension*>(ud);
                        self->sandbox_mode_.store(p->mode, std::memory_order_release);
                        if (p->mode != ARK_SANDBOX_OFFLINE) self->stop_playback();
                    }
                }) &&
        sub_bin(ARK_EVENT_TOPIC_MOD_UNLOADED,
                [](const ArkModBinaryEvent* ev, void* ud) {
                    if (const auto* p = ark::sdk::decode_binary_event<ArkModUnloadedEvent, ARK_EVENT_TAG_MOD_UNLOADED>(ev); p && ud) {
                        static_cast<StandaloneReplayExtension*>(ud)->unregister_mod(p->mod_id);
                    }
                }) &&
        sub_bin(ARK_GAMEPLAY_TOPIC_CHART_READY,
                [](const ArkModBinaryEvent* ev, void* ud) {
                    if (const auto* p = ark::sdk::decode_binary_event<ArkGameplayChartReadyEvent, ARK_GAMEPLAY_TAG_CHART_READY>(ev); p && ud) {
                        static_cast<StandaloneReplayExtension*>(ud)->on_chart_ready(*p);
                    }
                }) &&
        sub_bin(ARK_GAMEPLAY_TOPIC_FRAME,
                [](const ArkModBinaryEvent* ev, void* ud) {
                    if (const auto* p = ark::sdk::decode_binary_event<ArkGameplayFrameEvent, ARK_GAMEPLAY_TAG_FRAME>(ev); p && ud) {
                        static_cast<StandaloneReplayExtension*>(ud)->on_gameplay_frame(p->snapshot);
                    }
                }) &&
        sub_bin(ARK_GAMEPLAY_TOPIC_NOTE_JUDGED,
                [](const ArkModBinaryEvent* ev, void* ud) {
                    if (const auto* p = ark::sdk::decode_binary_event<ArkGameplayNoteJudgedEvent, ARK_GAMEPLAY_TAG_NOTE_JUDGED>(ev); p && ud) {
                        static_cast<StandaloneReplayExtension*>(ud)->on_note_judged(*p);
                    }
                }) &&
        sub_bin(ARK_GAMEPLAY_TOPIC_TOUCH_SAMPLE,
                [](const ArkModBinaryEvent* ev, void* ud) {
                    if (const auto* p = ark::sdk::decode_binary_event<ArkGameplayTouchSampleEvent, ARK_GAMEPLAY_TAG_TOUCH_SAMPLE>(ev); p && ud) {
                        static_cast<StandaloneReplayExtension*>(ud)->on_touch_sample(*p);
                    }
                }) &&
        sub_bin(ARK_GAMEPLAY_TOPIC_EXIT,
                [](const ArkModBinaryEvent* ev, void* ud) {
                    if (const auto* p = ark::sdk::decode_binary_event<ArkGameplayExitEvent, ARK_GAMEPLAY_TAG_EXIT>(ev); p && ud) {
                        static_cast<StandaloneReplayExtension*>(ud)->on_gameplay_exit(*p);
                    }
                });

    if (!ok_subs) {
        shutdown();
        return false;
    }

    api_export_ = sdk_.export_api(ARK_REPLAY_API_NAME,
                                  ARK_REPLAY_API_VERSION,
                                  &kReplayApiTable,
                                  static_cast<uint32_t>(sizeof(ArkReplayAPI)));
    if (!api_export_) {
        shutdown();
        return false;
    }

    lua_registered_ = register_replay_lua_namespace(sdk_.ctx(), sdk_.lua());
    load_persisted_config();
    register_mod_settings();

    sdk_.log(ARK_LOG_INFO, kMetadata.id,
             lua_registered_
                 ? "Standalone C-ABI replay extension initialized (ArkReplayAPI + ark.replay.*)"
                 : "Standalone C-ABI replay extension initialized (ArkReplayAPI only; no Lua host attached)");
    return true;
}

void StandaloneReplayExtension::shutdown() {
    if (services_ && ARK_API_HAS_FIELD(services_, ArkRuntimeServicesAPI, settings_mod_clear_items) &&
        services_->settings_mod_clear_items) {
        (void)services_->settings_mod_clear_items(kMetadata.id, nullptr, nullptr);
    }
    {
        std::lock_guard lock(mutex_);
        replay_list_bindings_.clear();
        selected_replay_id_.clear();
    }
    stop_playback();
    destroy_ghost_hud();
    destroy_judgement_hud();

    std::vector<ArkLuaCallbackRef> refs_to_release;
    {
        std::lock_guard lock(mutex_);
        for (const auto& e : ghost_listeners_) refs_to_release.push_back(e.cb_ref);
        for (const auto& e : recorded_listeners_) refs_to_release.push_back(e.cb_ref);
        ghost_listeners_.clear();
        recorded_listeners_.clear();
    }

    if (sdk_.bound()) {
        if (sdk_.lua() && sdk_.lua()->lua_release_callback) {
            for (ArkLuaCallbackRef ref : refs_to_release) {
                sdk_.lua()->lua_release_callback(sdk_.ctx(), ref);
            }
        }
        if (lua_registered_) {
            unregister_replay_lua_namespace(sdk_.ctx(), sdk_.lua());
            lua_registered_ = false;
        }
    }
    api_export_.reset();
    subs_.clear();
    gameplay_ = nullptr;
    input_pipeline_ = nullptr;
    ui_tree_ = nullptr;
    geometry_ = nullptr;
    services_ = nullptr;
    platform_ = nullptr;
    sdk_.reset();
}

void StandaloneReplayExtension::set_auto_record(bool en) noexcept {
    auto_record_.store(en, std::memory_order_release);
}

bool StandaloneReplayExtension::is_auto_record_enabled() const noexcept {
    return auto_record_.load(std::memory_order_acquire);
}

bool StandaloneReplayExtension::is_recording() const {
    std::lock_guard lock(mutex_);
    return recording_;
}

std::string StandaloneReplayExtension::replays_dir() const {
    std::lock_guard lock(mutex_);
    return replays_dir_;
}

std::string StandaloneReplayExtension::default_replays_dir() const {
    std::lock_guard lock(mutex_);
    return default_replays_dir_;
}

bool StandaloneReplayExtension::set_replays_dir(std::string_view dir, std::string* out_error) {
    while (!dir.empty() && (dir.front() == ' ' || dir.front() == '\t' || dir.front() == '\r' || dir.front() == '\n')) {
        dir.remove_prefix(1);
    }
    while (!dir.empty() && (dir.back() == ' ' || dir.back() == '\t' || dir.back() == '\r' || dir.back() == '\n')) {
        dir.remove_suffix(1);
    }

    std::string target;
    {
        std::lock_guard lock(mutex_);
        target = dir.empty() ? default_replays_dir_ : std::string(dir);
    }
    if (target.empty()) {
        return fail(out_error, "replay directory path is empty");
    }
    std::error_code ec;
    fs::create_directories(target, ec);
    if (ec || !fs::is_directory(target, ec)) {
        return fail(out_error, "cannot create or access replay directory");
    }

    std::lock_guard lock(mutex_);
    if (replays_dir_ != target) {
        replays_dir_ = std::move(target);
        pending_saves_.clear();
        memory_replays_.clear();
        pb_index_.clear();
        load_pb_index_locked();
    }
    return true;
}

std::vector<std::string> StandaloneReplayExtension::snapshot_active_modifiers() const {
    const auto* modes = sdk_.import_api<ArkModesAPI>(ARK_MODES_API_MOD_ID, ARK_MODES_API_NAME,
                                                     ARK_MODES_API_MODIFIER_VISITOR_VERSION);
    if (!modes) return {};
    std::vector<std::string> out;
    if (ARK_API_HAS_FIELD(modes, ArkModesAPI, visit_active_modifiers) && modes->visit_active_modifiers) {
        modes->visit_active_modifiers(
            [](const char* id, void* ud) {
                if (id && ud) static_cast<std::vector<std::string>*>(ud)->emplace_back(id);
            },
            &out);
    }
    return out;
}

bool StandaloneReplayExtension::start_recording(std::string_view song_id,
                                                int32_t difficulty,
                                                uint64_t chart_revision,
                                                std::vector<std::string> active_modifiers,
                                                std::string* out_error) {
    if (!validate_recording_ids(song_id, active_modifiers, out_error)) return false;
    std::vector<ReplayModifierConfig> modifier_config;
    if (const auto* modes = sdk_.import_api<ArkModesAPI>(ARK_MODES_API_MOD_ID, ARK_MODES_API_NAME,
                                                         ARK_MODES_API_MODIFIER_VISITOR_VERSION);
        modes && modes->get_modifier_config) {
        constexpr const char* keys[] = {"ratio", "pure_ms", "far_ms", "lost_ms", "target_delta_ms"};
        for (const auto& id : active_modifiers) {
            for (const char* key : keys) {
                char value[257]{};
                if (modifier_config.size() < 256 && modes->get_modifier_config(id.c_str(), key, value, sizeof(value))) {
                    modifier_config.push_back({id, key, value});
                }
            }
        }
    }
    ArkGameplayGaugeContext gctx{};
    gctx.partner_id = -1;
    gctx.scene_gauge_type = -1;
    gctx.effective_gauge_type = -1;
    gctx.gauge_visual = -1;
    gctx.skill_sealed = -1;
    gctx.skill_active = -1;
    bool have_gctx = false;
    if (gameplay_ &&
        ARK_API_HAS_FIELD(gameplay_, ArkGameplayAPI, get_gauge_context) &&
        gameplay_->get_gauge_context) {
        have_gctx = gameplay_->get_gauge_context(&gctx);
    } else if (gameplay_ &&
               ARK_API_HAS_FIELD(gameplay_, ArkGameplayAPI, get_selected_partner) &&
               gameplay_->get_selected_partner) {
        const int32_t pid = gameplay_->get_selected_partner();
        if (pid >= 0) {
            gctx.partner_id = pid;
            have_gctx = true;
        }
    }

    std::lock_guard lock(mutex_);
    if (playback_active_) {
        return fail(out_error, "cannot record while replay playback is active");
    }
    const int64_t ts = now_unix_sec();
    const uint64_t seq = next_replay_seq_++;
    ReplayData rec{};
    rec.summary.format_version = kFormatVersion;
    rec.summary.replay_id = "rep_" + std::to_string(ts) + "_" + std::to_string(seq) +
                            "_" + sanitize_song_slug(song_id);
    rec.summary.song_id = std::string(song_id);
    rec.summary.difficulty = difficulty;
    rec.summary.recorded_at_unix = ts;
    rec.summary.chart_revision = chart_revision;
    rec.summary.active_modifiers = std::move(active_modifiers);
    rec.summary.modifier_config = std::move(modifier_config);
    if (have_gctx) {
        rec.summary.partner_id = gctx.partner_id;
        rec.summary.skill_sealed = gctx.skill_sealed;
        rec.summary.skill_active = gctx.skill_active;
        rec.summary.scene_gauge_type = gctx.scene_gauge_type;
        rec.summary.effective_gauge_type = gctx.effective_gauge_type;
        rec.summary.gauge_visual = gctx.gauge_visual;
    }
    active_rec_ = std::move(rec);
    recording_ = true;
    return true;
}

std::optional<ReplaySummary> StandaloneReplayExtension::stop_recording(bool save_to_disk,
                                                                       const ArkGameplaySnapshot* final_state,
                                                                       bool has_telemetry,
                                                                       double mean_delta_ms,
                                                                       double unstable_rate,
                                                                       bool not_saved) {
    ReplayData finished;
    std::optional<ReplaySummary> retried;
    {
        std::lock_guard lock(mutex_);
        if (recording_) {
            recording_ = false;
            finished = std::move(active_rec_);
            active_rec_ = ReplayData{};
        } else {
            if (!save_to_disk || pending_saves_.empty()) return std::nullopt;
            const auto& cached = memory_replays_.at(pending_saves_.front());
            if (!save_replay_locked(cached)) return std::nullopt;
            retried = cached.summary;
            pending_saves_.pop_front();
        }
    }
    if (retried) {
        notify_replay_recorded_listeners(*retried);
        return retried;
    }

    finished.summary.not_saved = not_saved;
    if (not_saved && !save_to_disk) return std::nullopt;
    if (final_state) {
        finished.summary.total_score = final_state->score;
        finished.summary.ex_score = compute_ex_score(final_state->max_pure, final_state->pure);
        finished.summary.max_combo = std::max(finished.summary.max_combo, final_state->combo);
        finished.summary.max_pure = final_state->max_pure;
        finished.summary.pure = final_state->pure;
        finished.summary.far = final_state->far;
        finished.summary.lost = final_state->lost;
        finished.summary.final_hp = std::isfinite(final_state->hp) ? final_state->hp : 0.0f;
        const bool survival = is_survival_gauge_mode(finished.summary.effective_gauge_type);
        finished.summary.cleared = (final_state->finished != 0) &&
                                   (survival ? (finished.summary.final_hp > 0.0f)
                                             : (finished.summary.final_hp >= 70.0f));
        finished.summary.duration_ms = std::max(finished.summary.duration_ms, final_state->time_ms);
    }
    if (has_telemetry) {
        finished.summary.mean_delta_ms = static_cast<float>(mean_delta_ms);
        finished.summary.unstable_rate = static_cast<float>(unstable_rate);
    }
    finished.summary.touch_count = finished.touches.size();
    finished.summary.judge_count = finished.judgements.size();

    std::stable_sort(finished.touches.begin(), finished.touches.end(), [](const auto& a, const auto& b) {
        return a.time_ms < b.time_ms;
    });
    std::stable_sort(finished.judgements.begin(), finished.judgements.end(), [](const auto& a, const auto& b) {
        return a.time_ms < b.time_ms;
    });
    std::stable_sort(finished.checkpoints.begin(), finished.checkpoints.end(),
                     [](const ReplayCheckpoint& a, const ReplayCheckpoint& b) {
                         return a.time_ms < b.time_ms;
                     });

    if (save_to_disk) {
        std::lock_guard lock(mutex_);
        const auto& id = finished.summary.replay_id;
        auto& cached = memory_replays_.insert_or_assign(id, finished).first->second;
        if (!save_replay_locked(cached)) {
            pending_saves_.push_back(id);
            return std::nullopt;
        }
    }
    notify_replay_recorded_listeners(finished.summary);
    return finished.summary;
}

std::vector<ReplaySummary> StandaloneReplayExtension::list_replays(std::string_view song_id_filter,
                                                                   int32_t difficulty_filter) const {
    std::unordered_map<std::string, ReplaySummary> merged;
    std::string dir;
    {
        std::lock_guard lock(mutex_);
        dir = replays_dir_;
        for (const auto& [id, data] : memory_replays_) {
            merged[id] = data.summary;
        }
    }

    if (!dir.empty()) {
        std::error_code ec;
        if (fs::exists(dir, ec) && fs::is_directory(dir, ec)) {
            for (const auto& entry : fs::directory_iterator(dir, ec)) {
                if (!entry.is_regular_file(ec)) continue;
                if (entry.path().extension() != ".arkrep") continue;
                const std::string stem = entry.path().stem().string();
                if (!is_safe_replay_id(stem) || merged.contains(stem)) continue;
                if (auto loaded = load_replay(stem)) {
                    merged[stem] = loaded->summary;
                }
            }
        }
    }

    std::vector<ReplaySummary> out;
    for (const auto& [_, s] : merged) {
        if (!song_id_filter.empty() && s.song_id != song_id_filter) continue;
        if (difficulty_filter >= 0 && s.difficulty != difficulty_filter) continue;
        out.push_back(s);
    }
    std::sort(out.begin(), out.end(), [](const ReplaySummary& a, const ReplaySummary& b) {
        if (a.recorded_at_unix != b.recorded_at_unix) return a.recorded_at_unix > b.recorded_at_unix;
        return a.replay_id < b.replay_id;
    });
    return out;
}

std::optional<ReplayData> StandaloneReplayExtension::load_replay(std::string_view replay_id,
                                                                 std::string* out_error) const {
    if (!is_safe_replay_id(replay_id)) {
        fail(out_error, "unsafe replay_id");
        return std::nullopt;
    }
    std::string dir;
    {
        std::lock_guard lock(mutex_);
        if (const auto it = memory_replays_.find(std::string(replay_id)); it != memory_replays_.end()) {
            return it->second;
        }
        dir = replays_dir_;
    }
    if (dir.empty()) {
        fail(out_error, "replay not found");
        return std::nullopt;
    }
    const fs::path p = fs::path(dir) / (std::string(replay_id) + ".arkrep");
    std::ifstream in(p, std::ios::binary);
    if (!in.is_open()) {
        fail(out_error, "replay file not found");
        return std::nullopt;
    }
    std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(in)),
                               std::istreambuf_iterator<char>());
    return deserialize_binary(bytes.data(), bytes.size(), out_error);
}

bool StandaloneReplayExtension::delete_replay(std::string_view replay_id) {
    if (!is_safe_replay_id(replay_id)) return false;
    std::lock_guard lock(mutex_);
    auto updated_index = pb_index_;
    const auto removed_entries = std::erase_if(updated_index, [&](const auto& entry) {
        return entry.second.replay_id == replay_id;
    });
    if (removed_entries > 0) {
        if (!save_pb_index_locked(updated_index)) return false;
        pb_index_ = std::move(updated_index);
    }

    bool removed_file = false;
    const std::string id(replay_id);
    if (!replays_dir_.empty()) {
        std::error_code ec;
        removed_file = fs::remove(fs::path(replays_dir_) / (id + ".arkrep"), ec);
        if (ec) return false;
    }
    std::erase(pending_saves_, id);
    return memory_replays_.erase(id) > 0 || removed_file;
}

bool StandaloneReplayExtension::get_pb_replay_id(std::string_view song_id, int32_t difficulty,
                                                 char* out, size_t cap) const {
    if (song_id.empty() || !out || cap == 0) return false;
    std::lock_guard lock(mutex_);
    const auto it = pb_index_.find(pb_key(song_id, difficulty));
    if (it == pb_index_.end()) return false;
    copy_cstr(out, cap, it->second.replay_id);
    return true;
}

std::optional<std::string> StandaloneReplayExtension::get_pb_replay_id_str(std::string_view song_id,
                                                                           int32_t difficulty) const {
    if (song_id.empty()) return std::nullopt;
    std::lock_guard lock(mutex_);
    const auto it = pb_index_.find(pb_key(song_id, difficulty));
    if (it == pb_index_.end()) return std::nullopt;
    return it->second.replay_id;
}

bool StandaloneReplayExtension::start_playback(std::string_view owner_mod_id,
                                               std::string_view replay_id,
                                               ReplayPlaybackOptions opts,
                                               std::string* out_error) {
    if (sandbox_mode_.load(std::memory_order_acquire) != ARK_SANDBOX_OFFLINE) {
        return fail(out_error, "replay playback requires ARK_SANDBOX_OFFLINE");
    }
    if (owner_mod_id.empty()) return fail(out_error, "owner_mod_id required");
    {
        std::lock_guard lock(mutex_);
        if (playback_active_ || recording_) return fail(out_error, "a recording or playback is already active");
    }
    auto loaded = load_replay(replay_id, out_error);
    if (!loaded) return false;

    const std::string song_id = loaded->summary.song_id;
    const int32_t diff = loaded->summary.difficulty;
    const auto* modes = sdk_.import_api<ArkModesAPI>(ARK_MODES_API_MOD_ID, ARK_MODES_API_NAME, ARK_MODES_API_VERSION);
    if (!modes || !ARK_API_HAS_FIELD(modes, ArkModesAPI, end_replay_modifiers) ||
        !modes->begin_replay_modifiers || !modes->end_replay_modifiers) {
        return fail(out_error, "recorded modifier playback is unavailable");
    }
    if (!input_pipeline_ || !ARK_API_HAS_FIELD(input_pipeline_, ArkInputPipelineAPI, set_playfield_participants) ||
        !input_pipeline_->start_replay_playback || !input_pipeline_->restore_replay_playback ||
        !input_pipeline_->set_playfield_participants) {
        return fail(out_error, "replay timeline driver is unavailable");
    }
    std::vector<ArkReplayJudgeEvent> judge_events;
    judge_events.reserve(loaded->judgements.size());
    for (const auto& j : loaded->judgements) {
        ArkReplayJudgeEvent ev{};
        ev.time_ms = j.time_ms;
        ev.note_time_ms = j.note_time_ms;
        ev.delta_ms = j.delta_ms;
        ev.judge_type = j.judge_type;
        ev.early_late = j.early_late;
        ev.note_kind = j.note_kind;
        ev.lane = j.lane;
        ev.x = j.x;
        ev.y = j.y;
        judge_events.push_back(ev);
    }
    std::vector<ReplayJudgementPrefix> prefixes(1);
    prefixes.reserve(loaded->judgements.size() + 1);
    for (const auto& j : loaded->judgements) {
        auto prefix = prefixes.back();
        count_judgement(prefix.counts, j.judge_type, j.early_late);
        prefix.max_combo = std::max(prefix.max_combo, j.combo);
        prefixes.push_back(prefix);
    }
    std::vector<const char*> ids;
    for (const auto& id : loaded->summary.active_modifiers) ids.push_back(id.c_str());
    std::vector<ArkReplayModifierConfig> config;
    for (const auto& item : loaded->summary.modifier_config) {
        config.push_back({item.modifier_id.c_str(), item.key.c_str(), item.value.c_str()});
    }
    if (!modes->begin_replay_modifiers(ids.data(), ids.size(), config.data(), config.size())) {
        return fail(out_error, "failed to prepare recorded modifiers");
    }
    if (!input_pipeline_->start_replay_playback(kMetadata.id, judge_events.data(), judge_events.size(), 0)) {
        modes->end_replay_modifiers();
        return fail(out_error, "failed to start the replay driver");
    }
    constexpr const char* participants[] = {"ark.modes"};
    if (!input_pipeline_->set_playfield_participants(kMetadata.id, participants, std::size(participants))) {
        (void)input_pipeline_->stop_replay_playback(kMetadata.id);
        modes->end_replay_modifiers();
        return fail(out_error, "failed to reserve the playback scene");
    }
    ArkGameplayGaugeContext recorded_gauge{};
    recorded_gauge.partner_id = loaded->summary.partner_id;
    recorded_gauge.scene_gauge_type = loaded->summary.scene_gauge_type;
    recorded_gauge.effective_gauge_type = loaded->summary.effective_gauge_type;
    recorded_gauge.gauge_visual = loaded->summary.gauge_visual;
    recorded_gauge.skill_sealed = loaded->summary.skill_sealed;
    recorded_gauge.skill_active = loaded->summary.skill_active;
    recorded_gauge.valid = has_recorded_gauge_context(loaded->summary) ? 1u : 0u;

    {
        std::lock_guard lock(mutex_);
        playback_active_ = true;
        playback_free_camera_ = opts.free_camera;
        playback_applied_driver_ = true;
        playback_applied_modes_ = true;
        playback_applied_gauge_override_ = false;
        free_camera_pose_ = {};
        playback_owner_mod_ = std::string(owner_mod_id);
        playback_data_ = std::move(*loaded);
        playback_prefix_ = std::move(prefixes);
        pending_playback_seek_ms_ = opts.launch_song ? std::max(0, opts.start_ms) : 0;
        touch_cursor_ = 0;
        judge_cursor_ = 0;
        last_playback_time_ms_ = -2147483647;
        playback_active_touches_.clear();

        playback_state_ = ReplayPlaybackState{};
        playback_state_.active = true;
        playback_state_.free_camera = opts.free_camera;
        playback_state_.owner_mod_id = playback_owner_mod_;
        playback_state_.replay_id = playback_data_.summary.replay_id;
        playback_state_.song_id = song_id;
        playback_state_.difficulty = diff;
        playback_state_.duration_ms = playback_data_.summary.duration_ms;

        playback_snap_ = ArkReplayPlaybackSnapshot{};
        playback_snap_.active = true;
        playback_snap_.free_camera = opts.free_camera;
        playback_snap_.difficulty = diff;
        playback_snap_.duration_ms = playback_data_.summary.duration_ms;
        copy_cstr(playback_snap_.replay_id, sizeof(playback_snap_.replay_id), playback_data_.summary.replay_id);
        copy_cstr(playback_snap_.song_id, sizeof(playback_snap_.song_id), song_id);

    }
    destroy_ghost_hud();
    if (services_ && ARK_API_HAS_FIELD(services_, ArkRuntimeServicesAPI, pause_add_timeline_button) &&
        services_->pause_add_timeline_button) {
        pause_timeline_button_ = services_->pause_add_timeline_button(
            kMetadata.id, "playback_timeline", "回放进度",
            [](int32_t* current, int32_t* duration, void* ud) {
                const auto snap = static_cast<StandaloneReplayExtension*>(ud)->playback_state();
                *current = snap.time_ms;
                *duration = snap.duration_ms;
                return snap.active;
            },
            [](int32_t target, void* ud) {
                auto* self = static_cast<StandaloneReplayExtension*>(ud);
                if (self->seek_playback(target)) return true;
                if (self->platform_ && self->platform_->show_toast) {
                    self->platform_->show_toast("无法跳转回放，已保留当前位置", 1);
                }
                return false;
            }, this);
    }

    if (gameplay_ && ARK_API_HAS_FIELD(gameplay_, ArkGameplayAPI, latch_chart_not_saved) &&
        gameplay_->latch_chart_not_saved) {
        (void)gameplay_->latch_chart_not_saved("replay:playback");
    }
    // Reconstruct the exact partner, skill seal state, and gauge mode recorded in this replay
    // (applied temporarily in-memory for the replay GameScene; restored on stop_playback / scene exit).
    // Do NOT call set_game_input_blocked() here — AdvancedInputService suppresses note-playfield
    // touches inside GameModel so Arcaea's native Pause button & Back key remain usable.
    if (recorded_gauge.valid != 0 && gameplay_ &&
        ARK_API_HAS_FIELD(gameplay_, ArkGameplayAPI, set_next_launch_gauge_override) &&
        gameplay_->set_next_launch_gauge_override) {
        if (gameplay_->set_next_launch_gauge_override(&recorded_gauge)) {
            std::lock_guard lock(mutex_);
            playback_applied_gauge_override_ = true;
        }
    }
    if (opts.launch_song) {
        if (!gameplay_ || !gameplay_->launch_song || !gameplay_->launch_song(song_id.c_str(), diff, 0)) {
            stop_playback();
            return fail(out_error, "failed to launch replay chart");
        }
    } else if (opts.start_ms > 0 && !seek_playback(opts.start_ms, out_error)) {
        stop_playback();
        return false;
    }
    return true;
}

void StandaloneReplayExtension::stop_playback() {
    bool undo_driver = false;
    bool clear_gauge_ov = false;
    bool reset_cam = false;
    bool clear_modes = false;
    {
        std::lock_guard lock(mutex_);
        if (!playback_active_) return;
        playback_active_ = false;
        undo_driver = playback_applied_driver_;
        clear_gauge_ov = playback_applied_gauge_override_;
        reset_cam = playback_free_camera_;
        clear_modes = std::exchange(playback_applied_modes_, false);
        playback_applied_driver_ = false;
        playback_applied_gauge_override_ = false;
        playback_free_camera_ = false;
        free_camera_pose_ = {};
        playback_owner_mod_.clear();
        playback_data_ = ReplayData{};
        playback_prefix_.clear();
        pending_playback_seek_ms_ = 0;
        touch_cursor_ = 0;
        judge_cursor_ = 0;
        last_playback_time_ms_ = -2147483647;
        playback_active_touches_.clear();
        playback_state_ = ReplayPlaybackState{};
        playback_snap_ = ArkReplayPlaybackSnapshot{};
    }
    if (pause_timeline_button_ && services_ && services_->pause_remove_timeline_button) {
        services_->pause_remove_timeline_button(kMetadata.id, std::exchange(pause_timeline_button_, 0));
    }
    if (undo_driver && input_pipeline_ &&
        ARK_API_HAS_FIELD(input_pipeline_, ArkInputPipelineAPI, stop_replay_playback) &&
        input_pipeline_->stop_replay_playback) {
        (void)input_pipeline_->stop_replay_playback(kMetadata.id);
    }
    if (clear_gauge_ov && gameplay_ &&
        ARK_API_HAS_FIELD(gameplay_, ArkGameplayAPI, clear_gauge_override) &&
        gameplay_->clear_gauge_override) {
        gameplay_->clear_gauge_override();
    }
    if (clear_modes) {
        if (const auto* modes = sdk_.import_api<ArkModesAPI>(ARK_MODES_API_MOD_ID, ARK_MODES_API_NAME,
                                                             ARK_MODES_API_VERSION);
            modes && modes->end_replay_modifiers) {
            modes->end_replay_modifiers();
        }
    }
    if (reset_cam) {
        apply_free_camera_unlocked(false, FreeCameraPose{});
    }
    update_judgement_hud();
}

bool StandaloneReplayExtension::seek_playback(int32_t target_ms, std::string* out_error) {
    if (sandbox_mode_.load(std::memory_order_acquire) != ARK_SANDBOX_OFFLINE) {
        return fail(out_error, "replay seek requires ARK_SANDBOX_OFFLINE");
    }
    ArkReplaySeekState state{};
    bool have_state = false;
    {
        std::lock_guard lock(mutex_);
        if (!playback_active_) return fail(out_error, "no active replay playback");
        target_ms = std::clamp(target_ms, 0, std::max(0, playback_state_.duration_ms));
        const auto& checkpoints = playback_data_.checkpoints;
        have_state = !checkpoints.empty() && checkpoints.front().time_ms <= target_ms;
        const auto cp = sample_checkpoint_at(checkpoints, target_ms);
        const auto& judgements = playback_data_.judgements;
        const auto cursor = std::upper_bound(judgements.begin(), judgements.end(), target_ms,
            [](int32_t target, const auto& judgement) { return target < judgement.time_ms; });
        const auto& prefix = playback_prefix_[static_cast<size_t>(cursor - judgements.begin())];
        state = {cp.score, cp.combo, prefix.max_combo, cp.max_pure, cp.pure, cp.far, cp.lost, cp.hp,
                 prefix.counts[4], prefix.counts[2], prefix.counts[5], prefix.counts[1]};
    }
    if (!input_pipeline_->restore_replay_playback(kMetadata.id, target_ms, have_state ? &state : nullptr)) {
        return fail(out_error, "could not restore the replay timeline");
    }
    {
        std::lock_guard lock(mutex_);
        if (!playback_active_) return false;
        update_playback_cursors_locked(target_ms, true);
    }
    update_judgement_hud();
    return true;
}

bool StandaloneReplayExtension::set_free_camera(bool enabled, std::string* out_error) {
    FreeCameraPose pose;
    {
        std::lock_guard lock(mutex_);
        if (enabled && !playback_active_) {
            return fail(out_error, "free camera requires active offline replay playback");
        }
        playback_free_camera_ = enabled;
        playback_state_.free_camera = enabled;
        playback_snap_.free_camera = enabled;
        pose = free_camera_pose_;
    }
    apply_free_camera_unlocked(enabled, pose);
    return true;
}

bool StandaloneReplayExtension::set_free_camera_pose(const FreeCameraPose& pose, std::string* out_error) {
    if (!std::isfinite(pose.pos_x) || !std::isfinite(pose.pos_y) || !std::isfinite(pose.pos_z) ||
        !std::isfinite(pose.rot_x) || !std::isfinite(pose.rot_y) || !std::isfinite(pose.rot_z)) {
        return fail(out_error, "free camera pose must have finite coordinates");
    }
    {
        std::lock_guard lock(mutex_);
        if (!playback_active_ || !playback_free_camera_) {
            return fail(out_error, "free camera mode is not active");
        }
        free_camera_pose_ = pose;
    }
    apply_free_camera_unlocked(true, pose);
    return true;
}

bool StandaloneReplayExtension::get_playback_snapshot(ArkReplayPlaybackSnapshot* out) const {
    if (!out) return false;
    std::lock_guard lock(mutex_);
    *out = playback_snap_;
    return true;
}

ReplayPlaybackState StandaloneReplayExtension::playback_state() const {
    std::lock_guard lock(mutex_);
    return playback_state_;
}

void StandaloneReplayExtension::set_auto_pb_ghost(bool en) noexcept {
    auto_pb_ghost_.store(en, std::memory_order_release);
}

bool StandaloneReplayExtension::is_auto_pb_ghost_enabled() const noexcept {
    return auto_pb_ghost_.load(std::memory_order_acquire);
}

void StandaloneReplayExtension::set_ghost_hud_enabled(bool en) {
    ghost_hud_enabled_.store(en, std::memory_order_release);
    if (!en) destroy_ghost_hud();
}

bool StandaloneReplayExtension::is_ghost_hud_enabled() const noexcept {
    return ghost_hud_enabled_.load(std::memory_order_acquire);
}

bool StandaloneReplayExtension::load_ghost(std::string_view owner_mod_id,
                                           std::string_view replay_id,
                                           std::string_view label,
                                           std::string* out_error) {
    auto loaded = load_replay(replay_id, out_error);
    if (!loaded) return false;
    std::lock_guard lock(mutex_);
    ghost_active_ = true;
    ghost_owner_mod_ = std::string(owner_mod_id);
    ghost_label_ = label.empty() ? ("GHOST " + loaded->summary.replay_id) : std::string(label);
    ghost_data_ = std::move(*loaded);
    last_ghost_pace_ = ArkGhostPaceSnapshot{};
    last_ghost_pace_.active = true;
    copy_cstr(last_ghost_pace_.ghost_id, sizeof(last_ghost_pace_.ghost_id), ghost_data_.summary.replay_id);
    copy_cstr(last_ghost_pace_.ghost_label, sizeof(last_ghost_pace_.ghost_label), ghost_label_);
    has_last_emitted_pace_ = false;
    return true;
}

void StandaloneReplayExtension::clear_ghost() {
    {
        std::lock_guard lock(mutex_);
        ghost_active_ = false;
        ghost_owner_mod_.clear();
        ghost_label_.clear();
        ghost_data_ = ReplayData{};
        last_ghost_pace_ = ArkGhostPaceSnapshot{};
        has_last_emitted_pace_ = false;
    }
    destroy_ghost_hud();
}

bool StandaloneReplayExtension::get_ghost_pace(ArkGhostPaceSnapshot* out) const {
    if (!out) return false;
    std::lock_guard lock(mutex_);
    *out = last_ghost_pace_;
    return true;
}

uint64_t StandaloneReplayExtension::add_ghost_update_listener(std::string_view owner_mod_id,
                                                              ArkLuaCallbackRef cb_ref) {
    std::lock_guard lock(mutex_);
    const uint64_t h = next_listener_handle_++;
    ghost_listeners_.push_back(LuaListenerEntry{h, std::string(owner_mod_id), cb_ref});
    return h;
}

bool StandaloneReplayExtension::remove_ghost_update_listener(uint64_t handle) {
    ArkLuaCallbackRef to_release = ARK_INVALID_LUA_CALLBACK_REF;
    {
        std::lock_guard lock(mutex_);
        auto it = std::find_if(ghost_listeners_.begin(), ghost_listeners_.end(),
                               [handle](const LuaListenerEntry& e) { return e.handle == handle; });
        if (it == ghost_listeners_.end()) return false;
        to_release = it->cb_ref;
        ghost_listeners_.erase(it);
    }
    if (to_release != ARK_INVALID_LUA_CALLBACK_REF && sdk_.bound() && sdk_.lua() &&
        sdk_.lua()->lua_release_callback) {
        sdk_.lua()->lua_release_callback(sdk_.ctx(), to_release);
    }
    return true;
}

uint64_t StandaloneReplayExtension::add_replay_recorded_listener(std::string_view owner_mod_id,
                                                                 ArkLuaCallbackRef cb_ref) {
    std::lock_guard lock(mutex_);
    const uint64_t h = next_listener_handle_++;
    recorded_listeners_.push_back(LuaListenerEntry{h, std::string(owner_mod_id), cb_ref});
    return h;
}

bool StandaloneReplayExtension::remove_replay_recorded_listener(uint64_t handle) {
    ArkLuaCallbackRef to_release = ARK_INVALID_LUA_CALLBACK_REF;
    {
        std::lock_guard lock(mutex_);
        auto it = std::find_if(recorded_listeners_.begin(), recorded_listeners_.end(),
                               [handle](const LuaListenerEntry& e) { return e.handle == handle; });
        if (it == recorded_listeners_.end()) return false;
        to_release = it->cb_ref;
        recorded_listeners_.erase(it);
    }
    if (to_release != ARK_INVALID_LUA_CALLBACK_REF && sdk_.bound() && sdk_.lua() &&
        sdk_.lua()->lua_release_callback) {
        sdk_.lua()->lua_release_callback(sdk_.ctx(), to_release);
    }
    return true;
}

void StandaloneReplayExtension::unregister_mod(std::string_view mod_id) {
    if (mod_id.empty()) return;
    bool stop_pb = false;
    bool drop_ghost = false;
    std::vector<ArkLuaCallbackRef> to_release;
    {
        std::lock_guard lock(mutex_);
        if (playback_active_ && playback_owner_mod_ == mod_id) stop_pb = true;
        if (ghost_active_ && ghost_owner_mod_ == mod_id) drop_ghost = true;
        auto prune = [&](std::vector<LuaListenerEntry>& vec) {
            for (auto it = vec.begin(); it != vec.end();) {
                if (it->owner_mod_id == mod_id) {
                    to_release.push_back(it->cb_ref);
                    it = vec.erase(it);
                } else {
                    ++it;
                }
            }
        };
        prune(ghost_listeners_);
        prune(recorded_listeners_);
    }
    if (sdk_.bound() && sdk_.lua() && sdk_.lua()->lua_release_callback) {
        for (ArkLuaCallbackRef ref : to_release) {
            sdk_.lua()->lua_release_callback(sdk_.ctx(), ref);
        }
    }
    if (stop_pb) stop_playback();
    if (drop_ghost) clear_ghost();
}

bool StandaloneReplayExtension::refresh_domain_apis() {
    if (!sdk_.bound()) return false;

    gameplay_ = sdk_.import_api<ArkGameplayAPI>(ARK_GAMEPLAY_API_MOD_ID, ARK_GAMEPLAY_API_NAME,
                                                (1u << 16) | 0u);
    if (!gameplay_) return false;

    input_pipeline_ = sdk_.import_api<ArkInputPipelineAPI>(ARK_INPUT_PIPELINE_API_MOD_ID,
                                                           ARK_INPUT_PIPELINE_API_NAME,
                                                           (1u << 16) | 0u);
    ui_tree_ = sdk_.import_api<ArkUiTreeAPI>(ARK_UI_TREE_API_MOD_ID, ARK_UI_TREE_API_NAME,
                                             ARK_UI_TREE_API_VERSION);
    geometry_ = sdk_.import_api<ArkGeometryAPI>(ARK_GEOMETRY_API_MOD_ID, ARK_GEOMETRY_API_NAME,
                                                ARK_GEOMETRY_API_VERSION);
    services_ = sdk_.import_api<ArkRuntimeServicesAPI>(ARK_RUNTIME_SERVICES_API_MOD_ID,
                                                       ARK_RUNTIME_SERVICES_API_NAME,
                                                       (1u << 16) | 3u);
    platform_ = sdk_.import_api<ArkPlatformBridgeAPI>(ARK_PLATFORM_BRIDGE_API_MOD_ID,
                                                      ARK_PLATFORM_BRIDGE_API_NAME,
                                                      ARK_PLATFORM_BRIDGE_API_VERSION);
    return true;
}

void StandaloneReplayExtension::load_persisted_config() {
    if (!services_) return;
    if (services_->storage_get_bool) {
        bool val = false;
        if (services_->storage_get_bool(kMetadata.id, "auto_record", &val)) {
            auto_record_.store(val, std::memory_order_release);
        }
        if (services_->storage_get_bool(kMetadata.id, "save_not_saved", &val)) {
            save_not_saved_.store(val, std::memory_order_release);
        }
        if (services_->storage_get_bool(kMetadata.id, "judgement_hud", &val)) {
            judgement_hud_enabled_.store(val, std::memory_order_release);
        }
        if (services_->storage_get_bool(kMetadata.id, "auto_pb_ghost", &val)) {
            auto_pb_ghost_.store(val, std::memory_order_release);
        }
        if (services_->storage_get_bool(kMetadata.id, "ghost_hud", &val)) {
            ghost_hud_enabled_.store(val, std::memory_order_release);
        }
    }
    if (services_->storage_get_string) {
        char buf[1024]{};
        size_t len = 0;
        if (services_->storage_get_string(kMetadata.id, "replays_dir", buf, sizeof(buf), &len) && len > 0) {
            const std::string_view saved(buf, std::min(len, sizeof(buf) - 1));
            (void)set_replays_dir(saved);
        }
    }
}

void StandaloneReplayExtension::save_persisted_config() {
    if (!services_) return;
    if (services_->storage_set_bool) {
        (void)services_->storage_set_bool(kMetadata.id, "auto_record", auto_record_.load(std::memory_order_acquire));
        (void)services_->storage_set_bool(kMetadata.id, "save_not_saved", save_not_saved_.load(std::memory_order_acquire));
        (void)services_->storage_set_bool(kMetadata.id, "judgement_hud", judgement_hud_enabled_.load(std::memory_order_acquire));
        (void)services_->storage_set_bool(kMetadata.id, "auto_pb_ghost", auto_pb_ghost_.load(std::memory_order_acquire));
        (void)services_->storage_set_bool(kMetadata.id, "ghost_hud", ghost_hud_enabled_.load(std::memory_order_acquire));
    }
    if (services_->storage_set_string) {
        const std::string cur_dir = replays_dir();
        const std::string def_dir = default_replays_dir();
        const std::string to_save = (cur_dir == def_dir) ? std::string{} : cur_dir;
        (void)services_->storage_set_string(kMetadata.id, "replays_dir", to_save.c_str());
    }
    if (services_->storage_save) {
        (void)services_->storage_save(kMetadata.id);
    }
}

void StandaloneReplayExtension::populate_replay_list_submenu() {
    if (!services_ ||
        !ARK_API_HAS_FIELD(services_, ArkRuntimeServicesAPI, settings_mod_clear_items) ||
        !services_->settings_mod_clear_items ||
        !ARK_API_HAS_FIELD(services_, ArkRuntimeServicesAPI, settings_mod_register_submenu) ||
        !services_->settings_mod_register_submenu) {
        return;
    }

    (void)services_->settings_mod_clear_items(kMetadata.id, "replay", "replay_list");
    std::vector<std::unique_ptr<ReplayRowBinding>> new_bindings;
    const auto list = list_replays();

    if (list.empty()) {
        if (ARK_API_HAS_FIELD(services_, ArkRuntimeServicesAPI, settings_mod_register_text) &&
            services_->settings_mod_register_text) {
            const std::string dir = replays_dir();
            const std::string desc = dir.empty() ? "完成一局游玩后会自动保存 .arkrep 回放文件。"
                                                 : ("目录: " + dir);
            services_->settings_mod_register_text(
                kMetadata.id, "replay_list_empty", "replay", "暂无已保存回放",
                desc.c_str(), "0 条记录", "", false, "replay_list", nullptr, nullptr);
        }
        std::lock_guard lock(mutex_);
        replay_list_bindings_ = std::move(new_bindings);
        return;
    }

    const size_t cap = std::min<size_t>(list.size(), 120u);
    new_bindings.reserve(cap);
    for (size_t i = 0; i < cap; ++i) {
        const auto& s = list[i];
        auto b = std::make_unique<ReplayRowBinding>();
        b->self = this;
        b->replay_id = s.replay_id;
        ReplayRowBinding* raw = b.get();
        new_bindings.push_back(std::move(b));

        const std::string item_id = "rep_row_" + std::to_string(i);
        const std::string title = s.song_id + " [" + difficulty_label(s.difficulty) + "]  " +
                                  format_score_grouped(s.total_score);
        std::ostringstream desc;
        desc << "P " << s.pure << "(" << s.max_pure << ") F " << s.far << " L " << s.lost
             << " | EX " << s.ex_score << " | " << format_timestamp_short(s.recorded_at_unix);

        services_->settings_mod_register_submenu(
            kMetadata.id, item_id.c_str(), "replay", title.c_str(), desc.str().c_str(),
            "replay_detail", "操作 >", "replay_list",
            [](void* ud) {
                auto* row = static_cast<ReplayRowBinding*>(ud);
                if (!row || !row->self) return;
                row->self->populate_replay_detail_submenu(row->replay_id);
            },
            raw);
    }

    std::lock_guard lock(mutex_);
    replay_list_bindings_ = std::move(new_bindings);
}

void StandaloneReplayExtension::populate_replay_detail_submenu(std::string_view replay_id) {
    if (!services_ ||
        !ARK_API_HAS_FIELD(services_, ArkRuntimeServicesAPI, settings_mod_clear_items) ||
        !services_->settings_mod_clear_items ||
        !services_->settings_mod_register_action) {
        return;
    }

    {
        std::lock_guard lock(mutex_);
        selected_replay_id_ = std::string(replay_id);
    }
    (void)services_->settings_mod_clear_items(kMetadata.id, "replay", "replay_detail");

    const auto loaded = load_replay(replay_id);
    if (!loaded) {
        if (ARK_API_HAS_FIELD(services_, ArkRuntimeServicesAPI, settings_mod_register_text) &&
            services_->settings_mod_register_text) {
            services_->settings_mod_register_text(
                kMetadata.id, "detail_missing", "replay", "回放不存在或已损坏",
                "文件可能已被删除或校验失败。", "--", "", false, "replay_detail", nullptr, nullptr);
        }
        return;
    }

    const auto& s = loaded->summary;
    if (ARK_API_HAS_FIELD(services_, ArkRuntimeServicesAPI, settings_mod_register_text) &&
        services_->settings_mod_register_text) {
        const std::string song_val = s.song_id + " [" + difficulty_label(s.difficulty) + "]";
        const std::string song_desc =
            std::string("状态: ") + (s.cleared ? "Clear" : "Track Lost") +
            " | 时长 " + format_duration_mmss(s.duration_ms) +
            " | 录制 " + format_timestamp_short(s.recorded_at_unix);
        services_->settings_mod_register_text(
            kMetadata.id, "detail_song", "replay", "曲目与状态",
            song_desc.c_str(), song_val.c_str(), "", false, "replay_detail", nullptr, nullptr);

        const std::string score_val = format_score_grouped(s.total_score);
        std::ostringstream score_desc;
        score_desc << "EX " << s.ex_score << " | MaxCombo " << s.max_combo
                   << " | HP " << format_one_decimal(s.final_hp);
        services_->settings_mod_register_text(
            kMetadata.id, "detail_score", "replay", "成绩与连击",
            score_desc.str().c_str(), score_val.c_str(), "", false, "replay_detail", nullptr, nullptr);

        std::ostringstream judge_val;
        judge_val << "P" << s.pure << " / F" << s.far << " / L" << s.lost;
        std::ostringstream judge_desc;
        judge_desc << "MaxPure " << s.max_pure
                   << " | 均偏 " << format_one_decimal(s.mean_delta_ms) << "ms"
                   << " | UR " << format_one_decimal(s.unstable_rate);
        services_->settings_mod_register_text(
            kMetadata.id, "detail_judge", "replay", "判定明细",
            judge_desc.str().c_str(), judge_val.str().c_str(), "", false, "replay_detail", nullptr, nullptr);

        std::ostringstream mods_str;
        if (s.active_modifiers.empty()) {
            mods_str << "无";
        } else {
            for (size_t i = 0; i < s.active_modifiers.size(); ++i) {
                if (i > 0) mods_str << ", ";
                mods_str << s.active_modifiers[i];
            }
        }
        std::ostringstream meta_val;
        meta_val << s.judge_count << " 判 / " << s.touch_count << " 触";
        std::ostringstream meta_desc;
        meta_desc << "修改器: " << mods_str.str() << " | ID: " << s.replay_id;
        services_->settings_mod_register_text(
            kMetadata.id, "detail_meta", "replay", "录制详情",
            meta_desc.str().c_str(), meta_val.str().c_str(), "", false, "replay_detail", nullptr, nullptr);

        std::string gauge_val = "未记录 (旧版v1)";
        std::string gauge_desc = "旧版回放未记录角色/技能/血条信息，将沿用当前角色配置。";
        if (has_recorded_gauge_context(s)) {
            const int32_t eff_g = (s.effective_gauge_type >= 0) ? s.effective_gauge_type : s.scene_gauge_type;
            gauge_val = gauge_mode_label(eff_g);
            std::ostringstream gd;
            gd << "角色: " << (s.partner_id >= 0 ? ("#" + std::to_string(s.partner_id)) : "默认");
            if (s.skill_sealed == 1) {
                gd << " | 技能: 已封印";
            } else if (s.skill_active == 1) {
                gd << " | 技能: 已开启";
            } else if (s.skill_active == 0) {
                gd << " | 技能: 无/未触发";
            }
            if (s.scene_gauge_type > 0) {
                gd << " | 场景血条: " << gauge_mode_label(s.scene_gauge_type);
            }
            gauge_desc = gd.str();
        }
        services_->settings_mod_register_text(
            kMetadata.id, "detail_gauge", "replay", "角色与血条",
            gauge_desc.c_str(), gauge_val.c_str(), "", false, "replay_detail", nullptr, nullptr);
    }

    services_->settings_mod_register_action(
        kMetadata.id, "detail_play", "replay", "播放此回放",
        "在离线沙盒下按录制时的判定与操作回放本次游玩（强制 NOT SAVED）。",
        "播放", "replay_detail",
        [](void* ud) {
            auto* self = static_cast<StandaloneReplayExtension*>(ud);
            if (!self) return;
            std::string rid;
            {
                std::lock_guard lock(self->mutex_);
                rid = self->selected_replay_id_;
            }
            if (rid.empty()) return;
            if (self->sandbox_mode_.load(std::memory_order_acquire) != ARK_SANDBOX_OFFLINE) {
                if (self->platform_ && self->platform_->show_toast) {
                    self->platform_->show_toast("请先切换至离线沙盒再播放回放", 1);
                }
                return;
            }
            if (self->services_ &&
                ARK_API_HAS_FIELD(self->services_, ArkRuntimeServicesAPI, settings_ui_close) &&
                self->services_->settings_ui_close) {
                (void)self->services_->settings_ui_close();
            }
            std::string err;
            ReplayPlaybackOptions opts{};
            opts.launch_song = true;
            opts.free_camera = false;
            opts.start_ms = 0;
            if (self->start_playback(kMetadata.id, rid, opts, &err)) {
                if (self->platform_ && self->platform_->show_toast) {
                    self->platform_->show_toast("正在播放录制回放（NOT SAVED）", 0);
                }
            } else if (self->platform_ && self->platform_->show_toast) {
                const std::string msg = err.empty() ? "无法启动回放" : err;
                self->platform_->show_toast(msg.c_str(), 1);
            }
        },
        this);

    services_->settings_mod_register_action(
        kMetadata.id, "detail_ghost", "replay", "设为幽灵对比",
        "加载此回放作为幽灵目标，进入游玩时实时对比分数进度差。",
        "设为幽灵", "replay_detail",
        [](void* ud) {
            auto* self = static_cast<StandaloneReplayExtension*>(ud);
            if (!self) return;
            std::string rid;
            {
                std::lock_guard lock(self->mutex_);
                rid = self->selected_replay_id_;
            }
            if (rid.empty()) return;
            std::string err;
            if (self->load_ghost(kMetadata.id, rid, "GHOST", &err)) {
                if (self->platform_ && self->platform_->show_toast) {
                    self->platform_->show_toast("已设为当前幽灵对比目标", 0);
                }
            } else if (self->platform_ && self->platform_->show_toast) {
                const std::string msg = err.empty() ? "加载幽灵失败" : err;
                self->platform_->show_toast(msg.c_str(), 1);
            }
        },
        this);

    services_->settings_mod_register_action(
        kMetadata.id, "detail_delete", "replay", "删除此回放",
        "永久删除本地 .arkrep 文件并同步更新 PB 索引。",
        "删除", "replay_detail",
        [](void* ud) {
            auto* self = static_cast<StandaloneReplayExtension*>(ud);
            if (!self) return;
            std::string rid;
            {
                std::lock_guard lock(self->mutex_);
                rid = self->selected_replay_id_;
            }
            if (rid.empty()) return;
            bool bridge_ready = false;
            if (self->platform_ && self->platform_->get_status) {
                ArkPlatformBridgeStatus pst{};
                self->platform_->get_status(&pst);
                bridge_ready = (pst.jni_bridge_available != 0);
            }
            if (bridge_ready && self->platform_ && self->platform_->show_confirm) {
                const std::string msg = "确认永久删除回放记录？\n" + rid;
                const uint64_t req = self->platform_->show_confirm(
                    kMetadata.id, "确认删除回放", msg.c_str(), "删除", "取消",
                    [](uint64_t /*req_id*/, int32_t accepted, const char* /*text*/, void* /*cud*/) {
                        if (!accepted) return;
                        if (auto* ext = active_extension()) {
                            ext->delete_selected_replay_and_back();
                        }
                    },
                    nullptr);
                if (req != 0) return;
            }
            self->delete_selected_replay_and_back();
        },
        this);
}

void StandaloneReplayExtension::delete_selected_replay_and_back() {
    std::string rid;
    {
        std::lock_guard lock(mutex_);
        rid = selected_replay_id_;
        selected_replay_id_.clear();
    }
    if (rid.empty()) return;
    const bool deleted = delete_replay(rid);
    populate_replay_list_submenu();
    if (services_ && ARK_API_HAS_FIELD(services_, ArkRuntimeServicesAPI, settings_ui_go_back) &&
        services_->settings_ui_go_back) {
        (void)services_->settings_ui_go_back();
    }
    if (platform_ && platform_->show_toast) {
        platform_->show_toast(deleted ? "已删除回放记录" : "回放文件不存在", deleted ? 0 : 1);
    }
}

void StandaloneReplayExtension::register_mod_settings() {
    if (!services_ || !ARK_API_HAS_FIELD(services_, ArkRuntimeServicesAPI, settings_mod_register_category) ||
        !services_->settings_mod_register_category || !services_->settings_mod_register_toggle ||
        !services_->settings_mod_register_action) {
        return;
    }
    services_->settings_mod_register_category(kMetadata.id, "replay", "回放与幽灵", 10);
    static const char* kToggleOpts[2] = {"关闭", "开启"};

    if (ARK_API_HAS_FIELD(services_, ArkRuntimeServicesAPI, settings_mod_register_submenu) &&
        services_->settings_mod_register_submenu) {
        services_->settings_mod_register_submenu(
            kMetadata.id, "replay_manager", "replay", "回放列表与管理",
            "浏览全部已保存回放的曲目、分数、判定与时间，支持指定播放、设为幽灵或删除。",
            "replay_list", "打开 >", nullptr,
            [](void* ud) {
                if (auto* self = static_cast<StandaloneReplayExtension*>(ud)) {
                    self->populate_replay_list_submenu();
                }
            },
            this);
    }

    services_->settings_mod_register_action(
        kMetadata.id, "play_latest", "replay", "播放最近回放",
        "在离线沙盒下直接按录制轨迹播放最新保存的 .arkrep 回放（强制 NOT SAVED）。",
        "播放", nullptr,
        [](void* ud) {
            auto* self = static_cast<StandaloneReplayExtension*>(ud);
            if (!self) return;
            const auto list = self->list_replays();
            if (list.empty()) {
                if (self->platform_ && self->platform_->show_toast) {
                    self->platform_->show_toast("当前回放目录暂无已保存回放", 0);
                }
                return;
            }
            if (self->sandbox_mode_.load(std::memory_order_acquire) != ARK_SANDBOX_OFFLINE) {
                if (self->platform_ && self->platform_->show_toast) {
                    self->platform_->show_toast("请先切换至离线沙盒再播放回放", 1);
                }
                return;
            }
            if (self->services_ &&
                ARK_API_HAS_FIELD(self->services_, ArkRuntimeServicesAPI, settings_ui_close) &&
                self->services_->settings_ui_close) {
                (void)self->services_->settings_ui_close();
            }
            std::string err;
            ReplayPlaybackOptions opts{};
            opts.launch_song = true;
            opts.free_camera = false;
            opts.start_ms = 0;
            const auto& latest = list.front();
            if (self->start_playback(kMetadata.id, latest.replay_id, opts, &err)) {
                if (self->platform_ && self->platform_->show_toast) {
                    const std::string msg = "正在回放: " + latest.song_id + " (" +
                                            format_score_grouped(latest.total_score) + ")";
                    self->platform_->show_toast(msg.c_str(), 0);
                }
            } else if (self->platform_ && self->platform_->show_toast) {
                const std::string msg = err.empty() ? "无法启动回放（需先切至离线沙盒）" : err;
                self->platform_->show_toast(msg.c_str(), 1);
            }
        },
        this);

    services_->settings_mod_register_toggle(
        kMetadata.id, "auto_record", "replay", "自动录制游玩回放",
        "每局开始游玩时自动录制触控与判定轨迹，并在结算时保存为本地 .arkrep 文件。",
        kToggleOpts, 2, is_auto_record_enabled() ? 1 : 0, nullptr,
        [](int32_t opt, void* ud) {
            auto* self = static_cast<StandaloneReplayExtension*>(ud);
            if (!self) return;
            self->set_auto_record(opt != 0);
            self->save_persisted_config();
        },
        this);

    services_->settings_mod_register_toggle(
        kMetadata.id, "save_not_saved", "replay", "保存 NOT SAVED 回放",
        "实验功能。其他 Mod 可能改变 NOT SAVED 对局的判定或结算，回放可能与原局不同。该类回放不会更新 PB。",
        kToggleOpts, 2, save_not_saved_.load() ? 1 : 0, nullptr,
        [](int32_t opt, void* ud) {
            auto* self = static_cast<StandaloneReplayExtension*>(ud);
            self->save_not_saved_.store(opt != 0);
            self->save_persisted_config();
        }, this);

    services_->settings_mod_register_toggle(
        kMetadata.id, "judgement_hud", "replay", "显示顶部判定统计",
        "在回放沙盒中显示七类 Early、Late 和 Pure 判定的累计数量。",
        kToggleOpts, 2, judgement_hud_enabled_.load() ? 1 : 0, nullptr,
        [](int32_t opt, void* ud) {
            auto* self = static_cast<StandaloneReplayExtension*>(ud);
            self->judgement_hud_enabled_.store(opt != 0);
            self->save_persisted_config();
            self->update_judgement_hud();
        }, this);

    services_->settings_mod_register_toggle(
        kMetadata.id, "auto_pb_ghost", "replay", "自动加载 PB 幽灵进度",
        "进入游玩时自动加载当前谱面最佳成绩（PB）回放用于实时分差对比。",
        kToggleOpts, 2, is_auto_pb_ghost_enabled() ? 1 : 0, nullptr,
        [](int32_t opt, void* ud) {
            auto* self = static_cast<StandaloneReplayExtension*>(ud);
            if (!self) return;
            self->set_auto_pb_ghost(opt != 0);
            self->save_persisted_config();
        },
        this);

    services_->settings_mod_register_toggle(
        kMetadata.id, "ghost_hud", "replay", "显示幽灵进度 HUD",
        "加载幽灵回放时在局内显示实时分差与进度提示 HUD。",
        kToggleOpts, 2, is_ghost_hud_enabled() ? 1 : 0, nullptr,
        [](int32_t opt, void* ud) {
            auto* self = static_cast<StandaloneReplayExtension*>(ud);
            if (!self) return;
            self->set_ghost_hud_enabled(opt != 0);
            self->save_persisted_config();
        },
        this);

    if (ARK_API_HAS_FIELD(services_, ArkRuntimeServicesAPI, settings_mod_register_text) &&
        services_->settings_mod_register_text) {
        const std::string cur_dir = replays_dir();
        services_->settings_mod_register_text(
            kMetadata.id, "replays_dir", "replay", "回放保存路径",
            "本地 .arkrep 回放与 PB 索引存储目录；留空可恢复默认目录。",
            cur_dir.c_str(), "留空恢复默认路径", true, nullptr,
            [](const char* value, void* ud) {
                auto* self = static_cast<StandaloneReplayExtension*>(ud);
                if (!self) return;
                std::string err;
                const bool ok = self->set_replays_dir(value ? std::string_view(value) : std::string_view{}, &err);
                if (ok) {
                    self->save_persisted_config();
                    if (self->platform_ && self->platform_->show_toast) {
                        const std::string msg = "回放路径已更新: " + self->replays_dir();
                        self->platform_->show_toast(msg.c_str(), 0);
                    }
                } else if (self->platform_ && self->platform_->show_toast) {
                    const std::string msg = "回放路径无效: " + (err.empty() ? std::string("无法访问目录") : err);
                    self->platform_->show_toast(msg.c_str(), 1);
                }
            },
            this);
    }

    services_->settings_mod_register_action(
        kMetadata.id, "view_stats", "replay", "查看回放目录与统计",
        "查看回放保存目录、已保存回放总数、最近录制记录与幽灵 HUD 状态。",
        "查看", nullptr,
        [](void* ud) {
            auto* self = static_cast<StandaloneReplayExtension*>(ud);
            if (!self || !self->platform_ || !self->platform_->show_alert) return;
            const auto list = self->list_replays();
            const std::string dir = self->replays_dir();
            std::ostringstream oss;
            oss << "回放保存路径:\n" << (dir.empty() ? "(未初始化 / 仅内存)" : dir) << "\n\n"
                << "已保存回放数: " << list.size() << "\n"
                << "自动录制: " << (self->is_auto_record_enabled() ? "开启" : "关闭") << "\n"
                << "自动 PB 幽灵: " << (self->is_auto_pb_ghost_enabled() ? "开启" : "关闭") << "\n"
                << "幽灵进度 HUD: " << (self->is_ghost_hud_enabled() ? "开启" : "关闭");
            if (!list.empty()) {
                oss << "\n\n最近回放:";
                const size_t show = std::min<size_t>(list.size(), 5u);
                for (size_t i = 0; i < show; ++i) {
                    const auto& s = list[i];
                    oss << "\n• " << s.song_id << " [" << difficulty_label(s.difficulty) << "] "
                        << format_score_grouped(s.total_score) << " (" << format_timestamp_short(s.recorded_at_unix) << ")";
                }
            }
            self->platform_->show_alert(kMetadata.id, "回放与幽灵状态", oss.str().c_str(), "确定", nullptr, nullptr);
        },
        this);
}

void StandaloneReplayExtension::on_scene_enter(const ArkSceneEventInfo& ev) {
    if (!ev.scene_name || std::strcmp(ev.scene_name, "GameScene") != 0) return;
    std::lock_guard lock(mutex_);
    active_scene_handle_ = ev.scene_handle;
    if (ev.root_node_handle != kInvalidNodeHandle) {
        active_game_root_ = ev.root_node_handle;
    }
}

void StandaloneReplayExtension::on_scene_exit(const ArkSceneEventInfo& ev) {
    if (!ev.scene_name || std::strcmp(ev.scene_name, "GameScene") != 0) return;
    std::lock_guard lock(mutex_);
    if (active_scene_handle_ == ev.scene_handle) {
        active_scene_handle_ = ARK_INVALID_SCENE_HANDLE;
    }
}

void StandaloneReplayExtension::on_chart_ready(const ArkGameplayChartReadyEvent& ev) {
    bool start_rec = false;
    std::optional<std::string> pb_to_load;
    bool is_pb_playback = false;
    bool wrong_chart = false;
    const std::string_view song_id(ev.song_id);
    {
        std::lock_guard lock(mutex_);
        active_game_root_ = ev.root_node_handle;
        last_known_time_ms_ = 0;
        live_judgements_ = {};
        is_pb_playback = playback_active_;
        wrong_chart = playback_active_ &&
            (song_id != playback_data_.summary.song_id || ev.difficulty != playback_data_.summary.difficulty);
        if (!playback_active_ && auto_record_.load(std::memory_order_acquire) && !song_id.empty()) {
            start_rec = true;
        }
        if (!playback_active_ && !ghost_active_ && auto_pb_ghost_.load(std::memory_order_acquire) && !song_id.empty()) {
            const auto it = pb_index_.find(pb_key(song_id, ev.difficulty));
            if (it != pb_index_.end()) pb_to_load = it->second.replay_id;
        }
    }
    if (wrong_chart) {
        stop_playback();
        return;
    }
    if (is_pb_playback && gameplay_ &&
        ARK_API_HAS_FIELD(gameplay_, ArkGameplayAPI, latch_chart_not_saved) &&
        gameplay_->latch_chart_not_saved) {
        (void)gameplay_->latch_chart_not_saved("replay:playback");
    }
    if (start_rec) {
        (void)start_recording(song_id, ev.difficulty, ev.chart_revision, snapshot_active_modifiers());
    }
    if (pb_to_load) {
        (void)load_ghost("ark.replay.pb", *pb_to_load, "PB");
    }
    update_judgement_hud();
}

void StandaloneReplayExtension::on_touch_sample(const ArkGameplayTouchSampleEvent& ev) {
    if (!std::isfinite(ev.design_x) || !std::isfinite(ev.design_y)) return;
    std::lock_guard lock(mutex_);
    if (!recording_ || active_rec_.touches.size() >= kMaxTouchSamples) return;
    const int32_t t_ms = (ev.time_ms != 0) ? ev.time_ms : last_known_time_ms_;
    ReplayTouchSample s{};
    s.time_ms = t_ms;
    s.phase = static_cast<uint8_t>(ev.phase);
    s.touch_id = ev.touch_id;
    s.x = ev.design_x;
    s.y = ev.design_y;
    active_rec_.touches.push_back(s);
    active_rec_.summary.duration_ms = std::max(active_rec_.summary.duration_ms, t_ms);
}

void StandaloneReplayExtension::on_note_judged(const ArkGameplayNoteJudgedEvent& ev) {
    const int32_t t_ms = (ev.note.hit_time_ms != 0) ? ev.note.hit_time_ms : ev.snapshot.time_ms;
    std::optional<ArkGhostPaceSnapshot> emit_pace;
    {
        std::lock_guard lock(mutex_);
        last_known_time_ms_ = t_ms;
        if (!playback_active_) count_judgement(live_judgements_, ev.note.judge_type, ev.note.early_late);
        if (recording_ && active_rec_.judgements.size() < kMaxJudgeSamples) {
            ReplayJudgeSample js{};
            js.time_ms = t_ms;
            js.note_time_ms = ev.note.note_time_ms;
            js.delta_ms = ev.note.delta_ms;
            js.judge_type = ev.note.judge_type;
            js.early_late = ev.note.early_late;
            js.note_kind = ev.note.note_kind;
            js.lane = static_cast<int32_t>(std::lround(std::isfinite(ev.note.lane) ? ev.note.lane : -1.0f));
            js.score = ev.snapshot.score;
            js.combo = ev.snapshot.combo;
            js.hp = std::isfinite(ev.snapshot.hp) ? ev.snapshot.hp : 0.0f;
            js.x = std::isfinite(ev.note.x) ? ev.note.x : 0.0f;
            js.y = std::isfinite(ev.note.y) ? ev.note.y : 0.0f;
            active_rec_.judgements.push_back(js);

            ReplayCheckpoint cp{};
            cp.time_ms = t_ms;
            cp.score = ev.snapshot.score;
            cp.ex_score = compute_ex_score(ev.snapshot.max_pure, ev.snapshot.pure);
            cp.combo = ev.snapshot.combo;
            cp.hp = js.hp;
            cp.max_pure = ev.snapshot.max_pure;
            cp.pure = ev.snapshot.pure;
            cp.far = ev.snapshot.far;
            cp.lost = ev.snapshot.lost;
            if (!active_rec_.checkpoints.empty() && active_rec_.checkpoints.back().time_ms == t_ms) {
                active_rec_.checkpoints.back() = cp;
            } else {
                active_rec_.checkpoints.push_back(cp);
            }

            active_rec_.summary.total_score = ev.snapshot.score;
            active_rec_.summary.ex_score = cp.ex_score;
            active_rec_.summary.max_combo = std::max(active_rec_.summary.max_combo, ev.snapshot.combo);
            active_rec_.summary.max_pure = ev.snapshot.max_pure;
            active_rec_.summary.pure = ev.snapshot.pure;
            active_rec_.summary.far = ev.snapshot.far;
            active_rec_.summary.lost = ev.snapshot.lost;
            active_rec_.summary.final_hp = js.hp;
            active_rec_.summary.mean_delta_ms = static_cast<float>(ev.note.mean_delta_ms);
            active_rec_.summary.unstable_rate = static_cast<float>(ev.note.unstable_rate);
            active_rec_.summary.duration_ms = std::max(active_rec_.summary.duration_ms, t_ms);
        }

        if (ghost_active_ && !playback_active_) {
            emit_pace = compute_and_store_ghost_pace_locked(t_ms, ev.snapshot, true);
        }
    }
    if (emit_pace) {
        ensure_and_update_ghost_hud(*emit_pace);
        publish_ghost_pace(*emit_pace);
        notify_ghost_listeners(*emit_pace);
    }
}

void StandaloneReplayExtension::on_gameplay_frame(const ArkGameplaySnapshot& snap) {
    bool need_gauge_capture = false;
    int32_t pending_seek = 0;
    std::optional<ArkGhostPaceSnapshot> emit_pace;
    {
        std::lock_guard lock(mutex_);
        last_known_time_ms_ = snap.time_ms;
        if (recording_ && !has_recorded_gauge_context(active_rec_.summary)) {
            need_gauge_capture = true;
        }
        if (playback_active_) {
            update_playback_cursors_locked(snap.time_ms, false);
            if (snap.active && snap.time_ms >= 0) pending_seek = pending_playback_seek_ms_;
        }
        if (ghost_active_ && !playback_active_) {
            emit_pace = compute_and_store_ghost_pace_locked(snap.time_ms, snap, false);
        }
    }
    if (pending_seek > 0 && seek_playback(pending_seek)) {
        std::lock_guard lock(mutex_);
        pending_playback_seek_ms_ = 0;
    }
    update_judgement_hud();
    if (need_gauge_capture && gameplay_ &&
        ARK_API_HAS_FIELD(gameplay_, ArkGameplayAPI, get_gauge_context) &&
        gameplay_->get_gauge_context) {
        ArkGameplayGaugeContext gctx{};
        if (gameplay_->get_gauge_context(&gctx) && gctx.valid != 0) {
            std::lock_guard lock(mutex_);
            if (recording_ && !has_recorded_gauge_context(active_rec_.summary)) {
                active_rec_.summary.partner_id = gctx.partner_id;
                active_rec_.summary.skill_sealed = gctx.skill_sealed;
                active_rec_.summary.skill_active = gctx.skill_active;
                active_rec_.summary.scene_gauge_type = gctx.scene_gauge_type;
                active_rec_.summary.effective_gauge_type = gctx.effective_gauge_type;
                active_rec_.summary.gauge_visual = gctx.gauge_visual;
            }
        }
    }
    if (emit_pace) {
        ensure_and_update_ghost_hud(*emit_pace);
        publish_ghost_pace(*emit_pace);
        notify_ghost_listeners(*emit_pace);
    }
}

void StandaloneReplayExtension::on_gameplay_exit(const ArkGameplayExitEvent& ev) {
    bool should_stop_rec = false;
    bool should_stop_pb = false;
    bool clear_auto_ghost = false;
    {
        std::lock_guard lock(mutex_);
        const bool matching_root = (active_game_root_ == kInvalidNodeHandle ||
                                    active_game_root_ == ev.root_node_handle);
        if (!matching_root) return;
        active_game_root_ = kInvalidNodeHandle;
        should_stop_rec = recording_;
        should_stop_pb = playback_active_;
        clear_auto_ghost = (ghost_active_ && ghost_owner_mod_ == "ark.replay.pb");
    }

    destroy_ghost_hud();
    destroy_judgement_hud();
    if (should_stop_rec) {
        const bool not_saved = (ev._pad0 & ARK_GAMEPLAY_EXIT_FLAG_NOT_SAVED) != 0;
        const bool save = ev.has_final_state && ev.final_state.finished &&
                          (!not_saved || save_not_saved_.load(std::memory_order_acquire));
        (void)stop_recording(save,
                             ev.has_final_state ? &ev.final_state : nullptr,
                             ev.has_telemetry != 0,
                             ev.mean_delta_ms,
                             ev.unstable_rate,
                             not_saved);
    }
    if (should_stop_pb) stop_playback();
    if (clear_auto_ghost) clear_ghost();
}

std::optional<ArkGhostPaceSnapshot> StandaloneReplayExtension::compute_and_store_ghost_pace_locked(
    int32_t t_ms, const ArkGameplaySnapshot& live, bool force_emit) {
    const auto cp = sample_checkpoint_at(ghost_data_.checkpoints, t_ms);
    ArkGhostPaceSnapshot p{};
    p.active = true;
    copy_cstr(p.ghost_id, sizeof(p.ghost_id), ghost_data_.summary.replay_id);
    copy_cstr(p.ghost_label, sizeof(p.ghost_label), ghost_label_);
    p.time_ms = t_ms;
    p.live_score = live.score;
    p.ghost_score = cp.score;
    p.score_delta = p.live_score - p.ghost_score;
    p.live_ex_score = compute_ex_score(live.max_pure, live.pure);
    p.ghost_ex_score = cp.ex_score;
    p.ex_delta = p.live_ex_score - p.ghost_ex_score;
    p.live_combo = live.combo;
    p.ghost_combo = cp.combo;
    p.combo_delta = p.live_combo - p.ghost_combo;
    p.ghost_hp = cp.hp;
    p.progress_ratio = (ghost_data_.summary.duration_ms > 0)
        ? std::clamp(static_cast<float>(t_ms) / static_cast<float>(ghost_data_.summary.duration_ms), 0.0f, 1.0f)
        : 0.0f;
    p.pace_sign = (p.score_delta > 0) ? 1 : ((p.score_delta < 0) ? -1 : 0);
    p.ghost_max_pure = cp.max_pure;
    p.ghost_pure = cp.pure;
    p.ghost_far = cp.far;
    p.ghost_lost = cp.lost;
    last_ghost_pace_ = p;
    if (force_emit || !has_last_emitted_pace_ ||
        p.score_delta != last_emitted_score_delta_ ||
        p.ghost_score != last_emitted_ghost_score_) {
        has_last_emitted_pace_ = true;
        last_emitted_score_delta_ = p.score_delta;
        last_emitted_ghost_score_ = p.ghost_score;
        return p;
    }
    return std::nullopt;
}

void StandaloneReplayExtension::publish_ghost_pace(const ArkGhostPaceSnapshot& pace) {
    if (sdk_.bound() && sdk_.host()->publish_binary_event) {
        (void)sdk_.host()->publish_binary_event(sdk_.ctx(), ARK_REPLAY_TOPIC_GHOST_PACE,
                                                ARK_REPLAY_TAG_GHOST_PACE,
                                                &pace, static_cast<uint32_t>(sizeof(pace)));
    }
}

void StandaloneReplayExtension::notify_ghost_listeners(const ArkGhostPaceSnapshot& pace) {
    if (!sdk_.bound() || !sdk_.lua() ||
        !ARK_API_HAS_FIELD(sdk_.lua(), ArkHostLuaBridgeAPI, lua_invoke_callback) ||
        !sdk_.lua()->lua_invoke_callback) {
        return;
    }
    std::vector<ArkLuaCallbackRef> refs;
    {
        std::lock_guard lock(mutex_);
        refs.reserve(ghost_listeners_.size());
        for (const auto& e : ghost_listeners_) refs.push_back(e.cb_ref);
    }
    struct Payload {
        const ArkHostLuaBridgeAPI* lua;
        const ArkGhostPaceSnapshot* pace;
    } payload{sdk_.lua(), &pace};
    for (ArkLuaCallbackRef ref : refs) {
        (void)sdk_.lua()->lua_invoke_callback(
            sdk_.ctx(), ref,
            [](ArkLuaCallContext* call, void* ud) {
                const auto* p = static_cast<const Payload*>(ud);
                push_ghost_pace_arg(call, p->lua, *p->pace);
            },
            &payload);
    }
}

void StandaloneReplayExtension::notify_replay_recorded_listeners(const ReplaySummary& summary) {
    if (!sdk_.bound() || !sdk_.lua() ||
        !ARK_API_HAS_FIELD(sdk_.lua(), ArkHostLuaBridgeAPI, lua_invoke_callback) ||
        !sdk_.lua()->lua_invoke_callback) {
        return;
    }
    std::vector<ArkLuaCallbackRef> refs;
    {
        std::lock_guard lock(mutex_);
        refs.reserve(recorded_listeners_.size());
        for (const auto& e : recorded_listeners_) refs.push_back(e.cb_ref);
    }
    struct Payload {
        const ArkHostLuaBridgeAPI* lua;
        const ReplaySummary* summary;
    } payload{sdk_.lua(), &summary};
    for (ArkLuaCallbackRef ref : refs) {
        (void)sdk_.lua()->lua_invoke_callback(
            sdk_.ctx(), ref,
            [](ArkLuaCallContext* call, void* ud) {
                const auto* p = static_cast<const Payload*>(ud);
                push_replay_summary_arg(call, p->lua, *p->summary);
            },
            &payload);
    }
}

void StandaloneReplayExtension::update_playback_cursors_locked(int32_t time_ms, bool force_seek) {
    const bool jumped = force_seek ||
                        (time_ms < last_playback_time_ms_) ||
                        (last_playback_time_ms_ > -2147483000 && (time_ms - last_playback_time_ms_) > 1500);
    if (jumped) {
        playback_active_touches_.clear();
        auto tit = std::upper_bound(
            playback_data_.touches.begin(), playback_data_.touches.end(), time_ms,
            [](int32_t t, const ReplayTouchSample& s) { return t < s.time_ms; });
        touch_cursor_ = static_cast<size_t>(tit - playback_data_.touches.begin());

        for (auto it = playback_data_.touches.begin(); it != tit; ++it) {
            if (it->phase == 0 || it->phase == 1) {
                playback_active_touches_[it->touch_id] = ReplayActiveTouch{it->touch_id, it->x, it->y};
            } else {
                playback_active_touches_.erase(it->touch_id);
            }
        }

        auto jit = std::upper_bound(
            playback_data_.judgements.begin(), playback_data_.judgements.end(), time_ms,
            [](int32_t t, const ReplayJudgeSample& s) { return t < s.time_ms; });
        judge_cursor_ = static_cast<size_t>(jit - playback_data_.judgements.begin());
    } else {
        while (touch_cursor_ < playback_data_.touches.size() &&
               playback_data_.touches[touch_cursor_].time_ms <= time_ms) {
            const auto& t = playback_data_.touches[touch_cursor_];
            if (t.phase == 0 || t.phase == 1) {
                playback_active_touches_[t.touch_id] = ReplayActiveTouch{t.touch_id, t.x, t.y};
            } else {
                playback_active_touches_.erase(t.touch_id);
            }
            ++touch_cursor_;
        }
        while (judge_cursor_ < playback_data_.judgements.size() &&
               playback_data_.judgements[judge_cursor_].time_ms <= time_ms) {
            ++judge_cursor_;
        }
    }

    last_playback_time_ms_ = time_ms;
    const auto cp = sample_checkpoint_at(playback_data_.checkpoints, time_ms);

    playback_state_.active = true;
    playback_state_.free_camera = playback_free_camera_;
    playback_state_.time_ms = time_ms;
    playback_state_.touch_cursor = touch_cursor_;
    playback_state_.judge_cursor = judge_cursor_;
    playback_state_.expected_score = cp.score;
    playback_state_.expected_combo = cp.combo;
    playback_state_.expected_hp = cp.hp;
    playback_state_.active_touches.clear();
    playback_state_.active_touches.reserve(playback_active_touches_.size());
    for (const auto& [_, at] : playback_active_touches_) {
        playback_state_.active_touches.push_back(at);
    }

    playback_snap_.active = true;
    playback_snap_.free_camera = playback_free_camera_;
    playback_snap_.time_ms = time_ms;
    playback_snap_.touch_cursor = touch_cursor_;
    playback_snap_.judge_cursor = judge_cursor_;
    playback_snap_.expected_score = cp.score;
    playback_snap_.expected_combo = cp.combo;
    playback_snap_.expected_hp = cp.hp;
}

void StandaloneReplayExtension::apply_free_camera_unlocked(bool active, const FreeCameraPose& pose) {
    if (!geometry_ && sdk_.bound()) {
        geometry_ = sdk_.import_api<ArkGeometryAPI>(ARK_GEOMETRY_API_MOD_ID, ARK_GEOMETRY_API_NAME,
                                                    ARK_GEOMETRY_API_VERSION);
    }
    if (!geometry_ || !geometry_->get_gameplay_track_node || !geometry_->set_node_transform_3d) return;
    const uint64_t track = geometry_->get_gameplay_track_node();
    if (track == kInvalidNodeHandle) return;
    if (active) {
        const ArkVec3 pos{pose.pos_x, pose.pos_y, pose.pos_z};
        const ArkVec3 rot{pose.rot_x, pose.rot_y, pose.rot_z};
        (void)geometry_->set_node_transform_3d(track, ARK_NODE_POSITION_3D, &pos);
        (void)geometry_->set_node_transform_3d(track, ARK_NODE_ROTATION_3D, &rot);
    } else {
        const ArkVec3 zero{0.0f, 0.0f, 0.0f};
        (void)geometry_->set_node_transform_3d(track, ARK_NODE_POSITION_3D, &zero);
        (void)geometry_->set_node_transform_3d(track, ARK_NODE_ROTATION_3D, &zero);
    }
}

void StandaloneReplayExtension::destroy_judgement_hud() {
    if (judgement_hud_ && ui_tree_ && ui_tree_->is_handle_valid(judgement_hud_)) {
        ui_tree_->remove_handle_node(judgement_hud_);
    }
    judgement_hud_ = judgement_label_ = kInvalidNodeHandle;
    last_hud_counts_.reset();
}

JudgementCountsSnapshot StandaloneReplayExtension::judgement_counts() const {
    std::lock_guard lock(mutex_);
    const auto& counts = playback_active_ ? playback_prefix_[judge_cursor_].counts : live_judgements_;
    return {active_game_root_ != kInvalidNodeHandle, playback_active_,
            playback_active_ ? playback_state_.time_ms : last_known_time_ms_,
            counts[0], counts[1], counts[2], counts[3], counts[4], counts[5], counts[6]};
}

void StandaloneReplayExtension::set_judgement_hud_enabled(bool enabled) {
    judgement_hud_enabled_.store(enabled, std::memory_order_release);
    update_judgement_hud();
}

void StandaloneReplayExtension::update_judgement_hud() {
    if (!judgement_hud_enabled_.load(std::memory_order_acquire)) {
        destroy_judgement_hud();
        return;
    }
    if (!ui_tree_ || !ui_tree_->is_handle_valid || !ui_tree_->create_draw_node ||
        !ui_tree_->draw_solid_rect || !ui_tree_->create_label || !ui_tree_->set_handle_position ||
        !ui_tree_->set_handle_text || !ui_tree_->get_visible_rect || !ui_tree_->remove_handle_node) return;
    uint64_t root;
    JudgementCounts counts{};
    {
        std::lock_guard lock(mutex_);
        root = playback_active_ ? active_game_root_ : kInvalidNodeHandle;
        if (root) counts = playback_prefix_[judge_cursor_].counts;
    }
    if (!root || !ui_tree_->is_handle_valid(root)) {
        destroy_judgement_hud();
        return;
    }
    if (!judgement_hud_ || !ui_tree_->is_handle_valid(judgement_hud_)) {
        ArkUiVisibleRect vr{};
        if (!ui_tree_->get_visible_rect(&vr)) return;
        const float width = std::min(vr.width * 0.95f, 850.0f);
        const float center = vr.origin_x + vr.width * 0.5f;
        const float top = vr.origin_y + vr.height - 12.0f;
        judgement_hud_ = ui_tree_->create_draw_node(kMetadata.id, root, 100);
        if (!judgement_hud_) return;
        ui_tree_->draw_solid_rect(judgement_hud_, center - width * 0.5f, top - 36.0f,
                                  width, 36.0f, 14, 18, 30, 205);
        judgement_label_ = ui_tree_->create_label(kMetadata.id, judgement_hud_, "", 0.48f, 1);
        if (!judgement_label_) {
            destroy_judgement_hud();
            return;
        }
        ui_tree_->set_handle_position(judgement_label_, center, top - 18.0f);
        last_hud_counts_.reset();
    }
    if (last_hud_counts_ == counts) return;
    char text[224]{};
    std::snprintf(text, sizeof(text), "Late Lost %d  /  Late Far %d  /  Late Pure %d  /  Pure %d  /  Early Pure %d  /  Early Far %d  /  Early Lost %d",
                  counts[0], counts[1], counts[2], counts[3], counts[4], counts[5], counts[6]);
    ui_tree_->set_handle_text(judgement_label_, text);
    last_hud_counts_ = counts;
}

void StandaloneReplayExtension::destroy_ghost_hud() {
    uint64_t canvas = kInvalidNodeHandle;
    uint64_t lbl = kInvalidNodeHandle;
    {
        std::lock_guard lock(mutex_);
        canvas = ghost_hud_canvas_;
        lbl = ghost_hud_label_;
        ghost_hud_canvas_ = kInvalidNodeHandle;
        ghost_hud_label_ = kInvalidNodeHandle;
        last_hud_text_.clear();
    }
    if (ui_tree_ && ARK_API_HAS_FIELD(ui_tree_, ArkUiTreeAPI, remove_handle_node) &&
        ui_tree_->is_handle_valid && ui_tree_->remove_handle_node) {
        if (lbl != kInvalidNodeHandle && ui_tree_->is_handle_valid(lbl)) {
            (void)ui_tree_->remove_handle_node(lbl);
        }
        if (canvas != kInvalidNodeHandle && ui_tree_->is_handle_valid(canvas)) {
            (void)ui_tree_->remove_handle_node(canvas);
        }
    }
}

void StandaloneReplayExtension::ensure_and_update_ghost_hud(const ArkGhostPaceSnapshot& pace) {
    if (!ui_tree_ || !ghost_hud_enabled_.load(std::memory_order_acquire) || !pace.active) return;
    if (!ARK_API_HAS_FIELD(ui_tree_, ArkUiTreeAPI, remove_handle_node) ||
        !ui_tree_->get_visible_rect || !ui_tree_->is_handle_valid ||
        !ui_tree_->create_draw_node || !ui_tree_->draw_solid_rect || !ui_tree_->draw_rect ||
        !ui_tree_->create_label || !ui_tree_->set_handle_position || !ui_tree_->set_handle_text) {
        return;
    }

    uint64_t root = kInvalidNodeHandle;
    uint64_t canvas = kInvalidNodeHandle;
    uint64_t lbl = kInvalidNodeHandle;
    std::string prev_text;
    {
        std::lock_guard lock(mutex_);
        root = active_game_root_;
        canvas = ghost_hud_canvas_;
        lbl = ghost_hud_label_;
        prev_text = last_hud_text_;
    }
    if (root == kInvalidNodeHandle || !ui_tree_->is_handle_valid(root)) return;

    std::ostringstream oss;
    oss << pace.ghost_label << "  "
        << (pace.score_delta >= 0 ? "+" : "") << pace.score_delta
        << "  (EX " << (pace.ex_delta >= 0 ? "+" : "") << pace.ex_delta << ")";
    const std::string text = oss.str();

    if (canvas == kInvalidNodeHandle || !ui_tree_->is_handle_valid(canvas)) {
        ArkUiVisibleRect vr{};
        if (!ui_tree_->get_visible_rect(&vr)) return;
        const float box_w = 290.0f;
        const float box_h = 38.0f;
        const float bx = vr.origin_x + vr.width - box_w - 20.0f;
        const float by = vr.origin_y + vr.height - box_h - 86.0f;

        canvas = ui_tree_->create_draw_node(kMetadata.id, root, 95);
        if (canvas == kInvalidNodeHandle) return;
        (void)ui_tree_->draw_solid_rect(canvas, bx, by, box_w, box_h, 14, 18, 30, 185);
        (void)ui_tree_->draw_rect(canvas, bx, by, box_w, box_h, 1.5f, 110, 210, 255, 200);
        lbl = ui_tree_->create_label(kMetadata.id, canvas, text.c_str(), 0.50f, 2);
        if (lbl != kInvalidNodeHandle) {
            (void)ui_tree_->set_handle_position(lbl, bx + box_w * 0.5f, by + box_h * 0.5f);
        }
        std::lock_guard lock(mutex_);
        ghost_hud_canvas_ = canvas;
        ghost_hud_label_ = lbl;
        last_hud_text_ = text;
        return;
    }

    if (text != prev_text && lbl != kInvalidNodeHandle && ui_tree_->is_handle_valid(lbl)) {
        (void)ui_tree_->set_handle_text(lbl, text.c_str());
        std::lock_guard lock(mutex_);
        last_hud_text_ = text;
    }
}

bool StandaloneReplayExtension::save_replay_locked(const ReplayData& data) {
    std::error_code ec;
    if (replays_dir_.empty()) return false;
    fs::create_directories(replays_dir_, ec);
    if (ec) return false;
    const auto bytes = serialize_binary(data);
    if (bytes.empty()) return false;
    const auto dst = fs::path(replays_dir_) / (data.summary.replay_id + ".arkrep");
    const std::string_view encoded(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    if (!replace_replay_file(dst, encoded)) {
        return false;
    }
    return update_pb_if_better_locked(data.summary);
}

void StandaloneReplayExtension::load_pb_index_locked() {
    if (replays_dir_.empty()) return;
    const fs::path p = fs::path(replays_dir_) / "pb_index.dat";
    std::ifstream in(p, std::ios::in);
    if (!in.is_open()) return;
    std::string line;
    while (std::getline(in, line)) {
        if (line.empty()) continue;
        const size_t p1 = line.find('|');
        if (p1 == std::string::npos) continue;
        const size_t p2 = line.find('|', p1 + 1);
        if (p2 == std::string::npos) continue;
        const std::string key = line.substr(0, p1);
        const int32_t score = static_cast<int32_t>(std::strtol(line.substr(p1 + 1, p2 - p1 - 1).c_str(), nullptr, 10));
        const std::string rid = line.substr(p2 + 1);
        std::error_code ec;
        if (!key.empty() && is_safe_replay_id(rid) &&
            fs::is_regular_file(p.parent_path() / (rid + ".arkrep"), ec)) {
            pb_index_[key] = PbEntry{score, rid};
        }
    }
}

bool StandaloneReplayExtension::save_pb_index_locked(const std::unordered_map<std::string, PbEntry>& index) const {
    if (replays_dir_.empty()) return false;
    std::ostringstream out;
    for (const auto& [key, entry] : index) {
        out << key << "|" << entry.best_score << "|" << entry.replay_id << "\n";
    }
    return out && replace_replay_file(fs::path(replays_dir_) / "pb_index.dat", out.str());
}

bool StandaloneReplayExtension::update_pb_if_better_locked(const ReplaySummary& summary) {
    if (summary.not_saved) return true;
    const std::string key = pb_key(summary.song_id, summary.difficulty);
    const auto it = pb_index_.find(key);
    if (it != pb_index_.end() && summary.total_score < it->second.best_score) return true;
    auto updated_index = pb_index_;
    updated_index[key] = PbEntry{summary.total_score, summary.replay_id};
    if (!save_pb_index_locked(updated_index)) return false;
    pb_index_ = std::move(updated_index);
    return true;
}

const ArkReplayAPI StandaloneReplayExtension::kReplayApiTable{
    ARK_REPLAY_API_VERSION,
    static_cast<uint32_t>(sizeof(ArkReplayAPI)),
    []() -> bool { return g_ext.load(std::memory_order_acquire) != nullptr; },
    [](bool enabled) {
        if (auto* s = g_ext.load(std::memory_order_acquire)) s->set_auto_record(enabled);
    },
    []() -> bool {
        auto* s = g_ext.load(std::memory_order_acquire);
        return s && s->is_auto_record_enabled();
    },
    []() -> bool {
        auto* s = g_ext.load(std::memory_order_acquire);
        return s && s->is_recording();
    },
    [](const char* song_id, int32_t diff) -> bool {
        auto* s = g_ext.load(std::memory_order_acquire);
        return s && song_id && song_id[0] && s->start_recording(song_id, diff, 0, {});
    },
    [](char* out_id, size_t out_cap) -> bool {
        auto* s = g_ext.load(std::memory_order_acquire);
        if (!s) return false;
        const auto sum = s->stop_recording(true);
        if (!sum) return false;
        copy_cstr(out_id, out_cap, sum->replay_id);
        return true;
    },
    [](const char* mod_id, const char* replay_id, bool launch_song, bool free_camera) -> bool {
        auto* s = g_ext.load(std::memory_order_acquire);
        if (!s || !mod_id || !replay_id) return false;
        ReplayPlaybackOptions opts;
        opts.launch_song = launch_song;
        opts.free_camera = free_camera;
        return s->start_playback(mod_id, replay_id, opts);
    },
    []() {
        if (auto* s = g_ext.load(std::memory_order_acquire)) s->stop_playback();
    },
    [](int32_t target_ms) -> bool {
        auto* s = g_ext.load(std::memory_order_acquire);
        return s && s->seek_playback(target_ms);
    },
    [](bool enabled) -> bool {
        auto* s = g_ext.load(std::memory_order_acquire);
        return s && s->set_free_camera(enabled);
    },
    [](ArkReplayPlaybackSnapshot* out) -> bool {
        auto* s = g_ext.load(std::memory_order_acquire);
        return s && s->get_playback_snapshot(out);
    },
    [](bool enabled) {
        if (auto* s = g_ext.load(std::memory_order_acquire)) s->set_auto_pb_ghost(enabled);
    },
    [](bool enabled) {
        if (auto* s = g_ext.load(std::memory_order_acquire)) s->set_ghost_hud_enabled(enabled);
    },
    [](const char* mod_id, const char* replay_id, const char* label) -> bool {
        auto* s = g_ext.load(std::memory_order_acquire);
        return s && mod_id && replay_id && s->load_ghost(mod_id, replay_id, label ? label : "");
    },
    []() {
        if (auto* s = g_ext.load(std::memory_order_acquire)) s->clear_ghost();
    },
    [](ArkGhostPaceSnapshot* out) -> bool {
        auto* s = g_ext.load(std::memory_order_acquire);
        return s && s->get_ghost_pace(out);
    },
    [](const char* song_id, int32_t diff, char* out_id, size_t out_cap) -> bool {
        auto* s = g_ext.load(std::memory_order_acquire);
        return s && song_id && s->get_pb_replay_id(song_id, diff, out_id, out_cap);
    },
    [](const char* mod_id) {
        if (auto* s = g_ext.load(std::memory_order_acquire); s && mod_id) s->unregister_mod(mod_id);
    },
};

} // namespace ark_replay_ext

ARK_SDK_PLUGIN_EXPORT uint32_t ark_mod_min_api_version(void) {
    return ARK_API_MAKE_VERSION(2u, 0u);
}

ARK_SDK_PLUGIN_EXPORT bool ark_mod_init(const ArkModContext* ctx,
                                        const ArkHostAPI* host,
                                        const ArkModMetadata** out_meta) {
    if (!ctx || !host || !out_meta ||
        !ARK_API_HAS_FIELD(host, ArkHostAPI, unsubscribe_binary_event) ||
        !host->import_mod_api || !host->export_mod_api || !host->unexport_mod_api ||
        !host->subscribe_binary_event || !host->unsubscribe_binary_event ||
        !host->publish_binary_event) {
        return false;
    }

    auto inst = std::make_unique<ark_replay_ext::StandaloneReplayExtension>();
    ark_replay_ext::g_ext.store(inst.get(), std::memory_order_release);
    if (!inst->init(ctx, host)) {
        ark_replay_ext::g_ext.store(nullptr, std::memory_order_release);
        return false;
    }
    ark_replay_ext::g_owned_ext = std::move(inst);
    *out_meta = &ark_replay_ext::kMetadata;
    return true;
}

ARK_SDK_PLUGIN_EXPORT void ark_mod_shutdown(void) {
    auto inst = std::move(ark_replay_ext::g_owned_ext);
    ark_replay_ext::g_ext.store(nullptr, std::memory_order_release);
    if (inst) {
        inst->shutdown();
    }
}
