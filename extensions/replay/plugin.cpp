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
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <sstream>
#include <utility>

namespace ark_replay_ext {
namespace {

namespace fs = std::filesystem;

constexpr char kReplayMagic[8] = {'A', 'R', 'K', 'R', 'E', 'P', '0', '1'};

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
    const uint32_t len = static_cast<uint32_t>(std::min<size_t>(s.size(), 65535));
    write_u32(buf, len);
    buf.insert(buf.end(), s.begin(), s.begin() + len);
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
    if (!r.read_u32(out.summary.format_version) || out.summary.format_version != kFormatVersion) {
        fail(out_error, "unsupported replay format version");
        return std::nullopt;
    }
    if (!r.read_str(out.summary.replay_id, 128) ||
        !r.read_str(out.summary.song_id, 256) ||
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
        if (!r.read_str(m, 128)) {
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
        replays_dir_ = std::string(dir);
        std::error_code ec;
        fs::create_directories(replays_dir_, ec);
        std::lock_guard lock(mutex_);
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
                        static_cast<StandaloneReplayExtension*>(ud)->sandbox_mode_.store(
                            p->mode, std::memory_order_release);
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

    sdk_.log(ARK_LOG_INFO, kMetadata.id,
             lua_registered_
                 ? "Standalone C-ABI replay extension initialized (ArkReplayAPI + ark.replay.*)"
                 : "Standalone C-ABI replay extension initialized (ArkReplayAPI only; no Lua host attached)");
    return true;
}

void StandaloneReplayExtension::shutdown() {
    stop_playback();
    destroy_ghost_hud();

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
    if (song_id.empty()) return fail(out_error, "song_id required for replay recording");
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
    active_rec_ = std::move(rec);
    recording_ = true;
    return true;
}

std::optional<ReplaySummary> StandaloneReplayExtension::stop_recording(bool save_to_disk,
                                                                       const ArkGameplaySnapshot* final_state,
                                                                       bool has_telemetry,
                                                                       double mean_delta_ms,
                                                                       double unstable_rate) {
    ReplayData finished;
    {
        std::lock_guard lock(mutex_);
        if (!recording_) return std::nullopt;
        recording_ = false;
        finished = std::move(active_rec_);
        active_rec_ = ReplayData{};
    }

    if (final_state) {
        finished.summary.total_score = final_state->score;
        finished.summary.ex_score = compute_ex_score(final_state->max_pure, final_state->pure);
        finished.summary.max_combo = std::max(finished.summary.max_combo, final_state->combo);
        finished.summary.max_pure = final_state->max_pure;
        finished.summary.pure = final_state->pure;
        finished.summary.far = final_state->far;
        finished.summary.lost = final_state->lost;
        finished.summary.final_hp = std::isfinite(final_state->hp) ? final_state->hp : 0.0f;
        finished.summary.cleared = (final_state->finished != 0 && finished.summary.final_hp >= 70.0f);
        finished.summary.duration_ms = std::max(finished.summary.duration_ms, final_state->time_ms);
    }
    if (has_telemetry) {
        finished.summary.mean_delta_ms = static_cast<float>(mean_delta_ms);
        finished.summary.unstable_rate = static_cast<float>(unstable_rate);
    }
    finished.summary.touch_count = finished.touches.size();
    finished.summary.judge_count = finished.judgements.size();

    std::stable_sort(finished.checkpoints.begin(), finished.checkpoints.end(),
                     [](const ReplayCheckpoint& a, const ReplayCheckpoint& b) {
                         return a.time_ms < b.time_ms;
                     });

    if (save_to_disk) {
        (void)save_replay(finished);
        std::lock_guard lock(mutex_);
        update_pb_if_better_locked(finished.summary);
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
    std::string dir;
    bool existed = false;
    {
        std::lock_guard lock(mutex_);
        existed = memory_replays_.erase(std::string(replay_id)) > 0;
        dir = replays_dir_;
        bool pb_changed = false;
        for (auto it = pb_index_.begin(); it != pb_index_.end();) {
            if (it->second.replay_id == replay_id) {
                it = pb_index_.erase(it);
                pb_changed = true;
            } else {
                ++it;
            }
        }
        if (pb_changed) save_pb_index_locked();
    }
    if (!dir.empty()) {
        std::error_code ec;
        const fs::path p = fs::path(dir) / (std::string(replay_id) + ".arkrep");
        if (fs::remove(p, ec)) existed = true;
    }
    return existed;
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
    auto loaded = load_replay(replay_id, out_error);
    if (!loaded) return false;

    const std::string song_id = loaded->summary.song_id;
    const int32_t diff = loaded->summary.difficulty;
    {
        std::lock_guard lock(mutex_);
        playback_active_ = true;
        playback_free_camera_ = opts.free_camera;
        free_camera_pose_ = {};
        playback_owner_mod_ = std::string(owner_mod_id);
        playback_data_ = std::move(*loaded);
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

        if (opts.start_ms > 0) {
            update_playback_cursors_locked(opts.start_ms, true);
        }
    }

    if (gameplay_ && ARK_API_HAS_FIELD(gameplay_, ArkGameplayAPI, latch_chart_not_saved) &&
        gameplay_->latch_chart_not_saved) {
        (void)gameplay_->latch_chart_not_saved("replay:playback");
    }
    if (input_pipeline_ && input_pipeline_->set_autoplay) {
        if (input_pipeline_->set_autoplay(kMetadata.id, true, 0)) {
            std::lock_guard lock(mutex_);
            playback_applied_autoplay_ = true;
        }
    }
    if (opts.launch_song && gameplay_ && gameplay_->launch_song) {
        if (!gameplay_->launch_song(song_id.c_str(), diff, 0)) {
            stop_playback();
            return fail(out_error, "failed to launch replay chart");
        }
    }
    return true;
}

void StandaloneReplayExtension::stop_playback() {
    bool undo_autoplay = false;
    bool reset_cam = false;
    {
        std::lock_guard lock(mutex_);
        if (!playback_active_) return;
        playback_active_ = false;
        undo_autoplay = playback_applied_autoplay_;
        reset_cam = playback_free_camera_;
        playback_applied_autoplay_ = false;
        playback_free_camera_ = false;
        free_camera_pose_ = {};
        playback_owner_mod_.clear();
        playback_data_ = ReplayData{};
        touch_cursor_ = 0;
        judge_cursor_ = 0;
        last_playback_time_ms_ = -2147483647;
        playback_active_touches_.clear();
        playback_state_ = ReplayPlaybackState{};
        playback_snap_ = ArkReplayPlaybackSnapshot{};
    }
    if (undo_autoplay && input_pipeline_ && input_pipeline_->set_autoplay) {
        (void)input_pipeline_->set_autoplay(kMetadata.id, false, 0);
    }
    if (reset_cam) {
        apply_free_camera_unlocked(false, FreeCameraPose{});
    }
}

bool StandaloneReplayExtension::seek_playback(int32_t target_ms, std::string* out_error) {
    if (sandbox_mode_.load(std::memory_order_acquire) != ARK_SANDBOX_OFFLINE) {
        return fail(out_error, "replay seek requires ARK_SANDBOX_OFFLINE");
    }
    {
        std::lock_guard lock(mutex_);
        if (!playback_active_) return fail(out_error, "no active replay playback");
        update_playback_cursors_locked(target_ms, true);
    }
    if (gameplay_ && ARK_API_HAS_FIELD(gameplay_, ArkGameplayAPI, seek_to_ms) &&
        gameplay_->seek_to_ms) {
        (void)gameplay_->seek_to_ms(target_ms, true, false);
    }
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
                                                ARK_GAMEPLAY_API_VERSION);
    if (!gameplay_) return false;

    input_pipeline_ = sdk_.import_api<ArkInputPipelineAPI>(ARK_INPUT_PIPELINE_API_MOD_ID,
                                                           ARK_INPUT_PIPELINE_API_NAME,
                                                           ARK_INPUT_PIPELINE_API_VERSION);
    ui_tree_ = sdk_.import_api<ArkUiTreeAPI>(ARK_UI_TREE_API_MOD_ID, ARK_UI_TREE_API_NAME,
                                             ARK_UI_TREE_API_VERSION);
    geometry_ = sdk_.import_api<ArkGeometryAPI>(ARK_GEOMETRY_API_MOD_ID, ARK_GEOMETRY_API_NAME,
                                                ARK_GEOMETRY_API_VERSION);
    return true;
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
    const std::string_view song_id(ev.song_id);
    {
        std::lock_guard lock(mutex_);
        active_game_root_ = ev.root_node_handle;
        last_known_time_ms_ = 0;
        is_pb_playback = playback_active_;
        if (!playback_active_ && auto_record_.load(std::memory_order_acquire) && !song_id.empty()) {
            start_rec = true;
        }
        if (!ghost_active_ && auto_pb_ghost_.load(std::memory_order_acquire) && !song_id.empty()) {
            const auto it = pb_index_.find(pb_key(song_id, ev.difficulty));
            if (it != pb_index_.end()) pb_to_load = it->second.replay_id;
        }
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

        if (ghost_active_) {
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
    std::optional<ArkGhostPaceSnapshot> emit_pace;
    {
        std::lock_guard lock(mutex_);
        last_known_time_ms_ = snap.time_ms;
        if (playback_active_) {
            update_playback_cursors_locked(snap.time_ms, false);
        }
        if (ghost_active_) {
            emit_pace = compute_and_store_ghost_pace_locked(snap.time_ms, snap, false);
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
    if (should_stop_rec) {
        const bool save = (ev.has_final_state != 0 && ev.final_state.finished != 0);
        (void)stop_recording(save,
                             ev.has_final_state ? &ev.final_state : nullptr,
                             ev.has_telemetry != 0,
                             ev.mean_delta_ms,
                             ev.unstable_rate);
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

        const int32_t lookback = (time_ms > 2000) ? (time_ms - 2000) : -100000;
        auto start_it = std::lower_bound(
            playback_data_.touches.begin(), tit, lookback,
            [](const ReplayTouchSample& s, int32_t t) { return s.time_ms < t; });
        for (auto it = start_it; it != tit; ++it) {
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

bool StandaloneReplayExtension::save_replay(const ReplayData& data) {
    if (!is_safe_replay_id(data.summary.replay_id)) return false;
    std::string dir;
    {
        std::lock_guard lock(mutex_);
        memory_replays_[data.summary.replay_id] = data;
        dir = replays_dir_;
    }
    if (!dir.empty()) {
        std::error_code ec;
        fs::create_directories(dir, ec);
        const auto bytes = serialize_binary(data);
        const fs::path dst = fs::path(dir) / (data.summary.replay_id + ".arkrep");
        const fs::path tmp = fs::path(dir) / (data.summary.replay_id + ".arkrep.tmp");
        {
            std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
            if (!out.is_open()) return false;
            out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
            if (!out.good()) return false;
        }
        fs::rename(tmp, dst, ec);
        if (ec) {
            fs::remove(dst, ec);
            fs::rename(tmp, dst, ec);
            if (ec) return false;
        }
    }
    return true;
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
        if (!key.empty() && is_safe_replay_id(rid)) {
            pb_index_[key] = PbEntry{score, rid};
        }
    }
}

void StandaloneReplayExtension::save_pb_index_locked() const {
    if (replays_dir_.empty()) return;
    std::error_code ec;
    fs::create_directories(replays_dir_, ec);
    const fs::path dst = fs::path(replays_dir_) / "pb_index.dat";
    const fs::path tmp = fs::path(replays_dir_) / "pb_index.dat.tmp";
    {
        std::ofstream out(tmp, std::ios::out | std::ios::trunc);
        if (!out.is_open()) return;
        for (const auto& [k, e] : pb_index_) {
            out << k << "|" << e.best_score << "|" << e.replay_id << "\n";
        }
    }
    fs::rename(tmp, dst, ec);
    if (ec) {
        fs::remove(dst, ec);
        fs::rename(tmp, dst, ec);
    }
}

void StandaloneReplayExtension::update_pb_if_better_locked(const ReplaySummary& summary) {
    if (summary.song_id.empty() || !is_safe_replay_id(summary.replay_id)) return;
    const std::string key = pb_key(summary.song_id, summary.difficulty);
    const auto it = pb_index_.find(key);
    if (it == pb_index_.end() || summary.total_score >= it->second.best_score) {
        pb_index_[key] = PbEntry{summary.total_score, summary.replay_id};
        save_pb_index_locked();
    }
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
    return ARK_API_VERSION_PACKED;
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
