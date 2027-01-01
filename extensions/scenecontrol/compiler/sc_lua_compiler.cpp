#include "sc_lua_compiler.hpp"
#include "../core/sc_builtin_text.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <map>
#include <cctype>
#include <cfloat>
#include <climits>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <memory>
#include <sstream>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#include <lua.h>
#include <lauxlib.h>
#include <lualib.h>

namespace ark_scenecontrol {

namespace {

namespace fs = std::filesystem;

constexpr char kEnvRegKey = 0;

constexpr const char* kMtXY = "ark.sc.xy";
constexpr const char* kMtXYZ = "ark.sc.xyz";
constexpr const char* kMtRGBA = "ark.sc.rgba";
constexpr const char* kMtHSVA = "ark.sc.hsva";
constexpr const char* kMtConvert = "ark.sc.convert";
constexpr const char* kMtValChan = "ark.sc.vchan";
constexpr const char* kMtStrChan = "ark.sc.schan";
constexpr const char* kMtTxtChan = "ark.sc.tchan";
constexpr const char* kMtTrigger = "ark.sc.trig";
constexpr const char* kMtCtrl = "ark.sc.ctrl";
constexpr const char* kMtScene = "ark.sc.scene";
constexpr const char* kMtPost = "ark.sc.post";
constexpr const char* kMtContext = "ark.sc.context";
constexpr const char* kMtChanBuilder = "ark.sc.chan_builder";
constexpr const char* kMtStrBuilder = "ark.sc.str_builder";
constexpr const char* kMtTxtBuilder = "ark.sc.txt_builder";
constexpr const char* kMtTrigBuilder = "ark.sc.trig_builder";
constexpr const char* kMtTrigChanBuilder = "ark.sc.tchan_builder";

constexpr uint64_t kHookStep = 100u;

constexpr int kMaxCommandArgs = 4096;

struct BoundedAllocState {
    ScLuaAllocationStage stage = ScLuaAllocationStage::Bootstrap;
    bool (*allow_growth)(ScLuaAllocationStage) noexcept = nullptr;
    size_t limit = kDefaultScLuaMemoryLimitBytes;
    size_t used = 0;
    size_t peak = 0;
};

void* bounded_lua_alloc(void* ud, void* ptr, size_t osize, size_t nsize) noexcept {
    auto* st = static_cast<BoundedAllocState*>(ud);
    const size_t old_bytes = ptr ? osize : 0u;
    if (nsize == 0u) {
        if (ptr) {
            st->used = (st->used >= old_bytes) ? (st->used - old_bytes) : 0u;
            std::free(ptr);
        }
        return nullptr;
    }
    if (nsize > old_bytes && ((nsize - old_bytes) > (st->limit - st->used) ||
                              (st->allow_growth && !st->allow_growth(st->stage)))) {
        return nullptr;
    }
    void* p = std::realloc(ptr, nsize);
    if (!p) return nullptr;
    st->used = (st->used >= old_bytes ? (st->used - old_bytes) : 0u) + nsize;
    if (st->used > st->peak) st->peak = st->used;
    return p;
}

std::string to_lower_ascii(std::string_view sv) {
    std::string out;
    out.reserve(sv.size());
    for (unsigned char c : sv) {
        out.push_back((c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : static_cast<char>(c));
    }
    return out;
}

fs::path path_from_utf8(std::string_view u8) {
    return fs::path(std::u8string_view(reinterpret_cast<const char8_t*>(u8.data()), u8.size()));
}

int32_t round_i32(double v) noexcept {
    if (!std::isfinite(v)) return 0;
    const double r = std::floor(v + 0.5);
    if (r <= static_cast<double>(INT32_MIN)) return INT32_MIN;
    if (r >= static_cast<double>(INT32_MAX)) return INT32_MAX;
    return static_cast<int32_t>(r);
}

std::string fmt_float(float v) {
    if (!std::isfinite(v)) return "0";
    const double iv = std::trunc(static_cast<double>(v));
    if (iv == static_cast<double>(v) && std::fabs(iv) < 1e7) {
        return std::to_string(static_cast<int64_t>(iv));
    }
    char buf[64]{};
    std::snprintf(buf, sizeof(buf), "%.7g", static_cast<double>(v));
    return std::string(buf);
}

// -----------------------------------------------------------------------------
// Value types (XY, XYZ, RGBA, HSVA) matching ArcCreate.Utility.Lua.Types
// -----------------------------------------------------------------------------
struct LuaXY { float x = 0.0f, y = 0.0f; };
struct LuaXYZ { float x = 0.0f, y = 0.0f, z = 0.0f; };
struct LuaRGBA { float r = 0.0f, g = 0.0f, b = 0.0f, a = 255.0f; };
struct LuaHSVA { float h = 0.0f, s = 0.0f, v = 0.0f, a = 1.0f; };

LuaHSVA rgba_to_hsva(float r, float g, float b, float a) noexcept {
    const float rf = r / 255.0f;
    const float gf = g / 255.0f;
    const float bf = b / 255.0f;
    const float cmax = std::max({rf, gf, bf});
    const float cmin = std::min({rf, gf, bf});
    const float delta = cmax - cmin;
    float h = 0.0f;
    if (delta > 1e-6f) {
        if (cmax == rf) h = 60.0f * std::fmod(((gf - bf) / delta), 6.0f);
        else if (cmax == gf) h = 60.0f * (((bf - rf) / delta) + 2.0f);
        else h = 60.0f * (((rf - gf) / delta) + 4.0f);
        if (h < 0.0f) h += 360.0f;
    }
    const float s = (cmax > 1e-6f) ? (delta / cmax) : 0.0f;
    return LuaHSVA{h, s, cmax, a / 255.0f};
}

LuaRGBA hsva_to_rgba(float h, float s, float v, float a) noexcept {
    float hh = std::fmod(h, 360.0f);
    if (hh < 0.0f) hh += 360.0f;
    const float c = v * s;
    const float x = c * (1.0f - std::fabs(std::fmod(hh / 60.0f, 2.0f) - 1.0f));
    const float m = v - c;
    float rf = 0.0f, gf = 0.0f, bf = 0.0f;
    if (hh < 60.0f) { rf = c; gf = x; bf = 0.0f; }
    else if (hh < 120.0f) { rf = x; gf = c; bf = 0.0f; }
    else if (hh < 180.0f) { rf = 0.0f; gf = c; bf = x; }
    else if (hh < 240.0f) { rf = 0.0f; gf = x; bf = c; }
    else if (hh < 300.0f) { rf = x; gf = 0.0f; bf = c; }
    else { rf = c; gf = 0.0f; bf = x; }
    return LuaRGBA{(rf + m) * 255.0f, (gf + m) * 255.0f, (bf + m) * 255.0f, a * 255.0f};
}

LuaRGBA hex_to_rgba(std::string_view hex) noexcept {
    if (!hex.empty() && hex.front() == '#') hex.remove_prefix(1);
    auto nibble = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
        if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
        return -1;
    };
    auto byte_at = [&](size_t idx) -> int {
        const int hi = nibble(hex[idx]);
        const int lo = nibble(hex[idx + 1]);
        return (hi < 0 || lo < 0) ? -1 : ((hi << 4) | lo);
    };
    if (hex.size() == 6 || hex.size() == 8) {
        const int r = byte_at(0), g = byte_at(2), b = byte_at(4);
        const int a = (hex.size() == 8) ? byte_at(6) : 255;
        if (r >= 0 && g >= 0 && b >= 0 && a >= 0) {
            return LuaRGBA{static_cast<float>(r), static_cast<float>(g),
                           static_cast<float>(b), static_cast<float>(a)};
        }
    }
    return LuaRGBA{0, 0, 0, 0};
}

// -----------------------------------------------------------------------------
// Compile-time IR objects (owned by CompilerEnv, referenced by uint32_t handle)
// -----------------------------------------------------------------------------
struct HandleUd {
    uint32_t id = kInvalidNode;
};

struct IrKey {
    int32_t timing = 0;
    float value = 0.0f;
    std::string easing_str = "s";
    int32_t override_idx = 0;
};

struct IrValChan {
    enum class Kind : uint8_t {
        Const, Key, Sum, Product, Negate, Inverse, Min, Max, Clamp, Condition,
        Exp, Modulo, Sine, Cos, Saw, Noise, Random, Fft,
        CtxTiming, CtxScore, CtxCombo, CtxDropRate, CtxBpm, CtxDivisor, CtxFloor,
        CtxGlobalOffset, CtxScreenWidth, CtxScreenHeight, CtxIs16By9, CtxIsMirrorOn,
        TrigAccumulate, TrigLoop, TrigStack, TrigSet,
    };

    Kind kind = Kind::Const;
    std::string name;
    bool has_name = false;
    float const_val = 0.0f;
    int32_t int_param[2] = {0, 0};
    float float_param[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    std::string easing_str = "l";
    std::string default_easing_str = "s";
    uint32_t args[5] = {kInvalidNode, kInvalidNode, kInvalidNode, kInvalidNode, kInvalidNode};
    std::vector<IrKey> keys;
    std::vector<uint32_t> triggers;
    uint32_t base_value = kInvalidNode;
};

struct IrStrKey {
    int32_t timing = 0;
    std::string value;
    int32_t override_idx = 0;
};

struct IrStrChan {
    std::vector<IrStrKey> keys;
};

struct IrTxtKey {
    int32_t timing = 0;
    std::string value;
    int32_t transition_from = 0;
    std::string easing_str = "s";
    int32_t override_idx = 0;
};

struct IrTxtChan {
    enum class Kind : uint8_t { Const, Key, Concat, FromValue };
    Kind kind = Kind::Const;
    std::string const_text;
    std::string default_easing_str = "s";
    bool transition_from_first_diff = true;
    std::vector<IrTxtKey> keys;
    std::vector<uint32_t> components;
    uint32_t source_val = kInvalidNode;
    int32_t max_len = 10;
    int32_t precision = 0;
};

struct IrTrigger {
    bool is_observe = false;
    // Observe
    uint32_t target = kInvalidNode;
    uint32_t above = kInvalidNode;
    uint32_t below = kInvalidNode;
    // Judgement
    bool on_max = false;
    bool on_perfect_early = false;
    bool on_perfect_late = false;
    bool on_good_early = false;
    bool on_good_late = false;
    bool on_miss_early = false;
    bool on_miss_late = false;
    int32_t target_timing_group = -1;
    // Common dispatch
    uint32_t disp_value = kInvalidNode;
    uint32_t disp_duration = kInvalidNode;
    std::string disp_easing;
    bool has_easing = false;
};

enum CtrlModBits : uint32_t {
    kCM_Position  = 1u << 0,
    kCM_Color     = 1u << 1,
    kCM_Layer     = 1u << 2,
    kCM_Text      = 1u << 3,
    kCM_NoteGroup = 1u << 4,
    kCM_Camera    = 1u << 5,
    kCM_Rect      = 1u << 6,
    kCM_Texture   = 1u << 7,
    kCM_Track     = 1u << 8,
};

// Legacy ArcCreate post-processing controller property order, last present
// before e81a5c91. Keep the flags separate from channel assignment.
struct PostSchema {
    const char* type;
    std::array<std::string_view, 19> overrides;
    std::array<std::string_view, 31> values;
    std::array<float, 31> defaults;
    std::string_view option{};
};
constexpr PostSchema kPostSchemas[] = {
    {"autoExposure", {"filtering","minluminance","maxluminance","keyvalue","speedup","speeddown"},
     {"filteringfrom","filteringto","minluminance","maxluminance","keyvalue","speedup","speeddown"},
     {50,95,0,0,1,2,1}, "eyeadaptation"},
    {"bloom", {"intensity","threshold","softknee","clamp","diffusion","anamorphicratio","color"},
     {"intensity","threshold","softknee","clamp","diffusion","anamorphicratio",
      "colorr","colorg","colorb","colora","colorh","colors","colorv"},
     {0,1,0.5f,65472,7,0,1,1,1,1,0,1,1}, "fastmode"},
    {"chromaticAberration", {"intensity"}, {"intensity"}, {0}, "fastmode"},
    {"colorGrading", {"temperature","tint","colorfilter","hueshift","saturation","brightness","contrast",
      "mixerredoutredin","mixerredoutbluein","mixerredoutgreenin","mixergreenoutredin","mixergreenoutbluein",
      "mixergreenoutgreenin","mixerblueoutredin","mixerblueoutbluein","mixerblueoutgreenin","lift","gamma","gain"},
     {"temperature","tint","colorr","colorg","colorb","colora","colorh","colors","colorv","contrast",
      "mixerredoutredin","mixerredoutbluein","mixerredoutgreenin","mixergreenoutredin","mixergreenoutbluein",
      "mixergreenoutgreenin","mixerblueoutredin","mixerblueoutbluein","mixerblueoutgreenin",
      "liftx","lifty","liftz","liftw","gammax","gammay","gammaz","gammaw","gainx","gainy","gainz","gainw"},
     {0,0,255,255,255,255,0,0,0,0,100,0,0,0,0,100,0,100,0,1,1,1,0,1,1,1,0,1,1,1,0}},
    {"depthOfField", {"focusdistance","aperture","focallength"},
     {"focusdistance","aperture","focallength"}, {10,10.1f,158}},
    {"grain", {"intensity","size","lumcontrib"}, {"intensity","size","lumcontrib"}, {0,1,0.8f}, "colored"},
    {"lensDistortion", {"intensity","intensityx","intensityy","centerx","centery","scale"},
     {"intensity","intensityx","intensityy","centerx","centery","scale"}, {0,1,1,0,0,1}},
    {"motionBlur", {"shutterangle","samplecount"}, {"shutterangle","samplecount"}, {270,10}},
    {"vignette", {"color","center","intensity","smoothness","roundness"},
     {"colorr","colorg","colorb","colora","colorh","colors","colorv","centerx","centery","intensity","smoothness","roundness"},
     {0,0,0,255,0,1,1,0.5f,0.5f,0,0.2f,1}, "rounded"},
};

struct IrController {
    const PostSchema* post = nullptr;
    std::vector<uint32_t> post_channels;
    bool post_enabled = false;
    uint32_t post_overrides = 0;
    int32_t post_option = 0;
    std::string serialized_type;
    bool is_persistent = true;
    bool default_active = true;
    uint32_t mod_bits = 0;
    uint32_t custom_parent = kInvalidNode;
    uint32_t active = kInvalidNode;

    // Position
    bool en_pos = false;
    uint32_t tx = kInvalidNode, ty = kInvalidNode, tz = kInvalidNode;
    uint32_t rx = kInvalidNode, ry = kInvalidNode, rz = kInvalidNode;
    uint32_t sx = kInvalidNode, sy = kInvalidNode, sz = kInvalidNode;
    // Color
    bool en_color = false;
    uint32_t cr = kInvalidNode, cg = kInvalidNode, cb = kInvalidNode, ca = kInvalidNode;
    uint32_t ch = kInvalidNode, cs = kInvalidNode, cv = kInvalidNode;
    // Layer
    bool en_layer = false;
    uint32_t layer_str = kInvalidNode;
    uint32_t sort = kInvalidNode, alpha = kInvalidNode;
    // Text
    bool en_text = false;
    uint32_t font_size = kInvalidNode, line_spacing = kInvalidNode;
    uint32_t text_chan = kInvalidNode;
    std::string custom_font;
    bool has_custom_font = false;
    // NoteGroup
    bool en_ng = false;
    uint32_t angle_x = kInvalidNode, angle_y = kInvalidNode;
    uint32_t rot_ind_x = kInvalidNode, rot_ind_y = kInvalidNode, rot_ind_z = kInvalidNode;
    uint32_t scale_ind_x = kInvalidNode, scale_ind_y = kInvalidNode, scale_ind_z = kInvalidNode;
    uint32_t judge_size_x = kInvalidNode, judge_size_y = kInvalidNode;
    uint32_t judge_off_x = kInvalidNode, judge_off_y = kInvalidNode, judge_off_z = kInvalidNode;
    bool en_droprate = false;
    uint32_t drop_rate = kInvalidNode;
    // Camera
    bool en_camera = false;
    uint32_t fov = kInvalidNode, tilt_factor = kInvalidNode;
    // Rect
    bool en_rect = false;
    uint32_t rect_w = kInvalidNode, rect_h = kInvalidNode;
    uint32_t anchor_min_x = kInvalidNode, anchor_min_y = kInvalidNode;
    uint32_t anchor_max_x = kInvalidNode, anchor_max_y = kInvalidNode;
    uint32_t pivot_x = kInvalidNode, pivot_y = kInvalidNode;
    // Texture
    bool en_tex = false;
    uint32_t tex_off_x = kInvalidNode, tex_off_y = kInvalidNode;
    uint32_t tex_scale_x = kInvalidNode, tex_scale_y = kInvalidNode;
    // Track
    bool en_track = false;
    uint32_t edge_l = kInvalidNode, edge_r = kInvalidNode;
    uint32_t lane1 = kInvalidNode, lane2 = kInvalidNode, lane3 = kInvalidNode, lane4 = kInvalidNode;
    std::string custom_skin;
    bool has_custom_skin = false;
};

struct RegisteredScCommand {
    int lua_func_ref = LUA_NOREF;
    int arg_count = 0;
};

// 128-bit FNV-1a content hash for optional .sc.json compile caching.
struct Hash128 {
    uint64_t h1 = 0xcbf29ce484222325ULL;
    uint64_t h2 = 0x84222325cbf29ce4ULL;

    void update(std::string_view sv) noexcept {
        for (unsigned char c : sv) {
            h1 ^= c;
            h1 *= 0x100000001b3ULL;
            h2 ^= static_cast<uint64_t>(c) + 0x9e3779b97f4a7c15ULL;
            h2 *= 0x100000001b3ULL;
        }
        h1 ^= 0xFFu;
        h1 *= 0x100000001b3ULL;
    }

    std::string hex() const {
        char buf[33]{};
        std::snprintf(buf, sizeof(buf), "%016llx%016llx",
                      static_cast<unsigned long long>(h1),
                      static_cast<unsigned long long>(h2));
        return std::string(buf, 32);
    }
};

std::string module_digest(std::string_view source) {
    Hash128 h;
    h.update(source);
    return h.hex();
}

struct CompilerEnv {
    std::map<std::string, std::string> disk_modules;
    bool cacheable = true;
    const ScLuaCompileOptions* opts = nullptr;
    const ark_scenecontrol_ext::AcChartTimeline* timeline = nullptr;
    ark_scenecontrol_ext::AcChartTimeline owned_timeline;
    lua_State* L = nullptr;
    uint64_t instructions = 0;
    uint64_t instruction_limit = kDefaultScLuaInstructionLimit;
    std::vector<ScLuaLogEntry> logs;

    std::vector<IrValChan> vchans;
    std::vector<IrStrChan> schans;
    std::vector<IrTxtChan> tchans;
    std::vector<IrTrigger> triggers;
    std::vector<IrController> ctrls;

    uint32_t ctx_lane_from = kInvalidNode;
    uint32_t ctx_lane_to = kInvalidNode;
    bool context_referenced = false;

    std::unordered_map<std::string, uint32_t> builtin_ctrls;
    std::unordered_map<int32_t, uint32_t> note_group_ctrls;
    std::vector<uint32_t> referenced_ctrls;
    std::unordered_set<uint32_t> referenced_ctrl_set;

    // Built-in command state
    bool trackdisplay_setup = false;
    uint32_t trackdisplay_alpha_ch = kInvalidNode;
    uint32_t trackdisplay_darken_ch = kInvalidNode;
    bool enwidenlanes_setup = false;
    uint32_t enwidenlanes_ch = kInvalidNode;
    bool enwidencamera_setup = false;
    uint32_t enwidencamera_ch = kInvalidNode;

    // Lua-registered scenecontrol commands
    std::unordered_map<std::string, RegisteredScCommand> lua_commands;

    // Confined require() state
    std::unordered_map<std::string, int> required_cache_refs;
    std::unordered_set<std::string> require_in_progress;
    fs::path canonical_sc_dir;
    bool has_sc_dir = false;

    uint32_t make_const(float v) {
        IrValChan ch;
        ch.kind = IrValChan::Kind::Const;
        ch.const_val = v;
        vchans.push_back(std::move(ch));
        return static_cast<uint32_t>(vchans.size() - 1);
    }

    uint32_t make_str_const(std::string s) {
        IrStrChan sc;
        sc.keys.push_back(IrStrKey{INT32_MIN, std::move(s), 0});
        schans.push_back(std::move(sc));
        return static_cast<uint32_t>(schans.size() - 1);
    }

    uint32_t make_txt_const(std::string s) {
        IrTxtChan tc;
        tc.kind = IrTxtChan::Kind::Const;
        tc.const_text = std::move(s);
        tchans.push_back(std::move(tc));
        return static_cast<uint32_t>(tchans.size() - 1);
    }

    uint32_t make_val_op(IrValChan::Kind k, uint32_t a0 = kInvalidNode, uint32_t a1 = kInvalidNode,
                         uint32_t a2 = kInvalidNode, uint32_t a3 = kInvalidNode, uint32_t a4 = kInvalidNode) {
        IrValChan ch;
        ch.kind = k;
        ch.args[0] = a0; ch.args[1] = a1; ch.args[2] = a2; ch.args[3] = a3; ch.args[4] = a4;
        vchans.push_back(std::move(ch));
        return static_cast<uint32_t>(vchans.size() - 1);
    }

    void add_referenced_ctrl(uint32_t cid) {
        if (cid == kInvalidNode || cid >= ctrls.size()) return;
        if (referenced_ctrl_set.insert(cid).second) {
            referenced_ctrls.push_back(cid);
        }
    }

    void apply_prefab_rest_position(IrController& c) {
        struct Entry { const char* key; float v[9]; };
        static constexpr Entry kRest[] = {
            {"track", {0.0f, 0.0f, 53.5f, 270.0f, 0.0f, 0.0f, 1.7896f, 1.0f, 1.0f}},
            {"videobg", {0.0f, -568.32f, -1.0f, 0.0f, 0.0f, 0.0f, 160.0f, 160.0f, 100.0f}},
            {"divline01", {-4.76f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.5587685f, 12.43724f, 1.0f}},
            {"divline12", {2.38f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.5587685f, 12.43724f, 1.0f}},
            {"divline23", {0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.5587685f, 12.43724f, 1.0f}},
            {"divline34", {-2.38f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.5587685f, 12.43724f, 1.0f}},
            {"divline45", {4.76f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.5587685f, 12.43724f, 1.0f}},
            {"info", {0.0f, -16.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.5f, 0.5f, 1.0f}},
            {"pause", {-118.0f, -23.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 1.0f, 1.0f}},
            {"title", {185.0f, -190.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 1.0f, 1.0f}},
            {"composer", {185.0f, -320.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 1.0f, 1.0f}},
            {"jacket", {17.0f, 67.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 1.0f, 1.0f}},
            {"score", {180.0f, 110.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 1.0f, 1.0f}},
            {"diffBg", {0.0f, 67.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 1.0f, 1.0f}},
            {"jacketBg", {-300.0f, 124.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 1.0f, 1.0f}},
            {"scoreTitle", {185.0f, 145.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 1.0f, 1.0f}},
        };
        if (c.serialized_type.empty() || c.serialized_type.front() == '$') return;
        for (const auto& e : kRest) {
            if (c.serialized_type != e.key) continue;
            c.tx = make_const(e.v[0]); c.ty = make_const(e.v[1]); c.tz = make_const(e.v[2]);
            c.rx = make_const(e.v[3]); c.ry = make_const(e.v[4]); c.rz = make_const(e.v[5]);
            c.sx = make_const(e.v[6]); c.sy = make_const(e.v[7]); c.sz = make_const(e.v[8]);
            if (std::string_view(e.key) == "videobg") c.layer_str = make_str_const("Background");
            break;
        }
    }

    void init_ctrl_defaults(IrController& c, float default_font_size = 40.0f, float default_line_spacing = 1.0f,
                            std::string default_text = {}) {
        c.active = make_const(c.default_active ? 1.0f : 0.0f);
        if (c.mod_bits & kCM_Position) {
            c.tx = make_const(0.0f); c.ty = make_const(0.0f); c.tz = make_const(0.0f);
            c.rx = make_const(0.0f); c.ry = make_const(0.0f); c.rz = make_const(0.0f);
            c.sx = make_const(1.0f); c.sy = make_const(1.0f); c.sz = make_const(1.0f);
        }
        apply_prefab_rest_position(c);
        if (c.mod_bits & kCM_Color) {
            c.cr = make_const(255.0f); c.cg = make_const(255.0f);
            c.cb = make_const(255.0f); c.ca = make_const(255.0f);
            c.ch = make_const(0.0f); c.cs = make_const(0.0f); c.cv = make_const(0.0f);
        }
        if (c.mod_bits & kCM_Layer) {
            c.layer_str = make_str_const("Default");
            c.sort = make_const(0.0f);
            c.alpha = make_const(255.0f);
        }
        if (c.mod_bits & kCM_Text) {
            c.font_size = make_const(default_font_size);
            c.line_spacing = make_const(default_line_spacing);
            c.text_chan = make_txt_const(std::move(default_text));
        }
        if (c.mod_bits & kCM_NoteGroup) {
            c.angle_x = make_const(0.0f); c.angle_y = make_const(0.0f);
            c.rot_ind_x = make_const(0.0f); c.rot_ind_y = make_const(0.0f); c.rot_ind_z = make_const(0.0f);
            c.scale_ind_x = make_const(1.0f); c.scale_ind_y = make_const(1.0f); c.scale_ind_z = make_const(1.0f);
            c.judge_size_x = make_const(1.0f); c.judge_size_y = make_const(1.0f);
            c.judge_off_x = make_const(0.0f); c.judge_off_y = make_const(0.0f); c.judge_off_z = make_const(0.0f);
            // Match ArcCreate GroupProperties.DropRateSC fallback: default to global DropRate.
            c.drop_rate = make_val_op(IrValChan::Kind::CtxDropRate);
        }
        if (c.mod_bits & kCM_Camera) {
            c.fov = make_const(0.0f);
            c.tilt_factor = make_const(1.0f);
        }
        if (c.mod_bits & kCM_Rect) {
            c.rect_w = make_const(100.0f); c.rect_h = make_const(100.0f);
            c.anchor_min_x = make_const(0.5f); c.anchor_min_y = make_const(0.5f);
            c.anchor_max_x = make_const(0.5f); c.anchor_max_y = make_const(0.5f);
            c.pivot_x = make_const(0.5f); c.pivot_y = make_const(0.5f);
        }
        if (c.mod_bits & kCM_Texture) {
            c.tex_off_x = make_const(0.0f); c.tex_off_y = make_const(0.0f);
            c.tex_scale_x = make_const(1.0f); c.tex_scale_y = make_const(1.0f);
        }
        if (c.mod_bits & kCM_Track) {
            c.edge_l = make_const(255.0f); c.edge_r = make_const(255.0f);
            c.lane1 = make_const(255.0f); c.lane2 = make_const(255.0f);
            c.lane3 = make_const(255.0f); c.lane4 = make_const(255.0f);
        }
    }

    uint32_t get_or_create_builtin(std::string_view type_name, uint32_t mods, bool def_active = true,
                                   std::string def_text = {}) {
        const std::string key(type_name);
        if (auto it = builtin_ctrls.find(key); it != builtin_ctrls.end()) {
            add_referenced_ctrl(it->second);
            return it->second;
        }
        IrController c;
        c.serialized_type = key;
        c.is_persistent = true;
        c.default_active = def_active;
        c.mod_bits = mods;
        init_ctrl_defaults(c, builtin_text(key).size, 0.0f, std::move(def_text));
        // Sprite children use the built-in RectTransform even if no rect
        // property has been animated. Match the exported Unity prefabs.
        if (key == "jacket") {
            c.rect_w = c.rect_h = make_const(201.0f);
            c.pivot_x = c.pivot_y = make_const(0.0f);
        } else if (key == "bg") {
            c.rect_w = make_const(2048.0f);
            c.rect_h = make_const(1536.0f);
        }
        ctrls.push_back(std::move(c));
        const uint32_t cid = static_cast<uint32_t>(ctrls.size() - 1);
        builtin_ctrls.emplace(key, cid);
        add_referenced_ctrl(cid);
        return cid;
    }

    uint32_t get_or_create_notegroup(int32_t tg) {
        if (auto it = note_group_ctrls.find(tg); it != note_group_ctrls.end()) {
            add_referenced_ctrl(it->second);
            return it->second;
        }
        IrController c;
        c.serialized_type = "tg." + std::to_string(tg);
        c.is_persistent = true;
        c.default_active = true;
        c.mod_bits = kCM_Position | kCM_Color | kCM_NoteGroup;
        init_ctrl_defaults(c);
        ctrls.push_back(std::move(c));
        const uint32_t cid = static_cast<uint32_t>(ctrls.size() - 1);
        note_group_ctrls.emplace(tg, cid);
        add_referenced_ctrl(cid);
        return cid;
    }

    void key_channel_add(uint32_t vid, int32_t timing, float value, std::string_view easing_opt) {
        IrValChan& ch = vchans[vid];
        std::string estr = easing_opt.empty() ? ch.default_easing_str : std::string(easing_opt);
        int32_t ov = 0;
        for (const auto& k : ch.keys) {
            if (k.timing == timing && k.override_idx >= ov) ov = k.override_idx + 1;
        }
        ch.keys.push_back(IrKey{timing, value, std::move(estr), ov});
        std::sort(ch.keys.begin(), ch.keys.end(), [](const IrKey& a, const IrKey& b) {
            if (a.timing != b.timing) return a.timing < b.timing;
            return a.override_idx < b.override_idx;
        });
    }

    float eval_val_compile_time(uint32_t vid, int32_t timing, int depth = 0) const {
        if (vid >= vchans.size() || depth > 64) return 0.0f;
        const IrValChan& ch = vchans[vid];
        switch (ch.kind) {
            case IrValChan::Kind::Const: return ch.const_val;
            case IrValChan::Kind::Key: {
                if (ch.keys.empty()) return 0.0f;
                if (ch.keys.size() == 1 || timing <= ch.keys.front().timing) return ch.keys.front().value;
                if (timing >= ch.keys.back().timing) return ch.keys.back().value;
                size_t lo = 0, hi = ch.keys.size();
                while (lo < hi) {
                    const size_t mid = lo + ((hi - lo) >> 1);
                    if (ch.keys[mid].timing <= timing) lo = mid + 1;
                    else hi = mid;
                }
                const size_t idx = (lo > 0) ? (lo - 1) : 0;
                const IrKey& k1 = ch.keys[idx];
                const IrKey& k2 = ch.keys[idx + 1];
                if (k1.timing == k2.timing) return k1.override_idx > k2.override_idx ? k1.value : k2.value;
                const float p = static_cast<float>(timing - k1.timing) / static_cast<float>(k2.timing - k1.timing);
                return eval_sc_easing(parse_sc_easing(k1.easing_str), k1.value, k2.value, p);
            }
            case IrValChan::Kind::Sum:
                return eval_val_compile_time(ch.args[0], timing, depth + 1) +
                       eval_val_compile_time(ch.args[1], timing, depth + 1);
            case IrValChan::Kind::Product:
                return eval_val_compile_time(ch.args[0], timing, depth + 1) *
                       eval_val_compile_time(ch.args[1], timing, depth + 1);
            case IrValChan::Kind::Negate:
                return -eval_val_compile_time(ch.args[0], timing, depth + 1);
            case IrValChan::Kind::Inverse: {
                const float d = eval_val_compile_time(ch.args[0], timing, depth + 1);
                return d == 0.0f ? 0.0f : (1.0f / d);
            }
            case IrValChan::Kind::Min:
                return std::min(eval_val_compile_time(ch.args[0], timing, depth + 1),
                                eval_val_compile_time(ch.args[1], timing, depth + 1));
            case IrValChan::Kind::Max:
                return std::max(eval_val_compile_time(ch.args[0], timing, depth + 1),
                                eval_val_compile_time(ch.args[1], timing, depth + 1));
            case IrValChan::Kind::Clamp:
                return std::clamp(eval_val_compile_time(ch.args[0], timing, depth + 1),
                                  eval_val_compile_time(ch.args[1], timing, depth + 1),
                                  eval_val_compile_time(ch.args[2], timing, depth + 1));
            case IrValChan::Kind::Condition: {
                const float c = eval_val_compile_time(ch.args[0], timing, depth + 1);
                const float t = eval_val_compile_time(ch.args[1], timing, depth + 1);
                if (c > t) return eval_val_compile_time(ch.args[2], timing, depth + 1);
                if (c < t) return eval_val_compile_time(ch.args[4], timing, depth + 1);
                return eval_val_compile_time(ch.args[3], timing, depth + 1);
            }
            case IrValChan::Kind::Exp:
                return std::pow(eval_val_compile_time(ch.args[0], timing, depth + 1),
                                eval_val_compile_time(ch.args[1], timing, depth + 1));
            case IrValChan::Kind::Modulo: {
                const float b = eval_val_compile_time(ch.args[1], timing, depth + 1);
                return b == 0.0f ? 0.0f : std::fmod(eval_val_compile_time(ch.args[0], timing, depth + 1), b);
            }
            case IrValChan::Kind::Sine: {
                const float period = eval_val_compile_time(ch.args[0], timing, depth + 1);
                if (period == 0.0f) return 0.0f;
                const float offset = eval_val_compile_time(ch.args[1], timing, depth + 1);
                const float mn = eval_val_compile_time(ch.args[2], timing, depth + 1);
                const float mx = eval_val_compile_time(ch.args[3], timing, depth + 1);
                return mn + (mx - mn) * std::sin((2.0f * 3.14159265358979323846f / period) * (timing + offset));
            }
            case IrValChan::Kind::Cos: {
                const float period = eval_val_compile_time(ch.args[0], timing, depth + 1);
                if (period == 0.0f) return 0.0f;
                const float offset = eval_val_compile_time(ch.args[1], timing, depth + 1);
                const float mn = eval_val_compile_time(ch.args[2], timing, depth + 1);
                const float mx = eval_val_compile_time(ch.args[3], timing, depth + 1);
                return mn + (mx - mn) * std::cos((2.0f * 3.14159265358979323846f / period) * (timing + offset));
            }
            case IrValChan::Kind::Saw: {
                const float period = eval_val_compile_time(ch.args[0], timing, depth + 1);
                if (period == 0.0f) return 0.0f;
                const float offset = eval_val_compile_time(ch.args[1], timing, depth + 1);
                const float mn = eval_val_compile_time(ch.args[2], timing, depth + 1);
                const float mx = eval_val_compile_time(ch.args[3], timing, depth + 1);
                const float looped = std::fmod(static_cast<float>(timing) + offset, period);
                return eval_sc_easing(parse_sc_easing(ch.easing_str), mn, mx, looped / period);
            }
            case IrValChan::Kind::CtxTiming:
                return static_cast<float>(timing);
            case IrValChan::Kind::CtxBpm:
                return timeline ? timeline->bpm_at(ch.int_param[0], static_cast<double>(timing)) : 100.0f;
            case IrValChan::Kind::CtxDivisor:
                return timeline ? timeline->divisor_at(ch.int_param[0], static_cast<double>(timing)) : 4.0f;
            case IrValChan::Kind::CtxFloor:
                return timeline ? static_cast<float>(timeline->floor_position_at(ch.int_param[0], static_cast<double>(timing))) : 0.0f;
            case IrValChan::Kind::CtxDropRate:
                return opts ? opts->default_drop_rate : ark_scenecontrol_ext::kDefaultDropRate;
            case IrValChan::Kind::CtxGlobalOffset:
                return (opts && opts->document) ? static_cast<float>(opts->document->audio_offset) : 0.0f;
            case IrValChan::Kind::CtxScreenWidth:
                return opts ? opts->default_screen_width : 1280.0f;
            case IrValChan::Kind::CtxScreenHeight:
                return opts ? opts->default_screen_height : 720.0f;
            case IrValChan::Kind::CtxIs16By9: {
                const float sw = opts ? opts->default_screen_width : 1280.0f;
                const float sh = opts ? opts->default_screen_height : 720.0f;
                return (sh > 0.0f && (sw / sh) >= 1.75f) ? 1.0f : 0.0f;
            }
            case IrValChan::Kind::CtxIsMirrorOn:
                return (opts && opts->default_mirror) ? 1.0f : 0.0f;
            default:
                return 0.0f;
        }
    }

    std::string eval_str_compile_time(uint32_t sid, int32_t timing) const {
        if (sid >= schans.size()) return {};
        const auto& keys = schans[sid].keys;
        if (keys.empty()) return {};
        if (keys.size() == 1 || timing <= keys.front().timing) return keys.front().value;
        if (timing >= keys.back().timing) return keys.back().value;
        size_t lo = 0, hi = keys.size();
        while (lo < hi) {
            const size_t mid = lo + ((hi - lo) >> 1);
            if (keys[mid].timing <= timing) lo = mid + 1;
            else hi = mid;
        }
        return keys[(lo > 0) ? (lo - 1) : 0].value;
    }

    uint32_t find_val_by_name(uint32_t vid, std::string_view target_name, int depth = 0) const {
        if (vid >= vchans.size() || depth > 64) return kInvalidNode;
        const IrValChan& ch = vchans[vid];
        if (!ch.name.empty() && ch.name == target_name) return vid;
        for (uint32_t child : ch.args) {
            if (child != kInvalidNode) {
                const uint32_t found = find_val_by_name(child, target_name, depth + 1);
                if (found != kInvalidNode) return found;
            }
        }
        return kInvalidNode;
    }

    void copy_all_channels(uint32_t dst_id, uint32_t src_id) {
        if (dst_id >= ctrls.size() || src_id >= ctrls.size()) return;
        const IrController src = ctrls[src_id]; // copy value before mutating
        IrController& dst = ctrls[dst_id];
        if ((dst.mod_bits & kCM_Position) && (src.mod_bits & kCM_Position)) {
            dst.tx = src.tx; dst.ty = src.ty; dst.tz = src.tz;
            dst.rx = src.rx; dst.ry = src.ry; dst.rz = src.rz;
            dst.sx = src.sx; dst.sy = src.sy; dst.sz = src.sz;
            dst.en_pos = src.en_pos;
        }
        if ((dst.mod_bits & kCM_Color) && (src.mod_bits & kCM_Color)) {
            dst.cr = src.cr; dst.cg = src.cg; dst.cb = src.cb; dst.ca = src.ca;
            dst.ch = src.ch; dst.cs = src.cs; dst.cv = src.cv;
            dst.en_color = src.en_color;
        }
        if ((dst.mod_bits & kCM_Layer) && (src.mod_bits & kCM_Layer)) {
            dst.layer_str = src.layer_str; dst.sort = src.sort; dst.alpha = src.alpha;
            dst.en_layer = src.en_layer;
        }
        if ((dst.mod_bits & kCM_Text) && (src.mod_bits & kCM_Text)) {
            dst.font_size = src.font_size; dst.line_spacing = src.line_spacing;
            dst.text_chan = src.text_chan; dst.en_text = src.en_text;
        }
        if ((dst.mod_bits & kCM_NoteGroup) && (src.mod_bits & kCM_NoteGroup)) {
            dst.angle_x = src.angle_x; dst.angle_y = src.angle_y;
            dst.rot_ind_x = src.rot_ind_x; dst.rot_ind_y = src.rot_ind_y; dst.rot_ind_z = src.rot_ind_z;
            dst.scale_ind_x = src.scale_ind_x; dst.scale_ind_y = src.scale_ind_y; dst.scale_ind_z = src.scale_ind_z;
            dst.drop_rate = src.drop_rate;
            dst.judge_off_x = src.judge_off_x; dst.judge_off_y = src.judge_off_y; dst.judge_off_z = src.judge_off_z;
            dst.judge_size_x = src.judge_size_x; dst.judge_size_y = src.judge_size_y;
            dst.en_ng = src.en_ng;
            dst.en_droprate = src.en_droprate;
        }
        if ((dst.mod_bits & kCM_Camera) && (src.mod_bits & kCM_Camera)) {
            dst.fov = src.fov; dst.tilt_factor = src.tilt_factor;
            dst.en_camera = src.en_camera;
        }
        if ((dst.mod_bits & kCM_Rect) && (src.mod_bits & kCM_Rect)) {
            dst.rect_w = src.rect_w; dst.rect_h = src.rect_h;
            dst.anchor_min_x = src.anchor_min_x; dst.anchor_min_y = src.anchor_min_y;
            dst.anchor_max_x = src.anchor_max_x; dst.anchor_max_y = src.anchor_max_y;
            dst.pivot_x = src.pivot_x; dst.pivot_y = src.pivot_y;
            dst.en_rect = src.en_rect;
        }
        if ((dst.mod_bits & kCM_Texture) && (src.mod_bits & kCM_Texture)) {
            dst.tex_off_x = src.tex_off_x; dst.tex_off_y = src.tex_off_y;
            dst.tex_scale_x = src.tex_scale_x; dst.tex_scale_y = src.tex_scale_y;
            dst.en_tex = src.en_tex;
        }
        if ((dst.mod_bits & kCM_Track) && (src.mod_bits & kCM_Track)) {
            dst.edge_l = src.edge_l; dst.edge_r = src.edge_r;
            dst.lane1 = src.lane1; dst.lane2 = src.lane2;
            dst.lane3 = src.lane3; dst.lane4 = src.lane4;
            dst.en_track = src.en_track;
        }
    }

    uint32_t clone_controller(uint32_t src_id) {
        if (src_id >= ctrls.size()) return kInvalidNode;
        IrController copy = ctrls[src_id];
        copy.is_persistent = false;
        if (!copy.serialized_type.empty() && copy.serialized_type[0] != '$') {
            copy.serialized_type.insert(copy.serialized_type.begin(), '$');
        }
        ctrls.push_back(std::move(copy));
        const uint32_t new_id = static_cast<uint32_t>(ctrls.size() - 1);
        add_referenced_ctrl(new_id);
        return new_id;
    }

    // Emit canonical ScUnitSpec list matching ArcCreate ScenecontrolSerialization.cs.
    std::vector<ScUnitSpec> emit_units() const {
        std::vector<ScUnitSpec> out;
        if (referenced_ctrls.empty() && !context_referenced) {
            return out;
        }

        // Unit 0: versioning (EnabledFeatures.All = 7)
        out.push_back({"versioning", {ScUnitProp::integer(SC_FEATURE_ALL)}});

        std::unordered_map<uint64_t, int32_t> id_lookup;
        auto make_key = [](uint8_t kind, uint32_t id) -> uint64_t {
            return (static_cast<uint64_t>(kind) << 32) | static_cast<uint64_t>(id);
        };

        auto emit_val = [&](auto& self, uint32_t vid) -> int32_t {
            if (vid == kInvalidNode || vid >= vchans.size()) return -1;
            const uint64_t key = make_key(1, vid);
            if (auto it = id_lookup.find(key); it != id_lookup.end()) return it->second;
            const int32_t uid = static_cast<int32_t>(out.size());
            id_lookup.emplace(key, uid);
            out.push_back({});

            const IrValChan& ch = vchans[vid];
            ScUnitSpec spec;
            switch (ch.kind) {
                case IrValChan::Kind::Const:
                    spec.type = "channel.const";
                    spec.properties.push_back(ScUnitProp::number(ch.const_val));
                    break;
                case IrValChan::Kind::Key:
                    spec.type = "channel.key";
                    for (const auto& k : ch.keys) {
                        spec.properties.push_back(ScUnitProp::string(
                            std::to_string(k.timing) + "," + fmt_float(k.value) + "," + k.easing_str));
                    }
                    break;
                case IrValChan::Kind::Sum:
                    spec.type = "channel.sum";
                    spec.properties.push_back(ScUnitProp::ref(self(self, ch.args[0])));
                    spec.properties.push_back(ScUnitProp::ref(self(self, ch.args[1])));
                    break;
                case IrValChan::Kind::Product:
                    spec.type = "channel.product";
                    spec.properties.push_back(ScUnitProp::ref(self(self, ch.args[0])));
                    spec.properties.push_back(ScUnitProp::ref(self(self, ch.args[1])));
                    break;
                case IrValChan::Kind::Negate:
                    spec.type = "channel.negate";
                    spec.properties.push_back(ScUnitProp::ref(self(self, ch.args[0])));
                    break;
                case IrValChan::Kind::Inverse:
                    spec.type = "channel.inverse";
                    spec.properties.push_back(ScUnitProp::ref(self(self, ch.args[0])));
                    break;
                case IrValChan::Kind::Min:
                    spec.type = "channel.min";
                    spec.properties.push_back(ScUnitProp::ref(self(self, ch.args[0])));
                    spec.properties.push_back(ScUnitProp::ref(self(self, ch.args[1])));
                    break;
                case IrValChan::Kind::Max:
                    spec.type = "channel.max";
                    spec.properties.push_back(ScUnitProp::ref(self(self, ch.args[0])));
                    spec.properties.push_back(ScUnitProp::ref(self(self, ch.args[1])));
                    break;
                case IrValChan::Kind::Clamp:
                    spec.type = "channel.clamp";
                    for (int i = 0; i < 3; ++i) spec.properties.push_back(ScUnitProp::ref(self(self, ch.args[i])));
                    break;
                case IrValChan::Kind::Condition:
                    spec.type = "channel.condition";
                    for (int i = 0; i < 5; ++i) spec.properties.push_back(ScUnitProp::ref(self(self, ch.args[i])));
                    break;
                case IrValChan::Kind::Exp:
                    spec.type = "channel.exp";
                    spec.properties.push_back(ScUnitProp::ref(self(self, ch.args[0])));
                    spec.properties.push_back(ScUnitProp::ref(self(self, ch.args[1])));
                    break;
                case IrValChan::Kind::Modulo:
                    spec.type = "channel.modulo";
                    spec.properties.push_back(ScUnitProp::ref(self(self, ch.args[0])));
                    spec.properties.push_back(ScUnitProp::ref(self(self, ch.args[1])));
                    break;
                case IrValChan::Kind::Sine:
                    spec.type = "channel.sine";
                    for (int i = 0; i < 4; ++i) spec.properties.push_back(ScUnitProp::ref(self(self, ch.args[i])));
                    break;
                case IrValChan::Kind::Cos:
                    spec.type = "channel.cos";
                    for (int i = 0; i < 4; ++i) spec.properties.push_back(ScUnitProp::ref(self(self, ch.args[i])));
                    break;
                case IrValChan::Kind::Saw:
                    spec.type = "channel.saw";
                    for (int i = 0; i < 4; ++i) spec.properties.push_back(ScUnitProp::ref(self(self, ch.args[i])));
                    spec.properties.push_back(ScUnitProp::string(ch.easing_str));
                    break;
                case IrValChan::Kind::Noise:
                    spec.type = "channel.noise";
                    for (int i = 0; i < 5; ++i) spec.properties.push_back(ScUnitProp::ref(self(self, ch.args[i])));
                    break;
                case IrValChan::Kind::Random:
                    spec.type = "channel.random";
                    spec.properties.push_back(ScUnitProp::integer(ch.int_param[0]));
                    spec.properties.push_back(ScUnitProp::ref(self(self, ch.args[0])));
                    spec.properties.push_back(ScUnitProp::ref(self(self, ch.args[1])));
                    break;
                case IrValChan::Kind::Fft:
                    spec.type = "channel.fft";
                    spec.properties.push_back(ScUnitProp::integer(ch.int_param[0]));
                    spec.properties.push_back(ScUnitProp::integer(ch.int_param[1]));
                    spec.properties.push_back(ScUnitProp::number(ch.float_param[0]));
                    spec.properties.push_back(ScUnitProp::number(ch.float_param[1]));
                    spec.properties.push_back(ScUnitProp::number(ch.float_param[2]));
                    spec.properties.push_back(ScUnitProp::number(ch.float_param[3]));
                    break;
                case IrValChan::Kind::CtxTiming:       spec.type = "channel.context.currenttiming"; break;
                case IrValChan::Kind::CtxScore:        spec.type = "channel.context.currentscore"; break;
                case IrValChan::Kind::CtxCombo:        spec.type = "channel.context.currentcombo"; break;
                case IrValChan::Kind::CtxDropRate:     spec.type = "channel.context.droprate"; break;
                case IrValChan::Kind::CtxGlobalOffset: spec.type = "channel.context.globaloffset"; break;
                case IrValChan::Kind::CtxScreenWidth:  spec.type = "channel.context.screenwidth"; break;
                case IrValChan::Kind::CtxScreenHeight: spec.type = "channel.context.screenheight"; break;
                case IrValChan::Kind::CtxIs16By9:      spec.type = "channel.context.is16by9"; break;
                case IrValChan::Kind::CtxIsMirrorOn:   spec.type = "channel.context.ismirroron"; break;
                case IrValChan::Kind::CtxBpm:
                    spec.type = "channel.context.bpm";
                    spec.properties.push_back(ScUnitProp::integer(ch.int_param[0]));
                    break;
                case IrValChan::Kind::CtxDivisor:
                    spec.type = "channel.context.divisor";
                    spec.properties.push_back(ScUnitProp::integer(ch.int_param[0]));
                    break;
                case IrValChan::Kind::CtxFloor:
                    spec.type = "channel.context.floorposition";
                    spec.properties.push_back(ScUnitProp::integer(ch.int_param[0]));
                    break;
                case IrValChan::Kind::TrigAccumulate:
                case IrValChan::Kind::TrigLoop:
                case IrValChan::Kind::TrigStack:
                case IrValChan::Kind::TrigSet: {
                    if (ch.kind == IrValChan::Kind::TrigAccumulate) spec.type = "channel.trigger.accumulate";
                    else if (ch.kind == IrValChan::Kind::TrigLoop) spec.type = "channel.trigger.loop";
                    else if (ch.kind == IrValChan::Kind::TrigStack) spec.type = "channel.trigger.stack";
                    else spec.type = "channel.trigger.set";

                    for (uint32_t tid : ch.triggers) {
                        const uint64_t tkey = make_key(4, tid);
                        int32_t tuid = -1;
                        if (auto it = id_lookup.find(tkey); it != id_lookup.end()) {
                            tuid = it->second;
                        } else if (tid < triggers.size()) {
                            tuid = static_cast<int32_t>(out.size());
                            id_lookup.emplace(tkey, tuid);
                            out.push_back({});
                            const IrTrigger& tr = triggers[tid];
                            ScUnitSpec tspec;
                            if (tr.is_observe) {
                                tspec.type = "trigger.observe";
                                tspec.properties.push_back(ScUnitProp::ref(self(self, tr.target)));
                                tspec.properties.push_back(ScUnitProp::ref(self(self, tr.above)));
                                tspec.properties.push_back(ScUnitProp::ref(self(self, tr.below)));
                                tspec.properties.push_back(ScUnitProp::ref(self(self, tr.disp_value)));
                                tspec.properties.push_back(ScUnitProp::ref(self(self, tr.disp_duration)));
                                tspec.properties.push_back(tr.has_easing ? ScUnitProp::string(tr.disp_easing)
                                                                         : ScUnitProp::null_prop());
                            } else {
                                tspec.type = "trigger.judgement";
                                tspec.properties.push_back(ScUnitProp::boolean(tr.on_max));
                                tspec.properties.push_back(ScUnitProp::boolean(tr.on_perfect_early));
                                tspec.properties.push_back(ScUnitProp::boolean(tr.on_perfect_late));
                                tspec.properties.push_back(ScUnitProp::boolean(tr.on_good_early));
                                tspec.properties.push_back(ScUnitProp::boolean(tr.on_good_late));
                                tspec.properties.push_back(ScUnitProp::boolean(tr.on_miss_early));
                                tspec.properties.push_back(ScUnitProp::boolean(tr.on_miss_late));
                                tspec.properties.push_back(ScUnitProp::ref(self(self, tr.disp_value)));
                                tspec.properties.push_back(ScUnitProp::ref(self(self, tr.disp_duration)));
                                tspec.properties.push_back(tr.has_easing ? ScUnitProp::string(tr.disp_easing)
                                                                         : ScUnitProp::null_prop());
                                tspec.properties.push_back(ScUnitProp::integer(tr.target_timing_group));
                            }
                            out[static_cast<size_t>(tuid)] = std::move(tspec);
                        }
                        spec.properties.push_back(ScUnitProp::ref(tuid));
                    }
                    break;
                }
            }
            out[static_cast<size_t>(uid)] = std::move(spec);
            return uid;
        };

        auto emit_str = [&](uint32_t sid) -> int32_t {
            if (sid == kInvalidNode || sid >= schans.size()) return -1;
            const uint64_t key = make_key(2, sid);
            if (auto it = id_lookup.find(key); it != id_lookup.end()) return it->second;
            const int32_t uid = static_cast<int32_t>(out.size());
            id_lookup.emplace(key, uid);
            ScUnitSpec spec;
            spec.type = "channel.string.key";
            for (const auto& k : schans[sid].keys) {
                spec.properties.push_back(ScUnitProp::string(std::to_string(k.timing) + "," + k.value));
            }
            out.push_back(std::move(spec));
            return uid;
        };

        auto emit_txt = [&](auto& self, uint32_t tid) -> int32_t {
            if (tid == kInvalidNode || tid >= tchans.size()) return -1;
            const uint64_t key = make_key(3, tid);
            if (auto it = id_lookup.find(key); it != id_lookup.end()) return it->second;
            const int32_t uid = static_cast<int32_t>(out.size());
            id_lookup.emplace(key, uid);
            out.push_back({});

            const IrTxtChan& tc = tchans[tid];
            ScUnitSpec spec;
            switch (tc.kind) {
                case IrTxtChan::Kind::Const:
                    spec.type = "channel.text.constant";
                    spec.properties.push_back(ScUnitProp::string(tc.const_text));
                    break;
                case IrTxtChan::Kind::Key:
                    spec.type = "channel.text.key";
                    for (const auto& k : tc.keys) {
                        spec.properties.push_back(ScUnitProp::string(
                            std::to_string(k.timing) + "," + k.value + "," +
                            std::to_string(k.transition_from) + "," + k.easing_str));
                    }
                    break;
                case IrTxtChan::Kind::Concat:
                    spec.type = "channel.text.concat";
                    for (uint32_t cid : tc.components) {
                        spec.properties.push_back(ScUnitProp::ref(self(self, cid)));
                    }
                    break;
                case IrTxtChan::Kind::FromValue:
                    spec.type = "channel.text.value";
                    spec.properties.push_back(ScUnitProp::ref(emit_val(emit_val, tc.source_val)));
                    spec.properties.push_back(ScUnitProp::integer(tc.max_len));
                    spec.properties.push_back(ScUnitProp::integer(tc.precision));
                    break;
            }
            out[static_cast<size_t>(uid)] = std::move(spec);
            return uid;
        };

        auto emit_ctrl = [&](auto& self, uint32_t cid) -> int32_t {
            if (cid == kInvalidNode || cid >= ctrls.size()) return -1;
            const uint64_t key = make_key(5, cid);
            if (auto it = id_lookup.find(key); it != id_lookup.end()) return it->second;
            const int32_t uid = static_cast<int32_t>(out.size());
            id_lookup.emplace(key, uid);
            out.push_back({});

            const IrController& c = ctrls[cid];
            ScUnitSpec spec;
            spec.type = c.serialized_type;
            if (c.post) {
                spec.properties.push_back(ScUnitProp::boolean(c.post_enabled));
                for (size_t i = 0; i < c.post->overrides.size() && !c.post->overrides[i].empty(); ++i)
                    spec.properties.push_back(ScUnitProp::boolean((c.post_overrides & (1u << i)) != 0));
                for (auto channel : c.post_channels)
                    spec.properties.push_back(ScUnitProp::ref(emit_val(emit_val, channel)));
                if (c.post->option == "eyeadaptation") spec.properties.push_back(ScUnitProp::number(c.post_option));
                else if (!c.post->option.empty() && c.post->option != "colored")
                    spec.properties.push_back(ScUnitProp::boolean(c.post_option != 0));
                out[static_cast<size_t>(uid)] = std::move(spec);
                return uid;
            }
            spec.properties.push_back(c.custom_parent == kInvalidNode
                                          ? ScUnitProp::null_prop()
                                          : ScUnitProp::ref(self(self, c.custom_parent)));
            spec.properties.push_back(ScUnitProp::ref(emit_val(emit_val, c.active)));

            auto push_v = [&](uint32_t vid) {
                spec.properties.push_back(ScUnitProp::ref(emit_val(emit_val, vid)));
            };

            if (c.mod_bits & kCM_Position) {
                spec.properties.push_back(ScUnitProp::boolean(c.en_pos));
                push_v(c.tx); push_v(c.ty); push_v(c.tz);
                push_v(c.rx); push_v(c.ry); push_v(c.rz);
                push_v(c.sx); push_v(c.sy); push_v(c.sz);
            }
            if (c.mod_bits & kCM_Color) {
                spec.properties.push_back(ScUnitProp::boolean(c.en_color));
                push_v(c.cr); push_v(c.cg); push_v(c.cb); push_v(c.ca);
                push_v(c.ch); push_v(c.cs); push_v(c.cv);
            }
            if (c.mod_bits & kCM_Layer) {
                spec.properties.push_back(ScUnitProp::boolean(c.en_layer));
                spec.properties.push_back(ScUnitProp::ref(emit_str(c.layer_str)));
                push_v(c.sort); push_v(c.alpha);
            }
            if (c.mod_bits & kCM_Text) {
                spec.properties.push_back(ScUnitProp::boolean(c.en_text));
                push_v(c.font_size); push_v(c.line_spacing);
                spec.properties.push_back(ScUnitProp::ref(emit_txt(emit_txt, c.text_chan)));
                spec.properties.push_back(c.has_custom_font ? ScUnitProp::string(c.custom_font)
                                                            : ScUnitProp::null_prop());
            }
            if (c.mod_bits & kCM_NoteGroup) {
                spec.properties.push_back(ScUnitProp::boolean(c.en_ng));
                push_v(c.angle_x); push_v(c.angle_y);
                push_v(c.rot_ind_x); push_v(c.rot_ind_y); push_v(c.rot_ind_z);
                push_v(c.scale_ind_x); push_v(c.scale_ind_y); push_v(c.scale_ind_z);
                push_v(c.judge_size_x); push_v(c.judge_size_y);
                push_v(c.judge_off_x); push_v(c.judge_off_y); push_v(c.judge_off_z);
                spec.properties.push_back(ScUnitProp::boolean(c.en_droprate));
                push_v(c.drop_rate);
            }
            if (c.mod_bits & kCM_Camera) {
                spec.properties.push_back(ScUnitProp::boolean(c.en_camera));
                push_v(c.fov); push_v(c.tilt_factor);
            }
            if (c.mod_bits & kCM_Rect) {
                spec.properties.push_back(ScUnitProp::boolean(c.en_rect));
                push_v(c.rect_w); push_v(c.rect_h);
                push_v(c.anchor_min_x); push_v(c.anchor_min_y);
                push_v(c.anchor_max_x); push_v(c.anchor_max_y);
                push_v(c.pivot_x); push_v(c.pivot_y);
            }
            if (c.mod_bits & kCM_Texture) {
                spec.properties.push_back(ScUnitProp::boolean(c.en_tex));
                push_v(c.tex_off_x); push_v(c.tex_off_y);
                push_v(c.tex_scale_x); push_v(c.tex_scale_y);
            }
            if (c.mod_bits & kCM_Track) {
                spec.properties.push_back(ScUnitProp::boolean(c.en_track));
                push_v(c.edge_l); push_v(c.edge_r);
                push_v(c.lane1); push_v(c.lane2); push_v(c.lane3); push_v(c.lane4);
                spec.properties.push_back(c.has_custom_skin ? ScUnitProp::string(c.custom_skin)
                                                            : ScUnitProp::null_prop());
            }
            out[static_cast<size_t>(uid)] = std::move(spec);
            return uid;
        };

        for (uint32_t cid : referenced_ctrls) {
            (void)emit_ctrl(emit_ctrl, cid);
        }
        if (context_referenced) {
            ScUnitSpec cspec;
            cspec.type = "context";
            cspec.properties.push_back(ScUnitProp::ref(emit_val(emit_val, ctx_lane_from)));
            cspec.properties.push_back(ScUnitProp::ref(emit_val(emit_val, ctx_lane_to)));
            out.push_back(std::move(cspec));
        }
        return out;
    }
};

CompilerEnv* get_env(lua_State* L) {
    lua_rawgetp(L, LUA_REGISTRYINDEX, &kEnvRegKey);
    auto* env = static_cast<CompilerEnv*>(lua_touserdata(L, -1));
    lua_pop(L, 1);
    return env;
}

void instruction_hook(lua_State* L, lua_Debug* /*ar*/) {
    auto* env = get_env(L);
    if (!env) return;
    env->instructions += kHookStep;
    if (env->instructions > env->instruction_limit) {
        luaL_error(L, "Scenecontrol Lua instruction limit exceeded (%I)",
                   static_cast<lua_Integer>(env->instruction_limit));
    }
}

void push_handle(lua_State* L, uint32_t id, const char* mt) {
    auto* ud = static_cast<HandleUd*>(lua_newuserdatauv(L, sizeof(HandleUd), 0));
    ud->id = id;
    luaL_setmetatable(L, mt);
}

int push_bound_method(lua_State* L, lua_CFunction fn) {
    lua_pushvalue(L, 1);
    lua_pushcclosure(L, fn, 1);
    return 1;
}

template <typename T>
T* resolve_bound_self(lua_State* L, const char* mt, int min_args, int* out_base) {
    if (auto* up = static_cast<T*>(luaL_testudata(L, lua_upvalueindex(1), mt))) {
        if (lua_gettop(L) >= min_args + 1 && lua_rawequal(L, 1, lua_upvalueindex(1))) {
            *out_base = 2;
        } else {
            *out_base = 1;
        }
        return up;
    }
    *out_base = 2;
    return static_cast<T*>(luaL_checkudata(L, 1, mt));
}

void push_bound_self_for_return(lua_State* L, int base) {
    if (base == 1 && !lua_isnoneornil(L, lua_upvalueindex(1))) {
        lua_pushvalue(L, lua_upvalueindex(1));
    } else {
        lua_pushvalue(L, 1);
    }
}

uint32_t coerce_val_chan(lua_State* L, int idx, CompilerEnv* env) {
    if (auto* ud = static_cast<HandleUd*>(luaL_testudata(L, idx, kMtValChan))) {
        return ud->id;
    }
    if (lua_type(L, idx) == LUA_TNUMBER) {
        return env->make_const(static_cast<float>(lua_tonumber(L, idx)));
    }
    luaL_error(L, "Expected ValueChannel or number at argument %d", idx);
    return kInvalidNode;
}

uint32_t coerce_str_chan(lua_State* L, int idx, CompilerEnv* env) {
    if (auto* ud = static_cast<HandleUd*>(luaL_testudata(L, idx, kMtStrChan))) {
        return ud->id;
    }
    if (lua_type(L, idx) == LUA_TSTRING) {
        size_t len = 0;
        const char* s = lua_tolstring(L, idx, &len);
        return env->make_str_const(std::string(s, len));
    }
    luaL_error(L, "Expected StringChannel or string at argument %d", idx);
    return kInvalidNode;
}

uint32_t coerce_txt_chan(lua_State* L, int idx, CompilerEnv* env) {
    if (auto* ud = static_cast<HandleUd*>(luaL_testudata(L, idx, kMtTxtChan))) {
        return ud->id;
    }
    if (lua_type(L, idx) == LUA_TSTRING) {
        size_t len = 0;
        const char* s = lua_tolstring(L, idx, &len);
        return env->make_txt_const(std::string(s, len));
    }
    luaL_error(L, "Expected TextChannel or string at argument %d", idx);
    return kInvalidNode;
}

// -----------------------------------------------------------------------------
// Hardened setmetatable (forbids __gc) & confined require()
// -----------------------------------------------------------------------------
int lua_safe_setmetatable(lua_State* L) {
    luaL_checktype(L, 1, LUA_TTABLE);
    if (lua_type(L, 2) == LUA_TTABLE) {
        lua_pushliteral(L, "__gc");
        lua_rawget(L, 2);
        const bool has_gc = !lua_isnil(L, -1);
        lua_pop(L, 1);
        if (has_gc) {
            return luaL_error(L, "__gc metamethod is forbidden in Scenecontrol sandbox");
        }
    } else if (!lua_isnil(L, 2)) {
        return luaL_typeerror(L, 2, "nil or table");
    }
    if (luaL_getmetafield(L, 1, "__metatable") != LUA_TNIL) {
        return luaL_error(L, "cannot change a protected metatable");
    }
    lua_settop(L, 2);
    lua_setmetatable(L, 1);
    return 1;
}

bool sanitize_module_relpath(std::string_view modname, std::string* out_rel) {
    if (modname.empty() || modname.size() > 256u) return false;
    for (unsigned char c : modname) {
        if (c < 0x20u || c == '\\' || c == ':') return false;
    }
    if (modname.front() == '/' || modname.front() == '.') return false;

    std::string raw(modname);
    // Support both Lua dotted notation ("foo.bar") and relative ".lua" path ("foo/bar.lua").
    bool had_lua_ext = false;
    if (raw.size() > 4 && raw.compare(raw.size() - 4, 4, ".lua") == 0) {
        had_lua_ext = true;
        raw.resize(raw.size() - 4);
    }
    if (!had_lua_ext && raw.find('/') == std::string::npos) {
        std::replace(raw.begin(), raw.end(), '.', '/');
    }

    // Validate every path segment strictly (forbids empty, ".", "..").
    std::string clean;
    size_t pos = 0;
    while (pos <= raw.size()) {
        const size_t slash = raw.find('/', pos);
        const std::string_view seg = (slash == std::string::npos)
                                         ? std::string_view(raw).substr(pos)
                                         : std::string_view(raw).substr(pos, slash - pos);
        if (seg.empty() || seg == "." || seg == ".." || seg.find("..") != std::string_view::npos) {
            return false;
        }
        if (!clean.empty()) clean.push_back('/');
        clean.append(seg);
        if (slash == std::string::npos) break;
        pos = slash + 1;
    }
    if (clean.empty()) return false;
    clean += ".lua";
    *out_rel = std::move(clean);
    return true;
}

bool read_confined_lua_file(const CompilerEnv& env, std::string_view rel_path,
                            std::string* out_src, std::string* out_err) {
    if (auto it = env.opts->virtual_modules.find(std::string(rel_path));
        it != env.opts->virtual_modules.end()) {
        if (it->second.size() > env.opts->max_module_bytes) {
            *out_err = "Scenecontrol module exceeds size limit";
            return false;
        }
        *out_src = it->second;
        return true;
    }
    if (!env.has_sc_dir) {
        *out_err = "Module not found: " + std::string(rel_path);
        return false;
    }

    std::error_code ec;
    fs::path cur = env.canonical_sc_dir;
    size_t pos = 0;
    while (pos < rel_path.size()) {
        const size_t slash = rel_path.find('/', pos);
        const std::string_view seg = (slash == std::string_view::npos)
                                         ? rel_path.substr(pos)
                                         : rel_path.substr(pos, slash - pos);
        cur /= path_from_utf8(seg);
        if (fs::is_symlink(cur, ec)) {
            *out_err = "Symlink forbidden in Scenecontrol require()";
            return false;
        }
        if (slash == std::string::npos) break;
        pos = slash + 1;
    }

    if (!fs::is_regular_file(cur, ec)) {
        *out_err = "Module not found: " + std::string(rel_path);
        return false;
    }
    const fs::path canon_file = fs::weakly_canonical(cur, ec);
    if (ec) {
        *out_err = "Failed to resolve module path";
        return false;
    }
    // Verify canonical file sits strictly beneath canonical Scenecontrol/ directory.
    auto root_it = env.canonical_sc_dir.begin();
    auto file_it = canon_file.begin();
    for (; root_it != env.canonical_sc_dir.end(); ++root_it, ++file_it) {
        if (file_it == canon_file.end() || *file_it != *root_it) {
            *out_err = "Path escape blocked in Scenecontrol require()";
            return false;
        }
    }

    const uintmax_t fsize = fs::file_size(canon_file, ec);
    if (ec || fsize > env.opts->max_module_bytes) {
        *out_err = "Scenecontrol module exceeds size limit";
        return false;
    }
    std::ifstream ifs(canon_file, std::ios::binary);
    if (!ifs) {
        *out_err = "Unable to open Scenecontrol module";
        return false;
    }
    out_src->assign(std::istreambuf_iterator<char>(ifs), std::istreambuf_iterator<char>());
    if (!out_src->empty() && static_cast<unsigned char>((*out_src)[0]) == 0x1Bu) {
        *out_err = "Binary Lua bytecode is forbidden in Scenecontrol require()";
        return false;
    }
    return true;
}

int lua_confined_require(lua_State* L) {
    auto* env = get_env(L);
    size_t len = 0;
    const char* raw = luaL_checklstring(L, 1, &len);
    std::string rel;
    if (!sanitize_module_relpath(std::string_view(raw, len), &rel)) {
        return luaL_error(L, "Unsafe module path rejected by Scenecontrol require(): %s", raw);
    }

    if (auto it = env->required_cache_refs.find(rel); it != env->required_cache_refs.end()) {
        lua_rawgeti(L, LUA_REGISTRYINDEX, it->second);
        return 1;
    }
    if (env->require_in_progress.count(rel)) {
        return luaL_error(L, "Circular require() detected: %s", rel.c_str());
    }

    std::string src;
    std::string err;
    if (!read_confined_lua_file(*env, rel, &src, &err)) {
        env->cacheable = false;
        return luaL_error(L, "%s", err.c_str());
    }
    if (!src.empty() && static_cast<unsigned char>(src[0]) == 0x1Bu) {
        return luaL_error(L, "Binary Lua bytecode is forbidden");
    }

    if (env->opts->enable_cache && !env->opts->virtual_modules.contains(rel)) {
        env->disk_modules[rel] = module_digest(src);
    }
    env->require_in_progress.insert(rel);
    const std::string chunk_name = "@" + rel;
    // Strictly text mode ("t"): rejects binary bytecode.
    const int load_rc = luaL_loadbufferx(L, src.data(), src.size(), chunk_name.c_str(), "t");
    if (load_rc != LUA_OK) {
        env->require_in_progress.erase(rel);
        return lua_error(L);
    }
    lua_pushlstring(L, rel.data(), rel.size());
    const int call_rc = lua_pcall(L, 1, 1, 0);
    env->require_in_progress.erase(rel);
    if (call_rc != LUA_OK) {
        return lua_error(L);
    }
    if (lua_isnil(L, -1)) {
        lua_pop(L, 1);
        lua_pushboolean(L, 1);
    }
    lua_pushvalue(L, -1);
    const int ref = luaL_ref(L, LUA_REGISTRYINDEX);
    env->required_cache_refs.emplace(rel, ref);
    return 1;
}

// -----------------------------------------------------------------------------
// Global utility functions (xy, xyz, rgba, hsva, toNumber, toBool, log, notify*, addScenecontrol)
// -----------------------------------------------------------------------------
int lua_make_xy(lua_State* L) {
    auto* ud = static_cast<LuaXY*>(lua_newuserdatauv(L, sizeof(LuaXY), 0));
    ud->x = static_cast<float>(luaL_optnumber(L, 1, 0.0));
    ud->y = static_cast<float>(luaL_optnumber(L, 2, 0.0));
    luaL_setmetatable(L, kMtXY);
    return 1;
}

int lua_make_xyz(lua_State* L) {
    auto* ud = static_cast<LuaXYZ*>(lua_newuserdatauv(L, sizeof(LuaXYZ), 0));
    ud->x = static_cast<float>(luaL_optnumber(L, 1, 0.0));
    ud->y = static_cast<float>(luaL_optnumber(L, 2, 0.0));
    ud->z = static_cast<float>(luaL_optnumber(L, 3, 0.0));
    luaL_setmetatable(L, kMtXYZ);
    return 1;
}

int lua_make_rgba(lua_State* L) {
    auto* ud = static_cast<LuaRGBA*>(lua_newuserdatauv(L, sizeof(LuaRGBA), 0));
    ud->r = static_cast<float>(luaL_optnumber(L, 1, 0.0));
    ud->g = static_cast<float>(luaL_optnumber(L, 2, 0.0));
    ud->b = static_cast<float>(luaL_optnumber(L, 3, 0.0));
    ud->a = static_cast<float>(luaL_optnumber(L, 4, 255.0));
    luaL_setmetatable(L, kMtRGBA);
    return 1;
}

int lua_make_hsva(lua_State* L) {
    auto* ud = static_cast<LuaHSVA*>(lua_newuserdatauv(L, sizeof(LuaHSVA), 0));
    ud->h = static_cast<float>(luaL_optnumber(L, 1, 0.0));
    ud->s = static_cast<float>(luaL_optnumber(L, 2, 0.0));
    ud->v = static_cast<float>(luaL_optnumber(L, 3, 0.0));
    ud->a = static_cast<float>(luaL_optnumber(L, 4, 1.0));
    luaL_setmetatable(L, kMtHSVA);
    return 1;
}

int lua_to_number(lua_State* L) {
    if (lua_type(L, 1) == LUA_TNUMBER) {
        lua_pushnumber(L, lua_tonumber(L, 1));
        return 1;
    }
    if (lua_type(L, 1) == LUA_TSTRING) {
        const char* s = lua_tostring(L, 1);
        char* endp = nullptr;
        const double v = std::strtod(s, &endp);
        if (endp && endp != s && std::isfinite(v)) {
            lua_pushnumber(L, v);
            return 1;
        }
    }
    lua_pushnumber(L, 0.0);
    return 1;
}

int lua_to_bool(lua_State* L) {
    if (lua_type(L, 1) == LUA_TBOOLEAN) {
        lua_pushboolean(L, lua_toboolean(L, 1));
        return 1;
    }
    if (lua_type(L, 1) == LUA_TSTRING) {
        const std::string low = to_lower_ascii(lua_tostring(L, 1));
        lua_pushboolean(L, low == "true" ? 1 : 0);
        return 1;
    }
    lua_pushboolean(L, 0);
    return 1;
}

int lua_log_impl(lua_State* L, ScLuaLogEntry::Level level) {
    auto* env = get_env(L);
    if (env && env->logs.size() < 256u) {
        size_t len = 0;
        const char* s = luaL_tolstring(L, 1, &len);
        env->logs.push_back(ScLuaLogEntry{level, s ? std::string(s, len) : std::string()});
        lua_pop(L, 1);
    }
    return 0;
}

int lua_log_info(lua_State* L) { return lua_log_impl(L, ScLuaLogEntry::Level::Info); }
int lua_log_warn(lua_State* L) { return lua_log_impl(L, ScLuaLogEntry::Level::Warn); }
int lua_log_error(lua_State* L) { return lua_log_impl(L, ScLuaLogEntry::Level::Error); }

int lua_add_scenecontrol(lua_State* L) {
    auto* env = get_env(L);
    const char* name = luaL_checkstring(L, 1);
    int arg_count = 0;
    if (lua_istable(L, 2)) {
        const lua_Integer count = luaL_len(L, 2);
        if (count < 0 || count > kMaxCommandArgs) return luaL_error(L, "Invalid argument count");
        arg_count = static_cast<int>(count);
    } else if (lua_isnumber(L, 2)) {
        arg_count = std::max(0, round_i32(lua_tonumber(L, 2)));
    }
    if (arg_count > kMaxCommandArgs) return luaL_error(L, "Too many Scenecontrol arguments");
    luaL_checktype(L, 3, LUA_TFUNCTION);

    if (env->lua_commands.count(name)) {
        return luaL_error(L, "Cannot add two scenecontrols with the same name: %s", name);
    }
    lua_pushvalue(L, 3);
    const int fn_ref = luaL_ref(L, LUA_REGISTRYINDEX);
    env->lua_commands.emplace(name, RegisteredScCommand{fn_ref, arg_count});
    return 0;
}

// -----------------------------------------------------------------------------
// XY / XYZ / RGBA / HSVA / Convert metatables
// -----------------------------------------------------------------------------
int xy_mirror_x(lua_State* L) {
    int base = 2;
    auto* v = resolve_bound_self<LuaXY>(L, kMtXY, 0, &base);
    const float axis = static_cast<float>(luaL_optnumber(L, base, 0.5));
    auto* out = static_cast<LuaXY*>(lua_newuserdatauv(L, sizeof(LuaXY), 0));
    *out = LuaXY{axis + axis - v->x, v->y};
    luaL_setmetatable(L, kMtXY);
    return 1;
}

int xy_mirror_y(lua_State* L) {
    int base = 2;
    auto* v = resolve_bound_self<LuaXY>(L, kMtXY, 0, &base);
    const float axis = static_cast<float>(luaL_optnumber(L, base, 0.5));
    auto* out = static_cast<LuaXY*>(lua_newuserdatauv(L, sizeof(LuaXY), 0));
    *out = LuaXY{v->x, axis + axis - v->y};
    luaL_setmetatable(L, kMtXY);
    return 1;
}

int xy_index(lua_State* L) {
    auto* v = static_cast<LuaXY*>(luaL_checkudata(L, 1, kMtXY));
    const std::string k = to_lower_ascii(luaL_checkstring(L, 2));
    if (k == "x") { lua_pushnumber(L, v->x); return 1; }
    if (k == "y") { lua_pushnumber(L, v->y); return 1; }
    if (k == "mirrorx") return push_bound_method(L, xy_mirror_x);
    if (k == "mirrory") return push_bound_method(L, xy_mirror_y);
    return 0;
}

int xy_newindex(lua_State* L) {
    auto* v = static_cast<LuaXY*>(luaL_checkudata(L, 1, kMtXY));
    const std::string k = to_lower_ascii(luaL_checkstring(L, 2));
    const float val = static_cast<float>(luaL_checknumber(L, 3));
    if (k == "x") v->x = val;
    else if (k == "y") v->y = val;
    return 0;
}

int xy_add(lua_State* L) {
    auto* a = static_cast<LuaXY*>(luaL_checkudata(L, 1, kMtXY));
    auto* b = static_cast<LuaXY*>(luaL_checkudata(L, 2, kMtXY));
    auto* out = static_cast<LuaXY*>(lua_newuserdatauv(L, sizeof(LuaXY), 0));
    *out = LuaXY{a->x + b->x, a->y + b->y};
    luaL_setmetatable(L, kMtXY);
    return 1;
}

int xy_sub(lua_State* L) {
    auto* a = static_cast<LuaXY*>(luaL_checkudata(L, 1, kMtXY));
    auto* b = static_cast<LuaXY*>(luaL_checkudata(L, 2, kMtXY));
    auto* out = static_cast<LuaXY*>(lua_newuserdatauv(L, sizeof(LuaXY), 0));
    *out = LuaXY{a->x - b->x, a->y - b->y};
    luaL_setmetatable(L, kMtXY);
    return 1;
}

int xy_unm(lua_State* L) {
    auto* a = static_cast<LuaXY*>(luaL_checkudata(L, 1, kMtXY));
    auto* out = static_cast<LuaXY*>(lua_newuserdatauv(L, sizeof(LuaXY), 0));
    *out = LuaXY{-a->x, -a->y};
    luaL_setmetatable(L, kMtXY);
    return 1;
}

int xy_mul(lua_State* L) {
    auto* a = static_cast<LuaXY*>(luaL_testudata(L, 1, kMtXY));
    float s = 1.0f;
    if (a) { s = static_cast<float>(luaL_checknumber(L, 2)); }
    else { s = static_cast<float>(luaL_checknumber(L, 1)); a = static_cast<LuaXY*>(luaL_checkudata(L, 2, kMtXY)); }
    auto* out = static_cast<LuaXY*>(lua_newuserdatauv(L, sizeof(LuaXY), 0));
    *out = LuaXY{a->x * s, a->y * s};
    luaL_setmetatable(L, kMtXY);
    return 1;
}

int xy_div(lua_State* L) {
    auto* a = static_cast<LuaXY*>(luaL_checkudata(L, 1, kMtXY));
    const float s = static_cast<float>(luaL_checknumber(L, 2));
    auto* out = static_cast<LuaXY*>(lua_newuserdatauv(L, sizeof(LuaXY), 0));
    *out = LuaXY{a->x / s, a->y / s};
    luaL_setmetatable(L, kMtXY);
    return 1;
}

int xyz_index(lua_State* L) {
    auto* v = static_cast<LuaXYZ*>(luaL_checkudata(L, 1, kMtXYZ));
    const std::string k = to_lower_ascii(luaL_checkstring(L, 2));
    if (k == "x") { lua_pushnumber(L, v->x); return 1; }
    if (k == "y") { lua_pushnumber(L, v->y); return 1; }
    if (k == "z") { lua_pushnumber(L, v->z); return 1; }
    return 0;
}

int xyz_newindex(lua_State* L) {
    auto* v = static_cast<LuaXYZ*>(luaL_checkudata(L, 1, kMtXYZ));
    const std::string k = to_lower_ascii(luaL_checkstring(L, 2));
    const float val = static_cast<float>(luaL_checknumber(L, 3));
    if (k == "x") v->x = val;
    else if (k == "y") v->y = val;
    else if (k == "z") v->z = val;
    return 0;
}

int xyz_add(lua_State* L) {
    auto* a = static_cast<LuaXYZ*>(luaL_checkudata(L, 1, kMtXYZ));
    auto* b = static_cast<LuaXYZ*>(luaL_checkudata(L, 2, kMtXYZ));
    auto* out = static_cast<LuaXYZ*>(lua_newuserdatauv(L, sizeof(LuaXYZ), 0));
    *out = LuaXYZ{a->x + b->x, a->y + b->y, a->z + b->z};
    luaL_setmetatable(L, kMtXYZ);
    return 1;
}

int xyz_sub(lua_State* L) {
    auto* a = static_cast<LuaXYZ*>(luaL_checkudata(L, 1, kMtXYZ));
    auto* b = static_cast<LuaXYZ*>(luaL_checkudata(L, 2, kMtXYZ));
    auto* out = static_cast<LuaXYZ*>(lua_newuserdatauv(L, sizeof(LuaXYZ), 0));
    *out = LuaXYZ{a->x - b->x, a->y - b->y, a->z - b->z};
    luaL_setmetatable(L, kMtXYZ);
    return 1;
}

int xyz_unm(lua_State* L) {
    auto* a = static_cast<LuaXYZ*>(luaL_checkudata(L, 1, kMtXYZ));
    auto* out = static_cast<LuaXYZ*>(lua_newuserdatauv(L, sizeof(LuaXYZ), 0));
    *out = LuaXYZ{-a->x, -a->y, -a->z};
    luaL_setmetatable(L, kMtXYZ);
    return 1;
}

int xyz_mul(lua_State* L) {
    auto* a = static_cast<LuaXYZ*>(luaL_testudata(L, 1, kMtXYZ));
    float s = 1.0f;
    if (a) { s = static_cast<float>(luaL_checknumber(L, 2)); }
    else { s = static_cast<float>(luaL_checknumber(L, 1)); a = static_cast<LuaXYZ*>(luaL_checkudata(L, 2, kMtXYZ)); }
    auto* out = static_cast<LuaXYZ*>(lua_newuserdatauv(L, sizeof(LuaXYZ), 0));
    *out = LuaXYZ{a->x * s, a->y * s, a->z * s};
    luaL_setmetatable(L, kMtXYZ);
    return 1;
}

int rgba_index(lua_State* L) {
    auto* c = static_cast<LuaRGBA*>(luaL_checkudata(L, 1, kMtRGBA));
    const std::string k = to_lower_ascii(luaL_checkstring(L, 2));
    if (k == "r") { lua_pushnumber(L, c->r); return 1; }
    if (k == "g") { lua_pushnumber(L, c->g); return 1; }
    if (k == "b") { lua_pushnumber(L, c->b); return 1; }
    if (k == "a") { lua_pushnumber(L, c->a); return 1; }
    return 0;
}

int hsva_index(lua_State* L) {
    auto* c = static_cast<LuaHSVA*>(luaL_checkudata(L, 1, kMtHSVA));
    const std::string k = to_lower_ascii(luaL_checkstring(L, 2));
    if (k == "h") { lua_pushnumber(L, c->h); return 1; }
    if (k == "s") { lua_pushnumber(L, c->s); return 1; }
    if (k == "v") { lua_pushnumber(L, c->v); return 1; }
    if (k == "a") { lua_pushnumber(L, c->a); return 1; }
    return 0;
}

int conv_rgba_to_hsva(lua_State* L) {
    int base = luaL_testudata(L, 1, kMtConvert) ? 2 : 1;
    LuaHSVA res;
    if (auto* c = static_cast<LuaRGBA*>(luaL_testudata(L, base, kMtRGBA))) {
        res = rgba_to_hsva(c->r, c->g, c->b, c->a);
    } else {
        res = rgba_to_hsva(static_cast<float>(luaL_checknumber(L, base)),
                           static_cast<float>(luaL_checknumber(L, base + 1)),
                           static_cast<float>(luaL_checknumber(L, base + 2)),
                           static_cast<float>(luaL_optnumber(L, base + 3, 255.0)));
    }
    auto* out = static_cast<LuaHSVA*>(lua_newuserdatauv(L, sizeof(LuaHSVA), 0));
    *out = res;
    luaL_setmetatable(L, kMtHSVA);
    return 1;
}

int conv_hsva_to_rgba(lua_State* L) {
    int base = luaL_testudata(L, 1, kMtConvert) ? 2 : 1;
    LuaRGBA res;
    if (auto* c = static_cast<LuaHSVA*>(luaL_testudata(L, base, kMtHSVA))) {
        res = hsva_to_rgba(c->h, c->s, c->v, c->a);
    } else {
        res = hsva_to_rgba(static_cast<float>(luaL_checknumber(L, base)),
                           static_cast<float>(luaL_checknumber(L, base + 1)),
                           static_cast<float>(luaL_checknumber(L, base + 2)),
                           static_cast<float>(luaL_optnumber(L, base + 3, 1.0)));
    }
    auto* out = static_cast<LuaRGBA*>(lua_newuserdatauv(L, sizeof(LuaRGBA), 0));
    *out = res;
    luaL_setmetatable(L, kMtRGBA);
    return 1;
}

int conv_hex_to_rgba(lua_State* L) {
    int base = luaL_testudata(L, 1, kMtConvert) ? 2 : 1;
    auto* out = static_cast<LuaRGBA*>(lua_newuserdatauv(L, sizeof(LuaRGBA), 0));
    *out = hex_to_rgba(luaL_checkstring(L, base));
    luaL_setmetatable(L, kMtRGBA);
    return 1;
}

int conv_hex_to_hsva(lua_State* L) {
    int base = luaL_testudata(L, 1, kMtConvert) ? 2 : 1;
    const LuaRGBA c = hex_to_rgba(luaL_checkstring(L, base));
    auto* out = static_cast<LuaHSVA*>(lua_newuserdatauv(L, sizeof(LuaHSVA), 0));
    *out = rgba_to_hsva(c.r, c.g, c.b, c.a);
    luaL_setmetatable(L, kMtHSVA);
    return 1;
}

int conv_index(lua_State* L) {
    const std::string k = to_lower_ascii(luaL_checkstring(L, 2));
    if (k == "rgbatohsva") { lua_pushcfunction(L, conv_rgba_to_hsva); return 1; }
    if (k == "hsvatorgba") { lua_pushcfunction(L, conv_hsva_to_rgba); return 1; }
    if (k == "hextorgba") { lua_pushcfunction(L, conv_hex_to_rgba); return 1; }
    if (k == "hextohsva") { lua_pushcfunction(L, conv_hex_to_hsva); return 1; }
    return 0;
}

// -----------------------------------------------------------------------------
// ValueChannel metatable & operators
// -----------------------------------------------------------------------------
int vchan_add_key(lua_State* L) {
    auto* env = get_env(L);
    int base = 2;
    auto* ud = resolve_bound_self<HandleUd>(L, kMtValChan, 2, &base);
    if (ud->id >= env->vchans.size() || env->vchans[ud->id].kind != IrValChan::Kind::Key) {
        return luaL_error(L, "addKey can only be called on a KeyChannel");
    }
    const int32_t timing = round_i32(luaL_checknumber(L, base));
    const float value = static_cast<float>(luaL_checknumber(L, base + 1));
    const char* easing = luaL_optstring(L, base + 2, nullptr);
    env->key_channel_add(ud->id, timing, value, easing ? std::string_view(easing) : std::string_view{});
    push_bound_self_for_return(L, base);
    return 1;
}

int vchan_set_default_easing(lua_State* L) {
    auto* env = get_env(L);
    int base = 2;
    auto* ud = resolve_bound_self<HandleUd>(L, kMtValChan, 1, &base);
    if (ud->id < env->vchans.size()) {
        env->vchans[ud->id].default_easing_str = luaL_checkstring(L, base);
    }
    push_bound_self_for_return(L, base);
    return 1;
}

int vchan_remove_key(lua_State* L) {
    auto* env = get_env(L);
    int base = 2;
    auto* ud = resolve_bound_self<HandleUd>(L, kMtValChan, 1, &base);
    const int32_t timing = round_i32(luaL_checknumber(L, base));
    if (ud->id < env->vchans.size() && env->vchans[ud->id].kind == IrValChan::Kind::Key) {
        auto& keys = env->vchans[ud->id].keys;
        for (auto it = keys.begin(); it != keys.end(); ++it) {
            if (it->timing == timing) {
                keys.erase(it);
                break;
            }
        }
    }
    push_bound_self_for_return(L, base);
    return 1;
}

int vchan_value_at(lua_State* L) {
    auto* env = get_env(L);
    int base = 2;
    auto* ud = resolve_bound_self<HandleUd>(L, kMtValChan, 1, &base);
    const int32_t timing = round_i32(luaL_checknumber(L, base));
    lua_pushnumber(L, env->eval_val_compile_time(ud->id, timing));
    return 1;
}

int vchan_find(lua_State* L) {
    auto* env = get_env(L);
    int base = 2;
    auto* ud = resolve_bound_self<HandleUd>(L, kMtValChan, 1, &base);
    const char* target = luaL_checkstring(L, base);
    const uint32_t found = env->find_val_by_name(ud->id, target);
    if (found == kInvalidNode) {
        lua_pushnil(L);
        return 1;
    }
    push_handle(L, found, kMtValChan);
    return 1;
}

int vchan_set_base_value(lua_State* L) {
    auto* env = get_env(L);
    int base = 2;
    auto* ud = resolve_bound_self<HandleUd>(L, kMtValChan, 1, &base);
    const uint32_t base_v = coerce_val_chan(L, base, env);
    if (ud->id < env->vchans.size()) {
        env->vchans[ud->id].base_value = base_v;
    }
    push_bound_self_for_return(L, base);
    return 1;
}

int vchan_index(lua_State* L) {
    auto* env = get_env(L);
    auto* ud = static_cast<HandleUd*>(luaL_checkudata(L, 1, kMtValChan));
    const std::string k = to_lower_ascii(luaL_checkstring(L, 2));
    if (k == "addkey") return push_bound_method(L, vchan_add_key);
    if (k == "setdefaulteasing") return push_bound_method(L, vchan_set_default_easing);
    if (k == "removekeyattiming") return push_bound_method(L, vchan_remove_key);
    if (k == "valueat") return push_bound_method(L, vchan_value_at);
    if (k == "find") return push_bound_method(L, vchan_find);
    if (k == "setbasevalue") return push_bound_method(L, vchan_set_base_value);
    if (k == "name" && ud->id < env->vchans.size()) {
        if (!env->vchans[ud->id].has_name) {
            lua_pushnil(L);
        } else {
            lua_pushlstring(L, env->vchans[ud->id].name.data(), env->vchans[ud->id].name.size());
        }
        return 1;
    }
    if (k == "keycount" && ud->id < env->vchans.size()) {
        lua_pushinteger(L, static_cast<lua_Integer>(env->vchans[ud->id].keys.size()));
        return 1;
    }
    return 0;
}

int vchan_newindex(lua_State* L) {
    auto* env = get_env(L);
    auto* ud = static_cast<HandleUd*>(luaL_checkudata(L, 1, kMtValChan));
    const std::string k = to_lower_ascii(luaL_checkstring(L, 2));
    if (k == "name" && ud->id < env->vchans.size()) {
        if (lua_isnil(L, 3)) {
            env->vchans[ud->id].name.clear();
            env->vchans[ud->id].has_name = false;
        } else {
            env->vchans[ud->id].name = luaL_checkstring(L, 3);
            env->vchans[ud->id].has_name = true;
        }
    }
    return 0;
}

// Exact ValueChannel.cs arithmetic operators
int vchan_add(lua_State* L) {
    auto* env = get_env(L);
    const uint32_t a = coerce_val_chan(L, 1, env);
    const uint32_t b = coerce_val_chan(L, 2, env);
    push_handle(L, env->make_val_op(IrValChan::Kind::Sum, a, b), kMtValChan);
    return 1;
}

int vchan_sub(lua_State* L) {
    auto* env = get_env(L);
    const bool a_num = (lua_type(L, 1) == LUA_TNUMBER);
    const bool b_num = (lua_type(L, 2) == LUA_TNUMBER);
    if (!a_num && b_num) {
        const uint32_t a = coerce_val_chan(L, 1, env);
        const uint32_t nb = env->make_const(-static_cast<float>(lua_tonumber(L, 2)));
        push_handle(L, env->make_val_op(IrValChan::Kind::Sum, a, nb), kMtValChan);
        return 1;
    }
    if (a_num && !b_num) {
        const uint32_t a = env->make_const(static_cast<float>(lua_tonumber(L, 1)));
        const uint32_t b = coerce_val_chan(L, 2, env);
        const uint32_t nb = env->make_val_op(IrValChan::Kind::Negate, b);
        push_handle(L, env->make_val_op(IrValChan::Kind::Sum, nb, a), kMtValChan);
        return 1;
    }
    const uint32_t a = coerce_val_chan(L, 1, env);
    const uint32_t b = coerce_val_chan(L, 2, env);
    const uint32_t nb = env->make_val_op(IrValChan::Kind::Negate, b);
    push_handle(L, env->make_val_op(IrValChan::Kind::Sum, a, nb), kMtValChan);
    return 1;
}

int vchan_mul(lua_State* L) {
    auto* env = get_env(L);
    const uint32_t a = coerce_val_chan(L, 1, env);
    const uint32_t b = coerce_val_chan(L, 2, env);
    push_handle(L, env->make_val_op(IrValChan::Kind::Product, a, b), kMtValChan);
    return 1;
}

int vchan_div(lua_State* L) {
    auto* env = get_env(L);
    const bool a_num = (lua_type(L, 1) == LUA_TNUMBER);
    const bool b_num = (lua_type(L, 2) == LUA_TNUMBER);
    if (!a_num && b_num) {
        const uint32_t a = coerce_val_chan(L, 1, env);
        const float denom = static_cast<float>(lua_tonumber(L, 2));
        const uint32_t inv = env->make_const(denom == 0.0f ? 0.0f : (1.0f / denom));
        push_handle(L, env->make_val_op(IrValChan::Kind::Product, a, inv), kMtValChan);
        return 1;
    }
    const uint32_t a = coerce_val_chan(L, 1, env);
    const uint32_t b = coerce_val_chan(L, 2, env);
    const uint32_t inv = env->make_val_op(IrValChan::Kind::Inverse, b);
    push_handle(L, env->make_val_op(IrValChan::Kind::Product, a, inv), kMtValChan);
    return 1;
}

int vchan_mod(lua_State* L) {
    auto* env = get_env(L);
    const uint32_t a = coerce_val_chan(L, 1, env);
    const uint32_t b = coerce_val_chan(L, 2, env);
    push_handle(L, env->make_val_op(IrValChan::Kind::Modulo, a, b), kMtValChan);
    return 1;
}

int vchan_unm(lua_State* L) {
    auto* env = get_env(L);
    const uint32_t a = coerce_val_chan(L, 1, env);
    push_handle(L, env->make_val_op(IrValChan::Kind::Negate, a), kMtValChan);
    return 1;
}

// -----------------------------------------------------------------------------
// Channel builder (Channel.*)
// -----------------------------------------------------------------------------
int cb_keyframe(lua_State* L) {
    auto* env = get_env(L);
    IrValChan ch;
    ch.kind = IrValChan::Kind::Key;
    env->vchans.push_back(std::move(ch));
    push_handle(L, static_cast<uint32_t>(env->vchans.size() - 1), kMtValChan);
    return 1;
}

int cb_constant(lua_State* L) {
    auto* env = get_env(L);
    const int base = luaL_testudata(L, 1, kMtChanBuilder) ? 2 : 1;
    push_handle(L, env->make_const(static_cast<float>(luaL_checknumber(L, base))), kMtValChan);
    return 1;
}

int cb_fft(lua_State* L) {
    auto* env = get_env(L);
    const int base = luaL_testudata(L, 1, kMtChanBuilder) ? 2 : 1;
    int32_t bmin = round_i32(luaL_checknumber(L, base));
    int32_t bmax = round_i32(luaL_checknumber(L, base + 1));
    if (bmin > bmax) std::swap(bmin, bmax);
    bmin = std::clamp(bmin, 0, 255);
    bmax = std::clamp(bmax, 0, 255);
    const float mn = static_cast<float>(luaL_checknumber(L, base + 2));
    const float mx = static_cast<float>(luaL_checknumber(L, base + 3));
    const float smooth = std::clamp(static_cast<float>(luaL_checknumber(L, base + 4)), 0.0f, 1.0f);
    const float raw_scalar = static_cast<float>(luaL_checknumber(L, base + 5));
    // Exact ArcCreate FFTChannel.cs constructor scaling: scalar * Pow(256, 0.58) * 4
    const float scaled = raw_scalar * std::pow(256.0f, 0.58f) * 4.0f;

    IrValChan ch;
    ch.kind = IrValChan::Kind::Fft;
    ch.int_param[0] = bmin;
    ch.int_param[1] = bmax;
    ch.float_param[0] = mn;
    ch.float_param[1] = mx;
    ch.float_param[2] = smooth;
    ch.float_param[3] = scaled;
    env->vchans.push_back(std::move(ch));
    push_handle(L, static_cast<uint32_t>(env->vchans.size() - 1), kMtValChan);
    return 1;
}

int cb_clamp(lua_State* L) {
    auto* env = get_env(L);
    const int base = luaL_testudata(L, 1, kMtChanBuilder) ? 2 : 1;
    const uint32_t a = coerce_val_chan(L, base, env);
    const uint32_t b = coerce_val_chan(L, base + 1, env);
    const uint32_t c = coerce_val_chan(L, base + 2, env);
    push_handle(L, env->make_val_op(IrValChan::Kind::Clamp, a, b, c), kMtValChan);
    return 1;
}

int cb_condition(lua_State* L) {
    auto* env = get_env(L);
    const int base = luaL_testudata(L, 1, kMtChanBuilder) ? 2 : 1;
    const uint32_t a = coerce_val_chan(L, base, env);
    const uint32_t b = coerce_val_chan(L, base + 1, env);
    const uint32_t c = coerce_val_chan(L, base + 2, env);
    const uint32_t d = coerce_val_chan(L, base + 3, env);
    const uint32_t e = coerce_val_chan(L, base + 4, env);
    push_handle(L, env->make_val_op(IrValChan::Kind::Condition, a, b, c, d, e), kMtValChan);
    return 1;
}

int cb_sin_cos(lua_State* L, IrValChan::Kind kind) {
    auto* env = get_env(L);
    const int base = luaL_testudata(L, 1, kMtChanBuilder) ? 2 : 1;
    // Lua arg order: (period, min, max, offset) -> Serialized order: (period, offset, min, max)
    const uint32_t period = coerce_val_chan(L, base, env);
    const uint32_t mn = coerce_val_chan(L, base + 1, env);
    const uint32_t mx = coerce_val_chan(L, base + 2, env);
    const uint32_t offset = coerce_val_chan(L, base + 3, env);
    push_handle(L, env->make_val_op(kind, period, offset, mn, mx), kMtValChan);
    return 1;
}

int cb_sine(lua_State* L) { return cb_sin_cos(L, IrValChan::Kind::Sine); }
int cb_cos(lua_State* L) { return cb_sin_cos(L, IrValChan::Kind::Cos); }

int cb_saw(lua_State* L) {
    auto* env = get_env(L);
    const int base = luaL_testudata(L, 1, kMtChanBuilder) ? 2 : 1;
    // Lua arg order: (easing, period, min, max, offset) -> Serialized: (period, offset, min, max, easing)
    const char* easing = luaL_checkstring(L, base);
    const uint32_t period = coerce_val_chan(L, base + 1, env);
    const uint32_t mn = coerce_val_chan(L, base + 2, env);
    const uint32_t mx = coerce_val_chan(L, base + 3, env);
    const uint32_t offset = coerce_val_chan(L, base + 4, env);
    const uint32_t id = env->make_val_op(IrValChan::Kind::Saw, period, offset, mn, mx);
    env->vchans[id].easing_str = easing;
    push_handle(L, id, kMtValChan);
    return 1;
}

int cb_noise(lua_State* L) {
    auto* env = get_env(L);
    const int base = luaL_testudata(L, 1, kMtChanBuilder) ? 2 : 1;
    // Lua arg order: (frequency, min, max, offset, octave) -> Serialized: (octave, frequency, min, max, offset)
    const uint32_t freq = coerce_val_chan(L, base, env);
    const uint32_t mn = coerce_val_chan(L, base + 1, env);
    const uint32_t mx = coerce_val_chan(L, base + 2, env);
    const uint32_t offset = coerce_val_chan(L, base + 3, env);
    const uint32_t octave = coerce_val_chan(L, base + 4, env);
    push_handle(L, env->make_val_op(IrValChan::Kind::Noise, octave, freq, mn, mx, offset), kMtValChan);
    return 1;
}

int cb_random(lua_State* L) {
    auto* env = get_env(L);
    const int base = luaL_testudata(L, 1, kMtChanBuilder) ? 2 : 1;
    const int32_t seed = round_i32(luaL_checknumber(L, base));
    const uint32_t mn = coerce_val_chan(L, base + 1, env);
    const uint32_t mx = coerce_val_chan(L, base + 2, env);
    const uint32_t id = env->make_val_op(IrValChan::Kind::Random, mn, mx);
    env->vchans[id].int_param[0] = seed;
    push_handle(L, id, kMtValChan);
    return 1;
}

int cb_exp(lua_State* L) {
    auto* env = get_env(L);
    const int base = luaL_testudata(L, 1, kMtChanBuilder) ? 2 : 1;
    const uint32_t a = coerce_val_chan(L, base, env);
    const uint32_t b = coerce_val_chan(L, base + 1, env);
    push_handle(L, env->make_val_op(IrValChan::Kind::Exp, a, b), kMtValChan);
    return 1;
}

int cb_max(lua_State* L) {
    auto* env = get_env(L);
    const int base = luaL_testudata(L, 1, kMtChanBuilder) ? 2 : 1;
    const uint32_t a = coerce_val_chan(L, base, env);
    const uint32_t b = coerce_val_chan(L, base + 1, env);
    push_handle(L, env->make_val_op(IrValChan::Kind::Max, a, b), kMtValChan);
    return 1;
}

int cb_min(lua_State* L) {
    auto* env = get_env(L);
    const int base = luaL_testudata(L, 1, kMtChanBuilder) ? 2 : 1;
    const uint32_t a = coerce_val_chan(L, base, env);
    const uint32_t b = coerce_val_chan(L, base + 1, env);
    push_handle(L, env->make_val_op(IrValChan::Kind::Min, a, b), kMtValChan);
    return 1;
}

int chan_builder_index(lua_State* L) {
    const std::string k = to_lower_ascii(luaL_checkstring(L, 2));
    if (k == "keyframe") { lua_pushcfunction(L, cb_keyframe); return 1; }
    if (k == "constant") { lua_pushcfunction(L, cb_constant); return 1; }
    if (k == "fft") { lua_pushcfunction(L, cb_fft); return 1; }
    if (k == "clamp") { lua_pushcfunction(L, cb_clamp); return 1; }
    if (k == "condition") { lua_pushcfunction(L, cb_condition); return 1; }
    if (k == "cos") { lua_pushcfunction(L, cb_cos); return 1; }
    if (k == "sine") { lua_pushcfunction(L, cb_sine); return 1; }
    if (k == "saw") { lua_pushcfunction(L, cb_saw); return 1; }
    if (k == "noise") { lua_pushcfunction(L, cb_noise); return 1; }
    if (k == "random") { lua_pushcfunction(L, cb_random); return 1; }
    if (k == "exp") { lua_pushcfunction(L, cb_exp); return 1; }
    if (k == "max") { lua_pushcfunction(L, cb_max); return 1; }
    if (k == "min") { lua_pushcfunction(L, cb_min); return 1; }
    return 0;
}

// -----------------------------------------------------------------------------
// StringChannel & TextChannel
// -----------------------------------------------------------------------------
int schan_add_key(lua_State* L) {
    auto* env = get_env(L);
    int base = 2;
    auto* ud = resolve_bound_self<HandleUd>(L, kMtStrChan, 2, &base);
    const int32_t timing = round_i32(luaL_checknumber(L, base));
    size_t len = 0;
    const char* s = luaL_checklstring(L, base + 1, &len);
    if (ud->id < env->schans.size()) {
        auto& keys = env->schans[ud->id].keys;
        int32_t ov = 0;
        for (const auto& k : keys) if (k.timing == timing && k.override_idx >= ov) ov = k.override_idx + 1;
        keys.push_back(IrStrKey{timing, std::string(s, len), ov});
        std::sort(keys.begin(), keys.end(), [](const IrStrKey& a, const IrStrKey& b) {
            return a.timing != b.timing ? a.timing < b.timing : a.override_idx < b.override_idx;
        });
    }
    push_bound_self_for_return(L, base);
    return 1;
}

int schan_value_at(lua_State* L) {
    auto* env = get_env(L);
    int base = 2;
    auto* ud = resolve_bound_self<HandleUd>(L, kMtStrChan, 1, &base);
    const int32_t timing = round_i32(luaL_checknumber(L, base));
    const std::string val = env->eval_str_compile_time(ud->id, timing);
    lua_pushlstring(L, val.data(), val.size());
    return 1;
}

int schan_index(lua_State* L) {
    auto* env = get_env(L);
    auto* ud = static_cast<HandleUd*>(luaL_checkudata(L, 1, kMtStrChan));
    const std::string k = to_lower_ascii(luaL_checkstring(L, 2));
    if (k == "addkey") return push_bound_method(L, schan_add_key);
    if (k == "valueat") return push_bound_method(L, schan_value_at);
    if (k == "keycount" && ud->id < env->schans.size()) {
        lua_pushinteger(L, static_cast<lua_Integer>(env->schans[ud->id].keys.size()));
        return 1;
    }
    return 0;
}

int sb_create(lua_State* L) {
    auto* env = get_env(L);
    env->schans.push_back(IrStrChan{});
    push_handle(L, static_cast<uint32_t>(env->schans.size() - 1), kMtStrChan);
    return 1;
}

int sb_constant(lua_State* L) {
    auto* env = get_env(L);
    const int base = luaL_testudata(L, 1, kMtStrBuilder) ? 2 : 1;
    size_t len = 0;
    const char* s = luaL_checklstring(L, base, &len);
    push_handle(L, env->make_str_const(std::string(s, len)), kMtStrChan);
    return 1;
}

int str_builder_index(lua_State* L) {
    const std::string k = to_lower_ascii(luaL_checkstring(L, 2));
    if (k == "create") { lua_pushcfunction(L, sb_create); return 1; }
    if (k == "constant") { lua_pushcfunction(L, sb_constant); return 1; }
    return 0;
}

int tchan_add_key(lua_State* L) {
    auto* env = get_env(L);
    int base = 2;
    auto* ud = resolve_bound_self<HandleUd>(L, kMtTxtChan, 1, &base);
    const int32_t timing = round_i32(luaL_checknumber(L, base));
    size_t len = 0;
    const char* s = luaL_optlstring(L, base + 1, "", &len);
    const char* easing = luaL_optstring(L, base + 2, nullptr);
    if (ud->id < env->tchans.size() && env->tchans[ud->id].kind == IrTxtChan::Kind::Key) {
        auto& tc = env->tchans[ud->id];
        const std::string val(s, len);
        int32_t ov = 0;
        for (const auto& k : tc.keys) if (k.timing == timing && k.override_idx >= ov) ov = k.override_idx + 1;
        int32_t tr_from = 0;
        if (tc.transition_from_first_diff && !tc.keys.empty()) {
            const std::string& prev = tc.keys.back().value;
            while (static_cast<size_t>(tr_from) < val.size() &&
                   static_cast<size_t>(tr_from) < prev.size() &&
                   val[static_cast<size_t>(tr_from)] == prev[static_cast<size_t>(tr_from)]) {
                ++tr_from;
            }
        }
        tc.keys.push_back(IrTxtKey{timing, val, tr_from,
                                   easing ? std::string(easing) : tc.default_easing_str, ov});
        std::sort(tc.keys.begin(), tc.keys.end(), [](const IrTxtKey& a, const IrTxtKey& b) {
            return a.timing != b.timing ? a.timing < b.timing : a.override_idx < b.override_idx;
        });
    }
    push_bound_self_for_return(L, base);
    return 1;
}

int tchan_set_default_easing(lua_State* L) {
    auto* env = get_env(L);
    int base = 2;
    auto* ud = resolve_bound_self<HandleUd>(L, kMtTxtChan, 1, &base);
    if (ud->id < env->tchans.size()) env->tchans[ud->id].default_easing_str = luaL_checkstring(L, base);
    push_bound_self_for_return(L, base);
    return 1;
}

int tchan_tr_start(lua_State* L) {
    auto* env = get_env(L);
    int base = 2;
    auto* ud = resolve_bound_self<HandleUd>(L, kMtTxtChan, 0, &base);
    if (ud->id < env->tchans.size()) env->tchans[ud->id].transition_from_first_diff = false;
    push_bound_self_for_return(L, base);
    return 1;
}

int tchan_tr_diff(lua_State* L) {
    auto* env = get_env(L);
    int base = 2;
    auto* ud = resolve_bound_self<HandleUd>(L, kMtTxtChan, 0, &base);
    if (ud->id < env->tchans.size()) env->tchans[ud->id].transition_from_first_diff = true;
    push_bound_self_for_return(L, base);
    return 1;
}

int tchan_concat(lua_State* L) {
    auto* env = get_env(L);
    const uint32_t a = coerce_txt_chan(L, 1, env);
    const uint32_t b = coerce_txt_chan(L, 2, env);
    IrTxtChan tc;
    tc.kind = IrTxtChan::Kind::Concat;
    if (env->tchans[a].kind == IrTxtChan::Kind::Concat) {
        tc.components = env->tchans[a].components;
    } else {
        tc.components.push_back(a);
    }
    if (env->tchans[b].kind == IrTxtChan::Kind::Concat) {
        for (uint32_t c : env->tchans[b].components) tc.components.push_back(c);
    } else {
        tc.components.push_back(b);
    }
    env->tchans.push_back(std::move(tc));
    push_handle(L, static_cast<uint32_t>(env->tchans.size() - 1), kMtTxtChan);
    return 1;
}

int tchan_index(lua_State* L) {
    auto* env = get_env(L);
    auto* ud = static_cast<HandleUd*>(luaL_checkudata(L, 1, kMtTxtChan));
    const std::string k = to_lower_ascii(luaL_checkstring(L, 2));
    if (k == "addkey") return push_bound_method(L, tchan_add_key);
    if (k == "setdefaulteasing") return push_bound_method(L, tchan_set_default_easing);
    if (k == "transitionfromstart") return push_bound_method(L, tchan_tr_start);
    if (k == "transitionfromfirstdifference") return push_bound_method(L, tchan_tr_diff);
    if (k == "keycount" && ud->id < env->tchans.size()) {
        lua_pushinteger(L, static_cast<lua_Integer>(env->tchans[ud->id].keys.size()));
        return 1;
    }
    return 0;
}

int tb_create(lua_State* L) {
    auto* env = get_env(L);
    IrTxtChan tc;
    tc.kind = IrTxtChan::Kind::Key;
    env->tchans.push_back(std::move(tc));
    push_handle(L, static_cast<uint32_t>(env->tchans.size() - 1), kMtTxtChan);
    return 1;
}

int tb_constant(lua_State* L) {
    auto* env = get_env(L);
    const int base = luaL_testudata(L, 1, kMtTxtBuilder) ? 2 : 1;
    size_t len = 0;
    const char* s = luaL_optlstring(L, base, "", &len);
    push_handle(L, env->make_txt_const(std::string(s, len)), kMtTxtChan);
    return 1;
}

int tb_from_value(lua_State* L) {
    auto* env = get_env(L);
    const int base = luaL_testudata(L, 1, kMtTxtBuilder) ? 2 : 1;
    const uint32_t src = coerce_val_chan(L, base, env);
    const int32_t max_len = std::max<int32_t>(1, round_i32(luaL_optnumber(L, base + 1, 10.0)));
    const int32_t prec = std::clamp<int32_t>(round_i32(luaL_optnumber(L, base + 2, 0.0)), 0, 32);
    IrTxtChan tc;
    tc.kind = IrTxtChan::Kind::FromValue;
    tc.source_val = src;
    tc.max_len = max_len;
    tc.precision = prec;
    env->tchans.push_back(std::move(tc));
    push_handle(L, static_cast<uint32_t>(env->tchans.size() - 1), kMtTxtChan);
    return 1;
}

int txt_builder_index(lua_State* L) {
    const std::string k = to_lower_ascii(luaL_checkstring(L, 2));
    if (k == "create") { lua_pushcfunction(L, tb_create); return 1; }
    if (k == "constant") { lua_pushcfunction(L, tb_constant); return 1; }
    if (k == "fromvalue") { lua_pushcfunction(L, tb_from_value); return 1; }
    return 0;
}

// -----------------------------------------------------------------------------
// Trigger & TriggerChannel
// -----------------------------------------------------------------------------
int trig_go_above(lua_State* L) {
    auto* env = get_env(L);
    int base = 2;
    auto* ud = resolve_bound_self<HandleUd>(L, kMtTrigger, 1, &base);
    if (ud->id < env->triggers.size()) env->triggers[ud->id].above = coerce_val_chan(L, base, env);
    push_bound_self_for_return(L, base);
    return 1;
}

int trig_go_below(lua_State* L) {
    auto* env = get_env(L);
    int base = 2;
    auto* ud = resolve_bound_self<HandleUd>(L, kMtTrigger, 1, &base);
    if (ud->id < env->triggers.size()) env->triggers[ud->id].below = coerce_val_chan(L, base, env);
    push_bound_self_for_return(L, base);
    return 1;
}

int trig_dispatch(lua_State* L) {
    auto* env = get_env(L);
    int base = 2;
    auto* ud = resolve_bound_self<HandleUd>(L, kMtTrigger, 1, &base);
    if (ud->id < env->triggers.size()) {
        auto& tr = env->triggers[ud->id];
        tr.disp_value = coerce_val_chan(L, base, env);
        tr.disp_duration = lua_isnoneornil(L, base + 1) ? env->make_const(1.0f) : coerce_val_chan(L, base + 1, env);
        if (!lua_isnoneornil(L, base + 2)) {
            tr.disp_easing = luaL_checkstring(L, base + 2);
            tr.has_easing = true;
        }
    }
    push_bound_self_for_return(L, base);
    return 1;
}

int trig_of_tg(lua_State* L) {
    auto* env = get_env(L);
    int base = 2;
    auto* ud = resolve_bound_self<HandleUd>(L, kMtTrigger, 1, &base);
    if (ud->id < env->triggers.size()) {
        env->triggers[ud->id].target_timing_group = round_i32(luaL_checknumber(L, base));
    }
    push_bound_self_for_return(L, base);
    return 1;
}

template <int Which>
int trig_flag_fn(lua_State* L) {
    auto* env = get_env(L);
    int base = 2;
    auto* ud = resolve_bound_self<HandleUd>(L, kMtTrigger, 0, &base);
    if (ud->id < env->triggers.size()) {
        auto& tr = env->triggers[ud->id];
        if constexpr (Which == 0) { tr.on_max = true; }
        else if constexpr (Which == 1) { tr.on_max = true; tr.on_perfect_early = true; tr.on_perfect_late = true; }
        else if constexpr (Which == 2) { tr.on_perfect_early = true; }
        else if constexpr (Which == 3) { tr.on_perfect_late = true; }
        else if constexpr (Which == 4) { tr.on_good_early = true; tr.on_good_late = true; }
        else if constexpr (Which == 5) { tr.on_good_early = true; }
        else if constexpr (Which == 6) { tr.on_good_late = true; }
        else if constexpr (Which == 7) { tr.on_miss_early = true; tr.on_miss_late = true; }
        else if constexpr (Which == 8) { tr.on_miss_early = true; }
        else if constexpr (Which == 9) { tr.on_miss_late = true; }
    }
    push_bound_self_for_return(L, base);
    return 1;
}

int trig_index(lua_State* L) {
    const std::string k = to_lower_ascii(luaL_checkstring(L, 2));
    if (k == "goabove") return push_bound_method(L, trig_go_above);
    if (k == "gobelow") return push_bound_method(L, trig_go_below);
    if (k == "dispatch") return push_bound_method(L, trig_dispatch);
    if (k == "oftiminggroup") return push_bound_method(L, trig_of_tg);
    if (k == "onmax") return push_bound_method(L, trig_flag_fn<0>);
    if (k == "onperfect") return push_bound_method(L, trig_flag_fn<1>);
    if (k == "onperfectearly") return push_bound_method(L, trig_flag_fn<2>);
    if (k == "onperfectlate") return push_bound_method(L, trig_flag_fn<3>);
    if (k == "ongood") return push_bound_method(L, trig_flag_fn<4>);
    if (k == "ongoodearly") return push_bound_method(L, trig_flag_fn<5>);
    if (k == "ongoodlate") return push_bound_method(L, trig_flag_fn<6>);
    if (k == "onmiss") return push_bound_method(L, trig_flag_fn<7>);
    if (k == "onmissearly") return push_bound_method(L, trig_flag_fn<8>);
    if (k == "onmisslate") return push_bound_method(L, trig_flag_fn<9>);
    return 0;
}

int trb_observe(lua_State* L) {
    auto* env = get_env(L);
    const int base = luaL_testudata(L, 1, kMtTrigBuilder) ? 2 : 1;
    IrTrigger tr;
    tr.is_observe = true;
    tr.target = coerce_val_chan(L, base, env);
    tr.above = env->make_const(FLT_MAX);
    tr.below = env->make_const(-FLT_MAX);
    tr.disp_value = env->make_const(0.0f);
    tr.disp_duration = env->make_const(1.0f);
    env->triggers.push_back(std::move(tr));
    push_handle(L, static_cast<uint32_t>(env->triggers.size() - 1), kMtTrigger);
    return 1;
}

int trb_judgement(lua_State* L) {
    auto* env = get_env(L);
    IrTrigger tr;
    tr.is_observe = false;
    tr.disp_value = env->make_const(0.0f);
    tr.disp_duration = env->make_const(1.0f);
    env->triggers.push_back(std::move(tr));
    push_handle(L, static_cast<uint32_t>(env->triggers.size() - 1), kMtTrigger);
    return 1;
}

int trig_builder_index(lua_State* L) {
    const std::string k = to_lower_ascii(luaL_checkstring(L, 2));
    if (k == "observe") { lua_pushcfunction(L, trb_observe); return 1; }
    if (k == "judgement") { lua_pushcfunction(L, trb_judgement); return 1; }
    return 0;
}

template <IrValChan::Kind Kind>
int tcb_make(lua_State* L) {
    auto* env = get_env(L);
    const int base = luaL_testudata(L, 1, kMtTrigChanBuilder) ? 2 : 1;
    const int top = lua_gettop(L);
    IrValChan ch;
    ch.kind = Kind;
    for (int i = base; i <= top; ++i) {
        if (auto* ud = static_cast<HandleUd*>(luaL_testudata(L, i, kMtTrigger))) {
            ch.triggers.push_back(ud->id);
        } else if (lua_istable(L, i)) {
            const lua_Integer n = luaL_len(L, i);
            for (lua_Integer j = 1; j <= n; ++j) {
                lua_rawgeti(L, i, j);
                if (auto* tud = static_cast<HandleUd*>(luaL_testudata(L, -1, kMtTrigger))) {
                    ch.triggers.push_back(tud->id);
                }
                lua_pop(L, 1);
            }
        }
    }
    env->vchans.push_back(std::move(ch));
    push_handle(L, static_cast<uint32_t>(env->vchans.size() - 1), kMtValChan);
    return 1;
}

int tchan_builder_index(lua_State* L) {
    const std::string k = to_lower_ascii(luaL_checkstring(L, 2));
    if (k == "accumulate") { lua_pushcfunction(L, tcb_make<IrValChan::Kind::TrigAccumulate>); return 1; }
    if (k == "loop") { lua_pushcfunction(L, tcb_make<IrValChan::Kind::TrigLoop>); return 1; }
    if (k == "stack") { lua_pushcfunction(L, tcb_make<IrValChan::Kind::TrigStack>); return 1; }
    if (k == "setto" || k == "set") { lua_pushcfunction(L, tcb_make<IrValChan::Kind::TrigSet>); return 1; }
    return 0;
}

// -----------------------------------------------------------------------------
// Context singleton
// -----------------------------------------------------------------------------
int32_t resolve_lua_tg_arg(lua_State* L, int idx, const CompilerEnv* env, int32_t default_tg) {
    if (lua_isnoneornil(L, idx)) return default_tg;
    if (lua_type(L, idx) == LUA_TSTRING) {
        size_t len = 0;
        const char* s = lua_tolstring(L, idx, &len);
        const std::string name(s ? s : "", len);
        if (env && env->opts && env->opts->document) {
            if (auto it = env->opts->document->group_name_to_id.find(name);
                it != env->opts->document->group_name_to_id.end()) {
                return it->second;
            }
        }
        return -1;
    }
    return round_i32(luaL_checknumber(L, idx));
}

template <IrValChan::Kind Kind>
int ctx_tg_method(lua_State* L) {
    auto* env = get_env(L);
    const int base = luaL_testudata(L, 1, kMtContext) ? 2 : 1;
    const int32_t tg = std::max<int32_t>(0, resolve_lua_tg_arg(L, base, env, 0));
    const uint32_t id = env->make_val_op(Kind);
    env->vchans[id].int_param[0] = tg;
    push_handle(L, id, kMtValChan);
    return 1;
}

int ctx_beat_length(lua_State* L) {
    auto* env = get_env(L);
    const int base = luaL_testudata(L, 1, kMtContext) ? 2 : 1;
    const int32_t tg = std::max<int32_t>(0, resolve_lua_tg_arg(L, base, env, 0));
    const uint32_t bpm = env->make_val_op(IrValChan::Kind::CtxBpm);
    env->vchans[bpm].int_param[0] = tg;
    const uint32_t inv = env->make_val_op(IrValChan::Kind::Inverse, bpm);
    const uint32_t c60k = env->make_const(60000.0f);
    push_handle(L, env->make_val_op(IrValChan::Kind::Product, c60k, inv), kMtValChan);
    return 1;
}

int context_index(lua_State* L) {
    auto* env = get_env(L);
    const std::string k = to_lower_ascii(luaL_checkstring(L, 2));
    if (k == "droprate") { push_handle(L, env->make_val_op(IrValChan::Kind::CtxDropRate), kMtValChan); return 1; }
    if (k == "globaloffset") { push_handle(L, env->make_val_op(IrValChan::Kind::CtxGlobalOffset), kMtValChan); return 1; }
    if (k == "currentscore") { push_handle(L, env->make_val_op(IrValChan::Kind::CtxScore), kMtValChan); return 1; }
    if (k == "currentcombo") { push_handle(L, env->make_val_op(IrValChan::Kind::CtxCombo), kMtValChan); return 1; }
    if (k == "currenttiming") { push_handle(L, env->make_val_op(IrValChan::Kind::CtxTiming), kMtValChan); return 1; }
    if (k == "screenwidth") { push_handle(L, env->make_val_op(IrValChan::Kind::CtxScreenWidth), kMtValChan); return 1; }
    if (k == "screenheight") { push_handle(L, env->make_val_op(IrValChan::Kind::CtxScreenHeight), kMtValChan); return 1; }
    if (k == "screenaspectratio") {
        const uint32_t w = env->make_val_op(IrValChan::Kind::CtxScreenWidth);
        const uint32_t h = env->make_val_op(IrValChan::Kind::CtxScreenHeight);
        const uint32_t inv_h = env->make_val_op(IrValChan::Kind::Inverse, h);
        push_handle(L, env->make_val_op(IrValChan::Kind::Product, w, inv_h), kMtValChan);
        return 1;
    }
    if (k == "is16by9") { push_handle(L, env->make_val_op(IrValChan::Kind::CtxIs16By9), kMtValChan); return 1; }
    if (k == "ismirroron") { push_handle(L, env->make_val_op(IrValChan::Kind::CtxIsMirrorOn), kMtValChan); return 1; }
    if (k == "lanefrom") { push_handle(L, env->ctx_lane_from, kMtValChan); return 1; }
    if (k == "laneto") { push_handle(L, env->ctx_lane_to, kMtValChan); return 1; }
    if (k == "bpm") { lua_pushcfunction(L, ctx_tg_method<IrValChan::Kind::CtxBpm>); return 1; }
    if (k == "divisor") { lua_pushcfunction(L, ctx_tg_method<IrValChan::Kind::CtxDivisor>); return 1; }
    if (k == "floorposition") { lua_pushcfunction(L, ctx_tg_method<IrValChan::Kind::CtxFloor>); return 1; }
    if (k == "beatlength") { lua_pushcfunction(L, ctx_beat_length); return 1; }
    return 0;
}

int context_newindex(lua_State* L) {
    auto* env = get_env(L);
    const std::string k = to_lower_ascii(luaL_checkstring(L, 2));
    if (k == "lanefrom") {
        env->ctx_lane_from = coerce_val_chan(L, 3, env);
        env->context_referenced = true;
    } else if (k == "laneto") {
        env->ctx_lane_to = coerce_val_chan(L, 3, env);
        env->context_referenced = true;
    }
    return 0;
}

// -----------------------------------------------------------------------------
// Controller metatable & Scene singleton
// -----------------------------------------------------------------------------
int ctrl_copy(lua_State* L) {
    auto* env = get_env(L);
    int base = 2;
    auto* ud = resolve_bound_self<HandleUd>(L, kMtCtrl, 0, &base);
    const uint32_t new_id = env->clone_controller(ud->id);
    push_handle(L, new_id, kMtCtrl);
    return 1;
}

int ctrl_set_parent(lua_State* L) {
    auto* env = get_env(L);
    int base = 2;
    auto* ud = resolve_bound_self<HandleUd>(L, kMtCtrl, 1, &base);
    auto* parent_ud = static_cast<HandleUd*>(luaL_checkudata(L, base, kMtCtrl));
    if (ud->id >= env->ctrls.size() || parent_ud->id >= env->ctrls.size()) return 0;
    if (env->ctrls[ud->id].is_persistent) {
        return luaL_error(L, "Cannot change parent of a persistent controller");
    }
    uint32_t walk = parent_ud->id;
    size_t hops = 0;
    while (walk != kInvalidNode && walk < env->ctrls.size() && hops <= env->ctrls.size()) {
        if (walk == ud->id) {
            return luaL_error(L, "Circular parent hierarchy detected in setParent()");
        }
        walk = env->ctrls[walk].custom_parent;
        ++hops;
    }
    env->ctrls[ud->id].custom_parent = parent_ud->id;
    env->add_referenced_ctrl(parent_ud->id);
    return 0;
}

int ctrl_copy_all_from(lua_State* L) {
    auto* env = get_env(L);
    int base = 2;
    auto* ud = resolve_bound_self<HandleUd>(L, kMtCtrl, 1, &base);
    auto* src_ud = static_cast<HandleUd*>(luaL_checkudata(L, base, kMtCtrl));
    env->copy_all_channels(ud->id, src_ud->id);
    return 0;
}

int ctrl_set_font(lua_State* L) {
    auto* env = get_env(L);
    int base = 2;
    auto* ud = resolve_bound_self<HandleUd>(L, kMtCtrl, 1, &base);
    const char* font = luaL_checkstring(L, base);
    if (ud->id < env->ctrls.size()) {
        env->ctrls[ud->id].custom_font = font;
        env->ctrls[ud->id].has_custom_font = true;
        env->ctrls[ud->id].en_text = true;
    }
    return 0;
}

int ctrl_set_track_sprite(lua_State* L) {
    auto* env = get_env(L);
    int base = 2;
    auto* ud = resolve_bound_self<HandleUd>(L, kMtCtrl, 1, &base);
    const char* skin = luaL_checkstring(L, base);
    if (ud->id < env->ctrls.size() && !env->ctrls[ud->id].is_persistent) {
        env->ctrls[ud->id].custom_skin = to_lower_ascii(skin);
        env->ctrls[ud->id].has_custom_skin = true;
        env->ctrls[ud->id].en_track = true;
    }
    return 0;
}

uint32_t get_builtin_by_key(CompilerEnv* env, const std::string& k) {
    constexpr uint32_t kTextMods = kCM_Position | kCM_Color | kCM_Text | kCM_Rect;
    constexpr uint32_t kImgMods = kCM_Position | kCM_Color | kCM_Rect;
    constexpr uint32_t kSprMods = kCM_Position | kCM_Color | kCM_Layer | kCM_Texture;
    constexpr uint32_t kCanMods = kCM_Position | kCM_Layer | kCM_Rect;

    if (k == "gameplaycamera") return env->get_or_create_builtin("camera", kCM_Position | kCM_Camera);
    if (k == "combo") return env->get_or_create_builtin("combo", kTextMods);
    if (k == "scoretitle") return env->get_or_create_builtin("scoreTitle", kTextMods);
    if (k == "score") return env->get_or_create_builtin("score", kTextMods);
    if (k == "predictedgrade") return env->get_or_create_builtin("predictedGrade", kTextMods);
    if (k == "predictedgradebackground") return env->get_or_create_builtin("predictedGradeBg", kImgMods);
    if (k == "jacketbackground") return env->get_or_create_builtin("jacketBg", kImgMods);
    if (k == "jacket") return env->get_or_create_builtin("jacket", kImgMods);
    if (k == "title") return env->get_or_create_builtin("title", kTextMods, true, env->opts->song_title);
    if (k == "composer") return env->get_or_create_builtin("composer", kTextMods, true, env->opts->song_composer);
    if (k == "difficultytext") return env->get_or_create_builtin("diff", kTextMods, true, env->opts->difficulty_name);
    if (k == "difficultybackground") return env->get_or_create_builtin("diffBg", kImgMods);
    if (k == "hud") return env->get_or_create_builtin("hud", kCanMods);
    if (k == "infopanel") return env->get_or_create_builtin("info", kImgMods);
    if (k == "pausebutton" || k == "pause") return env->get_or_create_builtin("pause", kImgMods);
    if (k == "background") return env->get_or_create_builtin("bg", kImgMods);
    if (k == "videobackground") return env->get_or_create_builtin("videobg", kSprMods);
    if (k == "track") return env->get_or_create_builtin("track", kSprMods | kCM_Track);
    if (k == "singlelinel") return env->get_or_create_builtin("singlelinel", kSprMods);
    if (k == "singleliner") return env->get_or_create_builtin("singleliner", kSprMods);
    if (k == "skyinputline") return env->get_or_create_builtin("skyinputline", kSprMods);
    if (k == "skyinputlabel") return env->get_or_create_builtin("skyinputlabel", kSprMods);
    if (k == "beatlines") return env->get_or_create_builtin("beatlines", kCM_Position);
    if (k == "darken") return env->get_or_create_builtin("darken", kSprMods, false);
    if (k == "worldcanvas") return env->get_or_create_builtin("worldcanvas", kCanMods);
    if (k == "screencanvas") return env->get_or_create_builtin("screencanvas", kCanMods);
    if (k == "cameracanvas") return env->get_or_create_builtin("cameracanvas", kCanMods);

    // Track child controllers
    if (k == "divideline01") return env->get_or_create_builtin("divline01", kSprMods, false);
    if (k == "divideline12") return env->get_or_create_builtin("divline12", kSprMods, true);
    if (k == "divideline23") return env->get_or_create_builtin("divline23", kSprMods, true);
    if (k == "divideline34") return env->get_or_create_builtin("divline34", kSprMods, true);
    if (k == "divideline45") return env->get_or_create_builtin("divline45", kSprMods, false);
    if (k == "criticalline0") return env->get_or_create_builtin("critline0", kSprMods, false);
    if (k == "criticalline1") return env->get_or_create_builtin("critline1", kSprMods, true);
    if (k == "criticalline2") return env->get_or_create_builtin("critline2", kSprMods, true);
    if (k == "criticalline3") return env->get_or_create_builtin("critline3", kSprMods, true);
    if (k == "criticalline4") return env->get_or_create_builtin("critline4", kSprMods, true);
    if (k == "criticalline5") return env->get_or_create_builtin("critline5", kSprMods, false);
    if (k == "extral") return env->get_or_create_builtin("extraL", kSprMods, false);
    if (k == "extrar") return env->get_or_create_builtin("extraR", kSprMods, false);
    if (k == "edgeextral") return env->get_or_create_builtin("edgeextraL", kSprMods, false);
    if (k == "edgeextrar") return env->get_or_create_builtin("edgeextraR", kSprMods, false);
    return kInvalidNode;
}

int post_index(lua_State* L) {
    auto* env = get_env(L);
    const std::string key = to_lower_ascii(luaL_checkstring(L, 2));
    for (const auto& schema : kPostSchemas) {
        if (key != to_lower_ascii(schema.type)) continue;
        for (uint32_t i = 0; i < env->ctrls.size(); ++i) {
            if (env->ctrls[i].post == &schema) {
                push_handle(L, i, kMtCtrl);
                return 1;
            }
        }
        IrController c;
        c.serialized_type = schema.type;
        c.post = &schema;
        c.post_option = schema.option == "colored";
        for (size_t i = 0; i < schema.values.size() && !schema.values[i].empty(); ++i)
            c.post_channels.push_back(env->make_const(schema.defaults[i]));
        const auto cid = static_cast<uint32_t>(env->ctrls.size());
        env->ctrls.push_back(std::move(c));
        env->add_referenced_ctrl(cid);
        push_handle(L, cid, kMtCtrl);
        return 1;
    }
    return 0;
}

int post_enable(lua_State* L) {
    int base = 2;
    auto* ud = resolve_bound_self<HandleUd>(L, kMtCtrl, 1, &base);
    auto* env = get_env(L);
    if (!ud || ud->id >= env->ctrls.size() || !env->ctrls[ud->id].post) return 0;
    auto& c = env->ctrls[ud->id];
    c.post_enabled = true;
    const auto enable = [&](const char* raw) {
        if (!raw) return;
        auto key = to_lower_ascii(raw);
        if (key == "constrast") key = "contrast";
        if (key.empty()) return;
        for (size_t i = 0; i < c.post->overrides.size(); ++i) {
            if (c.post->overrides[i] != key) continue;
            c.post_overrides |= (1u << i);
            if (c.serialized_type == "depthOfField" && i <= 1) c.post_overrides |= 3u;
        }
    };
    if (lua_istable(L, base)) {
        const auto n = std::min<size_t>(lua_rawlen(L, base), 128u);
        for (size_t i = 1; i <= n; ++i) {
            lua_rawgeti(L, base, static_cast<lua_Integer>(i));
            enable(lua_tostring(L, -1));
            lua_pop(L, 1);
        }
    } else {
        for (int i = base; i <= lua_gettop(L); ++i) enable(lua_tostring(L, i));
    }
    return 0;
}

int post_option(lua_State* L) {
    int base = 2;
    auto* ud = resolve_bound_self<HandleUd>(L, kMtCtrl, 1, &base);
    auto* env = get_env(L);
    if (!ud || ud->id >= env->ctrls.size() || !env->ctrls[ud->id].post) return 0;
    auto& c = env->ctrls[ud->id];
    c.post_option = c.post->option == "eyeadaptation" ? int(lua_tointeger(L, base)) : int(lua_toboolean(L, base));
    push_bound_self_for_return(L, base);
    return 1;
}

int ctrl_index(lua_State* L) {
    auto* env = get_env(L);
    auto* ud = static_cast<HandleUd*>(luaL_checkudata(L, 1, kMtCtrl));
    if (ud->id >= env->ctrls.size()) return 0;
    const auto& c = env->ctrls[ud->id];
    const std::string k = to_lower_ascii(luaL_checkstring(L, 2));

    if (c.post) {
        if (k == "enableeffect") return push_bound_method(L, post_enable);
        const std::string_view name(k);
        if (!c.post->option.empty() && name.starts_with("set") && name.substr(3) == c.post->option)
            return push_bound_method(L, post_option);
        const bool def = name.starts_with("default");
        const auto field = def ? name.substr(7) : name;
        if (def && !field.empty() && field == c.post->option) {
            lua_pushboolean(L, field == "colored");
            return 1;
        }
        for (size_t i = 0; i < c.post_channels.size(); ++i) {
            if (field != c.post->values[i]) continue;
            if (def) lua_pushnumber(L, c.post->defaults[i]);
            else push_handle(L, c.post_channels[i], kMtValChan);
            return 1;
        }
        return 0;
    }
    if (k == "copy") return push_bound_method(L, ctrl_copy);
    if (k == "setparent") return push_bound_method(L, ctrl_set_parent);
    if (k == "copyallchannelsfrom") return push_bound_method(L, ctrl_copy_all_from);
    if (k == "setfont") return push_bound_method(L, ctrl_set_font);
    if (k == "settracksprite") return push_bound_method(L, ctrl_set_track_sprite);

    if (k == "active") { push_handle(L, c.active, kMtValChan); return 1; }
    if (k == "serializedtype") { lua_pushlstring(L, c.serialized_type.data(), c.serialized_type.size()); return 1; }
    if (k == "ispersistent") { lua_pushboolean(L, c.is_persistent ? 1 : 0); return 1; }

    // ValueChannel properties
    auto ret_v = [&](uint32_t vid) -> int { push_handle(L, vid, kMtValChan); return 1; };
    if (c.mod_bits & kCM_Position) {
        if (k == "translationx") return ret_v(c.tx);
        if (k == "translationy") return ret_v(c.ty);
        if (k == "translationz") return ret_v(c.tz);
        if (k == "rotationx") return ret_v(c.rx);
        if (k == "rotationy") return ret_v(c.ry);
        if (k == "rotationz") return ret_v(c.rz);
        if (k == "scalex") return ret_v(c.sx);
        if (k == "scaley") return ret_v(c.sy);
        if (k == "scalez") return ret_v(c.sz);
        if (k == "enablepositionmodule") { lua_pushboolean(L, c.en_pos ? 1 : 0); return 1; }
    }
    if (c.mod_bits & kCM_Color) {
        if (k == "colorr") return ret_v(c.cr);
        if (k == "colorg") return ret_v(c.cg);
        if (k == "colorb") return ret_v(c.cb);
        if (k == "colora") return ret_v(c.ca);
        if (k == "colorh") return ret_v(c.ch);
        if (k == "colors") return ret_v(c.cs);
        if (k == "colorv") return ret_v(c.cv);
        if (k == "enablecolormodule") { lua_pushboolean(L, c.en_color ? 1 : 0); return 1; }
    }
    if (c.mod_bits & kCM_Layer) {
        if (k == "layer") { push_handle(L, c.layer_str, kMtStrChan); return 1; }
        if (k == "sort") return ret_v(c.sort);
        if (k == "alpha") return ret_v(c.alpha);
        if (k == "enablelayermodule") { lua_pushboolean(L, c.en_layer ? 1 : 0); return 1; }
    }
    if (c.mod_bits & kCM_Text) {
        if (k == "fontsize") return ret_v(c.font_size);
        if (k == "linespacing") return ret_v(c.line_spacing);
        if (k == "text") { push_handle(L, c.text_chan, kMtTxtChan); return 1; }
        if (k == "customfont") {
            if (c.has_custom_font) lua_pushlstring(L, c.custom_font.data(), c.custom_font.size());
            else lua_pushnil(L);
            return 1;
        }
        if (k == "enabletextmodule") { lua_pushboolean(L, c.en_text ? 1 : 0); return 1; }
    }
    if (c.mod_bits & kCM_NoteGroup) {
        if (k == "anglex") return ret_v(c.angle_x);
        if (k == "angley") return ret_v(c.angle_y);
        if (k == "rotationindividualx") return ret_v(c.rot_ind_x);
        if (k == "rotationindividualy") return ret_v(c.rot_ind_y);
        if (k == "rotationindividualz") return ret_v(c.rot_ind_z);
        if (k == "scaleindividualx") return ret_v(c.scale_ind_x);
        if (k == "scaleindividualy") return ret_v(c.scale_ind_y);
        if (k == "scaleindividualz") return ret_v(c.scale_ind_z);
        if (k == "judgesizex") return ret_v(c.judge_size_x);
        if (k == "judgesizey") return ret_v(c.judge_size_y);
        if (k == "judgeoffsetx") return ret_v(c.judge_off_x);
        if (k == "judgeoffsety") return ret_v(c.judge_off_y);
        if (k == "judgeoffsetz") return ret_v(c.judge_off_z);
        if (k == "droprate") return ret_v(c.drop_rate);
        if (k == "enablenotegroupmodule") { lua_pushboolean(L, c.en_ng ? 1 : 0); return 1; }
        if (k == "enabledropratemodule") { lua_pushboolean(L, c.en_droprate ? 1 : 0); return 1; }
    }
    if (c.mod_bits & kCM_Camera) {
        if (k == "fieldofview") return ret_v(c.fov);
        if (k == "tiltfactor") return ret_v(c.tilt_factor);
        if (k == "enablecameramodule") { lua_pushboolean(L, c.en_camera ? 1 : 0); return 1; }
    }
    if (c.mod_bits & kCM_Rect) {
        if (k == "rectw") return ret_v(c.rect_w);
        if (k == "recth") return ret_v(c.rect_h);
        if (k == "anchorminx") return ret_v(c.anchor_min_x);
        if (k == "anchorminy") return ret_v(c.anchor_min_y);
        if (k == "anchormaxx") return ret_v(c.anchor_max_x);
        if (k == "anchormaxy") return ret_v(c.anchor_max_y);
        if (k == "pivotx") return ret_v(c.pivot_x);
        if (k == "pivoty") return ret_v(c.pivot_y);
        if (k == "enablerectmodule") { lua_pushboolean(L, c.en_rect ? 1 : 0); return 1; }
    }
    if (c.mod_bits & kCM_Texture) {
        if (k == "textureoffsetx") return ret_v(c.tex_off_x);
        if (k == "textureoffsety") return ret_v(c.tex_off_y);
        if (k == "texturescalex") return ret_v(c.tex_scale_x);
        if (k == "texturescaley") return ret_v(c.tex_scale_y);
        if (k == "enabletexturemodule") { lua_pushboolean(L, c.en_tex ? 1 : 0); return 1; }
    }
    if (c.mod_bits & kCM_Track) {
        if (k == "edgelalpha") return ret_v(c.edge_l);
        if (k == "edgeralpha") return ret_v(c.edge_r);
        if (k == "lane1alpha") return ret_v(c.lane1);
        if (k == "lane2alpha") return ret_v(c.lane2);
        if (k == "lane3alpha") return ret_v(c.lane3);
        if (k == "lane4alpha") return ret_v(c.lane4);
        if (k == "enabletrackmodule") { lua_pushboolean(L, c.en_track ? 1 : 0); return 1; }
    }

    // Sub-controller accessors on Track / HUD / InfoPanel
    const uint32_t sub = get_builtin_by_key(env, k);
    if (sub != kInvalidNode) {
        push_handle(L, sub, kMtCtrl);
        return 1;
    }
    return 0;
}

int ctrl_newindex(lua_State* L) {
    auto* env = get_env(L);
    auto* ud = static_cast<HandleUd*>(luaL_checkudata(L, 1, kMtCtrl));
    if (ud->id >= env->ctrls.size()) return 0;
    const std::string k = to_lower_ascii(luaL_checkstring(L, 2));

    // Coerce BEFORE taking reference to env->ctrls[ud->id] (coercion only mutates vchans/schans/tchans).
    if (k == "active") {
        env->ctrls[ud->id].active = coerce_val_chan(L, 3, env);
        return 0;
    }

    auto& c = env->ctrls[ud->id];
    if (c.post) {
        for (size_t i = 0; i < c.post_channels.size(); ++i) {
            if (k == c.post->values[i]) {
                c.post_channels[i] = coerce_val_chan(L, 3, env);
                break;
            }
        }
        return 0;
    }
    auto set_v = [&](uint32_t& dst, bool& en_flag) {
        dst = coerce_val_chan(L, 3, env);
        en_flag = true;
    };

    if (c.mod_bits & kCM_Position) {
        if (k == "translationx") { set_v(c.tx, c.en_pos); return 0; }
        if (k == "translationy") { set_v(c.ty, c.en_pos); return 0; }
        if (k == "translationz") { set_v(c.tz, c.en_pos); return 0; }
        if (k == "rotationx") { set_v(c.rx, c.en_pos); return 0; }
        if (k == "rotationy") { set_v(c.ry, c.en_pos); return 0; }
        if (k == "rotationz") { set_v(c.rz, c.en_pos); return 0; }
        if (k == "scalex") { set_v(c.sx, c.en_pos); return 0; }
        if (k == "scaley") { set_v(c.sy, c.en_pos); return 0; }
        if (k == "scalez") { set_v(c.sz, c.en_pos); return 0; }
        if (k == "enablepositionmodule") { c.en_pos = lua_toboolean(L, 3) != 0; return 0; }
    }
    if (c.mod_bits & kCM_Color) {
        if (k == "colorr") { set_v(c.cr, c.en_color); return 0; }
        if (k == "colorg") { set_v(c.cg, c.en_color); return 0; }
        if (k == "colorb") { set_v(c.cb, c.en_color); return 0; }
        if (k == "colora") { set_v(c.ca, c.en_color); return 0; }
        if (k == "colorh") { set_v(c.ch, c.en_color); return 0; }
        if (k == "colors") { set_v(c.cs, c.en_color); return 0; }
        if (k == "colorv") { set_v(c.cv, c.en_color); return 0; }
        if (k == "enablecolormodule") { c.en_color = lua_toboolean(L, 3) != 0; return 0; }
    }
    if (c.mod_bits & kCM_Layer) {
        if (k == "layer") { c.layer_str = coerce_str_chan(L, 3, env); c.en_layer = true; return 0; }
        if (k == "sort") { set_v(c.sort, c.en_layer); return 0; }
        if (k == "alpha") { set_v(c.alpha, c.en_layer); return 0; }
        if (k == "enablelayermodule") { c.en_layer = lua_toboolean(L, 3) != 0; return 0; }
    }
    if (c.mod_bits & kCM_Text) {
        if (k == "fontsize") { set_v(c.font_size, c.en_text); return 0; }
        if (k == "linespacing") { set_v(c.line_spacing, c.en_text); return 0; }
        if (k == "text") { c.text_chan = coerce_txt_chan(L, 3, env); c.en_text = true; return 0; }
        if (k == "customfont") {
            if (lua_isnil(L, 3)) { c.custom_font.clear(); c.has_custom_font = false; }
            else { c.custom_font = luaL_checkstring(L, 3); c.has_custom_font = true; }
            return 0;
        }
        if (k == "enabletextmodule") { c.en_text = lua_toboolean(L, 3) != 0; return 0; }
    }
    if (c.mod_bits & kCM_NoteGroup) {
        if (k == "anglex") { set_v(c.angle_x, c.en_ng); return 0; }
        if (k == "angley") { set_v(c.angle_y, c.en_ng); return 0; }
        if (k == "rotationindividualx") { set_v(c.rot_ind_x, c.en_ng); return 0; }
        if (k == "rotationindividualy") { set_v(c.rot_ind_y, c.en_ng); return 0; }
        if (k == "rotationindividualz") { set_v(c.rot_ind_z, c.en_ng); return 0; }
        if (k == "scaleindividualx") { set_v(c.scale_ind_x, c.en_ng); return 0; }
        if (k == "scaleindividualy") { set_v(c.scale_ind_y, c.en_ng); return 0; }
        if (k == "scaleindividualz") { set_v(c.scale_ind_z, c.en_ng); return 0; }
        if (k == "judgesizex") { set_v(c.judge_size_x, c.en_ng); return 0; }
        if (k == "judgesizey") { set_v(c.judge_size_y, c.en_ng); return 0; }
        if (k == "judgeoffsetx") { set_v(c.judge_off_x, c.en_ng); return 0; }
        if (k == "judgeoffsety") { set_v(c.judge_off_y, c.en_ng); return 0; }
        if (k == "judgeoffsetz") { set_v(c.judge_off_z, c.en_ng); return 0; }
        if (k == "droprate") { set_v(c.drop_rate, c.en_droprate); return 0; }
        if (k == "enablenotegroupmodule") { c.en_ng = lua_toboolean(L, 3) != 0; return 0; }
        if (k == "enabledropratemodule") { c.en_droprate = lua_toboolean(L, 3) != 0; return 0; }
    }
    if (c.mod_bits & kCM_Camera) {
        if (k == "fieldofview") { set_v(c.fov, c.en_camera); return 0; }
        if (k == "tiltfactor") { set_v(c.tilt_factor, c.en_camera); return 0; }
        if (k == "enablecameramodule") { c.en_camera = lua_toboolean(L, 3) != 0; return 0; }
    }
    if (c.mod_bits & kCM_Rect) {
        if (k == "rectw") { set_v(c.rect_w, c.en_rect); return 0; }
        if (k == "recth") { set_v(c.rect_h, c.en_rect); return 0; }
        if (k == "anchorminx") { set_v(c.anchor_min_x, c.en_rect); return 0; }
        if (k == "anchorminy") { set_v(c.anchor_min_y, c.en_rect); return 0; }
        if (k == "anchormaxx") { set_v(c.anchor_max_x, c.en_rect); return 0; }
        if (k == "anchormaxy") { set_v(c.anchor_max_y, c.en_rect); return 0; }
        if (k == "pivotx") { set_v(c.pivot_x, c.en_rect); return 0; }
        if (k == "pivoty") { set_v(c.pivot_y, c.en_rect); return 0; }
        if (k == "enablerectmodule") { c.en_rect = lua_toboolean(L, 3) != 0; return 0; }
    }
    if (c.mod_bits & kCM_Texture) {
        if (k == "textureoffsetx") { set_v(c.tex_off_x, c.en_tex); return 0; }
        if (k == "textureoffsety") { set_v(c.tex_off_y, c.en_tex); return 0; }
        if (k == "texturescalex") { set_v(c.tex_scale_x, c.en_tex); return 0; }
        if (k == "texturescaley") { set_v(c.tex_scale_y, c.en_tex); return 0; }
        if (k == "enabletexturemodule") { c.en_tex = lua_toboolean(L, 3) != 0; return 0; }
    }
    if (c.mod_bits & kCM_Track) {
        if (k == "edgelalpha") { set_v(c.edge_l, c.en_track); return 0; }
        if (k == "edgeralpha") { set_v(c.edge_r, c.en_track); return 0; }
        if (k == "lane1alpha") { set_v(c.lane1, c.en_track); return 0; }
        if (k == "lane2alpha") { set_v(c.lane2, c.en_track); return 0; }
        if (k == "lane3alpha") { set_v(c.lane3, c.en_track); return 0; }
        if (k == "lane4alpha") { set_v(c.lane4, c.en_track); return 0; }
        if (k == "enabletrackmodule") { c.en_track = lua_toboolean(L, 3) != 0; return 0; }
    }
    return 0;
}

int scene_create_img_or_spr(lua_State* L, bool is_sprite) {
    auto* env = get_env(L);
    const int base = luaL_testudata(L, 1, kMtScene) ? 2 : 1;
    const char* img_path = luaL_checkstring(L, base);
    const char* mat = luaL_optstring(L, base + 1, "default");
    const char* layer = luaL_optstring(L, base + 2, "overlay");
    float px = 0.5f, py = 0.5f;
    if (auto* p = static_cast<LuaXY*>(luaL_testudata(L, base + 3, kMtXY))) {
        px = p->x;
        py = p->y;
    }
    const char* wrap = luaL_optstring(L, base + 4, "repeat");

    IrController c;
    c.serialized_type = std::string(is_sprite ? "sprite." : "image.") + img_path + "," +
                        mat + "," + layer + "," + fmt_float(px) + "," + fmt_float(py) + "," + wrap;
    c.is_persistent = false;
    c.default_active = true;
    c.mod_bits = is_sprite ? (kCM_Position | kCM_Color | kCM_Layer | kCM_Texture)
                           : (kCM_Position | kCM_Color | kCM_Rect);
    env->init_ctrl_defaults(c);
    env->ctrls.push_back(std::move(c));
    const uint32_t cid = static_cast<uint32_t>(env->ctrls.size() - 1);
    env->add_referenced_ctrl(cid);
    push_handle(L, cid, kMtCtrl);
    return 1;
}

int scene_create_image(lua_State* L) { return scene_create_img_or_spr(L, false); }
int scene_create_sprite(lua_State* L) { return scene_create_img_or_spr(L, true); }

int scene_create_canvas(lua_State* L) {
    auto* env = get_env(L);
    const int base = luaL_testudata(L, 1, kMtScene) ? 2 : 1;
    const bool world_space = lua_toboolean(L, base) != 0;
    IrController c;
    c.serialized_type = world_space ? "canvas.true" : "canvas.false";
    c.is_persistent = false;
    c.default_active = true;
    c.mod_bits = kCM_Position | kCM_Layer | kCM_Rect;
    env->init_ctrl_defaults(c);
    env->ctrls.push_back(std::move(c));
    const uint32_t cid = static_cast<uint32_t>(env->ctrls.size() - 1);
    env->add_referenced_ctrl(cid);
    push_handle(L, cid, kMtCtrl);
    return 1;
}

int scene_create_text(lua_State* L) {
    auto* env = get_env(L);
    const int base = luaL_testudata(L, 1, kMtScene) ? 2 : 1;
    const char* font = luaL_optstring(L, base, "default");
    const float fsize = static_cast<float>(luaL_optnumber(L, base + 1, 40.0));
    const float lspace = static_cast<float>(luaL_optnumber(L, base + 2, 1.0));
    const char* align = luaL_optstring(L, base + 3, "middlecenter");
    const char* layer = luaL_optstring(L, base + 4, "overlay");

    IrController c;
    c.serialized_type = std::string("text.") + font + "," + fmt_float(fsize) + "," +
                        fmt_float(lspace) + "," + align + "," + layer;
    c.is_persistent = false;
    c.default_active = true;
    c.mod_bits = kCM_Position | kCM_Color | kCM_Text | kCM_Rect;
    env->init_ctrl_defaults(c, fsize, lspace);
    env->ctrls.push_back(std::move(c));
    const uint32_t cid = static_cast<uint32_t>(env->ctrls.size() - 1);
    env->add_referenced_ctrl(cid);
    push_handle(L, cid, kMtCtrl);
    return 1;
}

int scene_get_notegroup(lua_State* L) {
    auto* env = get_env(L);
    const int base = luaL_testudata(L, 1, kMtScene) ? 2 : 1;
    const int32_t tg = resolve_lua_tg_arg(L, base, env, -1);
    if (tg < 0) {
        lua_pushnil(L);
        return 1;
    }
    push_handle(L, env->get_or_create_notegroup(tg), kMtCtrl);
    return 1;
}

int scene_get_sky_input_y(lua_State* L) {
    auto* env = get_env(L);
    const uint32_t cid = get_builtin_by_key(env, "skyinputline");
    push_handle(L, env->ctrls[cid].ty, kMtValChan);
    return 1;
}

int scene_index(lua_State* L) {
    auto* env = get_env(L);
    const std::string k = to_lower_ascii(luaL_checkstring(L, 2));
    if (k == "createimage") { lua_pushcfunction(L, scene_create_image); return 1; }
    if (k == "createsprite") { lua_pushcfunction(L, scene_create_sprite); return 1; }
    if (k == "createcanvas") { lua_pushcfunction(L, scene_create_canvas); return 1; }
    if (k == "createtext") { lua_pushcfunction(L, scene_create_text); return 1; }
    if (k == "getnotegroup") { lua_pushcfunction(L, scene_get_notegroup); return 1; }
    if (k == "getskyinputychannel") { lua_pushcfunction(L, scene_get_sky_input_y); return 1; }

    const uint32_t cid = get_builtin_by_key(env, k);
    if (cid != kInvalidNode) {
        push_handle(L, cid, kMtCtrl);
        return 1;
    }
    return 0;
}

// -----------------------------------------------------------------------------
// Built-in ArcCreate AFF Commands (5 commands from CommandTypes/*.cs)
// -----------------------------------------------------------------------------
float sc_arg_number(const ark_scenecontrol_ext::AcScenecontrolEvent& ev, size_t idx, float def = 0.0f) noexcept {
    if (idx >= ev.args.size()) return def;
    const auto& a = ev.args[idx];
    if (!a.is_string) return a.number_val;
    char* endp = nullptr;
    const float v = std::strtof(a.string_val.c_str(), &endp);
    return (endp && endp != a.string_val.c_str() && std::isfinite(v)) ? v : def;
}

void exec_builtin_trackdisplay(CompilerEnv& env, const ark_scenecontrol_ext::AcScenecontrolEvent& ev) {
    if (!env.trackdisplay_setup) {
        env.trackdisplay_setup = true;
        IrValChan ta; ta.kind = IrValChan::Kind::Key; ta.default_easing_str = "l";
        env.vchans.push_back(std::move(ta));
        env.trackdisplay_alpha_ch = static_cast<uint32_t>(env.vchans.size() - 1);
        env.key_channel_add(env.trackdisplay_alpha_ch, -999999, 1.0f, "l");

        IrValChan da; da.kind = IrValChan::Kind::Key; da.default_easing_str = "l";
        env.vchans.push_back(std::move(da));
        env.trackdisplay_darken_ch = static_cast<uint32_t>(env.vchans.size() - 1);
        env.key_channel_add(env.trackdisplay_darken_ch, -999999, 0.0f, "l");

        static constexpr const char* kTrackParts[] = {
            "track", "extral", "extrar", "edgeextral", "edgeextrar",
            "divideline01", "divideline12", "divideline23", "divideline34", "divideline45",
            "criticalline0", "criticalline1", "criticalline2", "criticalline3", "criticalline4", "criticalline5"
        };
        for (const char* part : kTrackParts) {
            const uint32_t cid = get_builtin_by_key(&env, part);
            env.ctrls[cid].ca = env.make_val_op(IrValChan::Kind::Product, env.ctrls[cid].ca, env.trackdisplay_alpha_ch);
            env.ctrls[cid].en_color = true;
        }
        const uint32_t darken = get_builtin_by_key(&env, "darken");
        env.ctrls[darken].active = env.make_const(1.0f);
        env.ctrls[darken].ca = env.make_val_op(IrValChan::Kind::Product, env.ctrls[darken].ca, env.trackdisplay_darken_ch);
        env.ctrls[darken].en_color = true;
    }

    const int32_t timing = ev.time_ms;
    const int32_t duration = round_i32(sc_arg_number(ev, 0, 0.0f));
    const float alpha = sc_arg_number(ev, 1, 255.0f);
    const float darken_alpha = (std::fabs(alpha - 255.0f) < 1e-4f) ? 0.0f : 255.0f;

    env.key_channel_add(env.trackdisplay_alpha_ch, timing,
                        env.eval_val_compile_time(env.trackdisplay_alpha_ch, timing), "");
    env.key_channel_add(env.trackdisplay_alpha_ch, timing + duration, alpha / 255.0f, "");
    env.key_channel_add(env.trackdisplay_darken_ch, timing,
                        env.eval_val_compile_time(env.trackdisplay_darken_ch, timing), "");
    env.key_channel_add(env.trackdisplay_darken_ch, timing + 250, darken_alpha / 255.0f, "");
}

void exec_builtin_hidegroup(CompilerEnv& env, const ark_scenecontrol_ext::AcScenecontrolEvent& ev) {
    const int32_t timing = ev.time_ms;
    const float hidden = sc_arg_number(ev, 1, 0.0f);
    const uint32_t ng = env.get_or_create_notegroup(ev.timing_group);
    uint32_t ch = env.find_val_by_name(env.ctrls[ng].active, "internal");
    if (ch == kInvalidNode) {
        IrValChan kc;
        kc.kind = IrValChan::Kind::Key;
        kc.name = "internal";
        kc.default_easing_str = "cnsti";
        env.vchans.push_back(std::move(kc));
        ch = static_cast<uint32_t>(env.vchans.size() - 1);
        env.key_channel_add(ch, -999999, 1.0f, "cnsti");
        env.ctrls[ng].active = env.make_val_op(IrValChan::Kind::Product, env.ctrls[ng].active, ch);
    }
    env.key_channel_add(ch, timing, 1.0f - hidden, "");
}

void exec_builtin_groupalpha(CompilerEnv& env, const ark_scenecontrol_ext::AcScenecontrolEvent& ev) {
    const int32_t timing = ev.time_ms;
    const int32_t duration = round_i32(sc_arg_number(ev, 0, 0.0f));
    const float alpha = sc_arg_number(ev, 1, 255.0f);
    const uint32_t ng = env.get_or_create_notegroup(ev.timing_group);
    uint32_t ch = env.find_val_by_name(env.ctrls[ng].ca, "internal");
    if (ch == kInvalidNode) {
        IrValChan kc;
        kc.kind = IrValChan::Kind::Key;
        kc.name = "internal";
        kc.default_easing_str = "l";
        env.vchans.push_back(std::move(kc));
        ch = static_cast<uint32_t>(env.vchans.size() - 1);
        env.key_channel_add(ch, -999999, 1.0f, "l");
        env.ctrls[ng].ca = env.make_val_op(IrValChan::Kind::Product, env.ctrls[ng].ca, ch);
        env.ctrls[ng].en_color = true;
    }
    env.key_channel_add(ch, timing, env.eval_val_compile_time(ch, timing), "");
    env.key_channel_add(ch, timing + duration, alpha / 255.0f, "");
}

void exec_builtin_enwidenlanes(CompilerEnv& env, const ark_scenecontrol_ext::AcScenecontrolEvent& ev) {
    if (!env.enwidenlanes_setup) {
        env.enwidenlanes_setup = true;
        IrValChan kc;
        kc.kind = IrValChan::Kind::Key;
        kc.default_easing_str = "l";
        env.vchans.push_back(std::move(kc));
        env.enwidenlanes_ch = static_cast<uint32_t>(env.vchans.size() - 1);
        env.key_channel_add(env.enwidenlanes_ch, -999999, 0.0f, "l");

        const uint32_t f = env.enwidenlanes_ch;
        const uint32_t one = env.make_const(1.0f);
        const uint32_t alpha = env.make_val_op(IrValChan::Kind::Sum, env.make_val_op(IrValChan::Kind::Negate, f), one);
        const uint32_t pos_y = env.make_val_op(IrValChan::Kind::Product, env.make_const(-100.0f), alpha);

        static constexpr const char* kActivate[] = {
            "extral", "extrar", "criticalline0", "criticalline5",
            "divideline01", "divideline45", "edgeextral", "edgeextrar"
        };
        for (const char* name : kActivate) {
            const uint32_t cid = get_builtin_by_key(&env, name);
            env.ctrls[cid].active = env.make_const(1.0f);
            env.ctrls[cid].ca = env.make_val_op(IrValChan::Kind::Product, env.ctrls[cid].ca, f);
            env.ctrls[cid].en_color = true;
        }
        const uint32_t extra_l = get_builtin_by_key(&env, "extral");
        const uint32_t extra_r = get_builtin_by_key(&env, "extrar");
        env.ctrls[extra_l].ty = env.make_val_op(IrValChan::Kind::Sum, env.ctrls[extra_l].ty, pos_y);
        env.ctrls[extra_l].en_pos = true;
        env.ctrls[extra_r].ty = env.make_val_op(IrValChan::Kind::Sum, env.ctrls[extra_r].ty, pos_y);
        env.ctrls[extra_r].en_pos = true;

        const uint32_t track = get_builtin_by_key(&env, "track");
        env.ctrls[track].edge_l = env.make_val_op(IrValChan::Kind::Product, env.ctrls[track].edge_l, alpha);
        env.ctrls[track].edge_r = env.make_val_op(IrValChan::Kind::Product, env.ctrls[track].edge_r, alpha);
        env.ctrls[track].en_track = true;

        env.ctx_lane_to = env.make_val_op(IrValChan::Kind::Sum, env.ctx_lane_to, f);
        env.ctx_lane_from = env.make_val_op(IrValChan::Kind::Sum, env.ctx_lane_from,
                                            env.make_val_op(IrValChan::Kind::Negate, f));
        env.context_referenced = true;

        const uint32_t beatlines = get_builtin_by_key(&env, "beatlines");
        const uint32_t half_f = env.make_val_op(IrValChan::Kind::Product, f, env.make_const(0.5f));
        const uint32_t scale_fac = env.make_val_op(IrValChan::Kind::Sum, half_f, env.make_const(1.0f));
        env.ctrls[beatlines].sx = env.make_val_op(IrValChan::Kind::Product, env.ctrls[beatlines].sx, scale_fac);
        env.ctrls[beatlines].en_pos = true;
    }

    const int32_t timing = ev.time_ms;
    const int32_t duration = round_i32(sc_arg_number(ev, 0, 0.0f));
    const float toggle = (sc_arg_number(ev, 1, 0.0f) >= 0.5f) ? 1.0f : 0.0f;
    env.key_channel_add(env.enwidenlanes_ch, timing, env.eval_val_compile_time(env.enwidenlanes_ch, timing), "");
    env.key_channel_add(env.enwidenlanes_ch, timing + duration, toggle, "");
}

void exec_builtin_enwidencamera(CompilerEnv& env, const ark_scenecontrol_ext::AcScenecontrolEvent& ev) {
    if (!env.enwidencamera_setup) {
        env.enwidencamera_setup = true;
        IrValChan kc;
        kc.kind = IrValChan::Kind::Key;
        kc.default_easing_str = "l";
        env.vchans.push_back(std::move(kc));
        env.enwidencamera_ch = static_cast<uint32_t>(env.vchans.size() - 1);
        env.key_channel_add(env.enwidencamera_ch, -999999, 0.0f, "l");

        const uint32_t f = env.enwidencamera_ch;
        const uint32_t is16 = env.make_val_op(IrValChan::Kind::CtxIs16By9);
        const uint32_t ypos = env.make_val_op(
            IrValChan::Kind::Sum,
            env.make_val_op(IrValChan::Kind::Product, is16, env.make_const(1.5f)),
            env.make_const(3.0f));

        const uint32_t cam = get_builtin_by_key(&env, "gameplaycamera");
        env.ctrls[cam].ty = env.make_val_op(IrValChan::Kind::Sum, env.ctrls[cam].ty,
                                            env.make_val_op(IrValChan::Kind::Product, f, env.make_const(4.5f)));
        env.ctrls[cam].tz = env.make_val_op(IrValChan::Kind::Sum, env.ctrls[cam].tz,
                                            env.make_val_op(IrValChan::Kind::Product, f, ypos));
        env.ctrls[cam].en_pos = true;

        const uint32_t skyline = get_builtin_by_key(&env, "skyinputline");
        const uint32_t skylabel = get_builtin_by_key(&env, "skyinputlabel");
        const uint32_t sky_dy = env.make_val_op(IrValChan::Kind::Product, f, env.make_const(2.745f));
        env.ctrls[skyline].ty = env.make_val_op(IrValChan::Kind::Sum, env.ctrls[skyline].ty, sky_dy);
        env.ctrls[skyline].en_pos = true;
        env.ctrls[skylabel].ty = env.make_val_op(IrValChan::Kind::Sum, env.ctrls[skylabel].ty, sky_dy);
        env.ctrls[skylabel].en_pos = true;

        const uint32_t single_l = get_builtin_by_key(&env, "singlelinel");
        const uint32_t single_r = get_builtin_by_key(&env, "singleliner");
        const uint32_t sdx = env.make_val_op(IrValChan::Kind::Product, f, env.make_const(5.0f));
        env.ctrls[single_l].tx = env.make_val_op(IrValChan::Kind::Sum, env.ctrls[single_l].tx, sdx);
        env.ctrls[single_l].en_pos = true;
        env.ctrls[single_r].tx = env.make_val_op(IrValChan::Kind::Sum, env.ctrls[single_r].tx,
                                                 env.make_val_op(IrValChan::Kind::Negate, sdx));
        env.ctrls[single_r].en_pos = true;
    }

    const int32_t timing = ev.time_ms;
    const int32_t duration = round_i32(sc_arg_number(ev, 0, 0.0f));
    const float toggle = (sc_arg_number(ev, 1, 0.0f) >= 0.5f) ? 1.0f : 0.0f;
    env.key_channel_add(env.enwidencamera_ch, timing, env.eval_val_compile_time(env.enwidencamera_ch, timing), "");
    env.key_channel_add(env.enwidencamera_ch, timing + duration, toggle, "");
}

// -----------------------------------------------------------------------------
// Metatable & sandbox registration
// -----------------------------------------------------------------------------
void register_metatable(lua_State* L, const char* name, const luaL_Reg* funcs) {
    luaL_newmetatable(L, name);
    luaL_setfuncs(L, funcs, 0);
    // Lock metatable so user Lua cannot tamper with internal C++ bindings.
    lua_pushliteral(L, "protected");
    lua_setfield(L, -2, "__metatable");
    lua_pop(L, 1);
}

void setup_sandbox_vm(lua_State* L, CompilerEnv* env) {
    // Store CompilerEnv pointer in registry.
    lua_pushlightuserdata(L, env);
    lua_rawsetp(L, LUA_REGISTRYINDEX, &kEnvRegKey);

    // Load strictly safe stdlib subset ONLY (zero io/os/debug/package/coroutine).
    luaL_requiref(L, LUA_GNAME, luaopen_base, 1);
    lua_pop(L, 1);
    luaL_requiref(L, LUA_MATHLIBNAME, luaopen_math, 1);
    lua_pop(L, 1);
    luaL_requiref(L, LUA_STRLIBNAME, luaopen_string, 1);
    lua_pop(L, 1);
    luaL_requiref(L, LUA_TABLIBNAME, luaopen_table, 1);
    lua_pop(L, 1);
    luaL_requiref(L, LUA_UTF8LIBNAME, luaopen_utf8, 1);
    lua_pop(L, 1);

    // Strip unsafe globals from base.
    static constexpr const char* kForbiddenGlobals[] = {
        "dofile", "loadfile", "load", "collectgarbage", "io", "os", "debug", "package", "coroutine"
    };
    for (const char* g : kForbiddenGlobals) {
        lua_pushnil(L);
        lua_setglobal(L, g);
    }

    // Install hardened setmetatable & confined require.
    lua_pushcfunction(L, lua_safe_setmetatable);
    lua_setglobal(L, "setmetatable");
    lua_pushcfunction(L, lua_confined_require);
    lua_setglobal(L, "require");

    // Register ArcCreate metatables.
    static const luaL_Reg kXYMt[] = {
        {"__index", xy_index}, {"__newindex", xy_newindex},
        {"__add", xy_add}, {"__sub", xy_sub}, {"__unm", xy_unm}, {"__mul", xy_mul}, {"__div", xy_div},
        {nullptr, nullptr}
    };
    static const luaL_Reg kXYZMt[] = {
        {"__index", xyz_index}, {"__newindex", xyz_newindex},
        {"__add", xyz_add}, {"__sub", xyz_sub}, {"__unm", xyz_unm}, {"__mul", xyz_mul},
        {nullptr, nullptr}
    };
    static const luaL_Reg kRGBAMt[] = {{"__index", rgba_index}, {nullptr, nullptr}};
    static const luaL_Reg kHSVAMt[] = {{"__index", hsva_index}, {nullptr, nullptr}};
    static const luaL_Reg kConvMt[] = {{"__index", conv_index}, {nullptr, nullptr}};
    static const luaL_Reg kValChanMt[] = {
        {"__index", vchan_index}, {"__newindex", vchan_newindex},
        {"__add", vchan_add}, {"__sub", vchan_sub}, {"__mul", vchan_mul},
        {"__div", vchan_div}, {"__mod", vchan_mod}, {"__unm", vchan_unm},
        {nullptr, nullptr}
    };
    static const luaL_Reg kStrChanMt[] = {{"__index", schan_index}, {nullptr, nullptr}};
    static const luaL_Reg kTxtChanMt[] = {{"__index", tchan_index}, {"__concat", tchan_concat}, {nullptr, nullptr}};
    static const luaL_Reg kTrigMt[] = {{"__index", trig_index}, {nullptr, nullptr}};
    static const luaL_Reg kCtrlMt[] = {{"__index", ctrl_index}, {"__newindex", ctrl_newindex}, {nullptr, nullptr}};
    static const luaL_Reg kPostMt[] = {{"__index", post_index}, {nullptr, nullptr}};
    static const luaL_Reg kSceneMt[] = {{"__index", scene_index}, {nullptr, nullptr}};
    static const luaL_Reg kCtxMt[] = {{"__index", context_index}, {"__newindex", context_newindex}, {nullptr, nullptr}};
    static const luaL_Reg kChanBMt[] = {{"__index", chan_builder_index}, {nullptr, nullptr}};
    static const luaL_Reg kStrBMt[] = {{"__index", str_builder_index}, {nullptr, nullptr}};
    static const luaL_Reg kTxtBMt[] = {{"__index", txt_builder_index}, {nullptr, nullptr}};
    static const luaL_Reg kTrigBMt[] = {{"__index", trig_builder_index}, {nullptr, nullptr}};
    static const luaL_Reg kTrigChanBMt[] = {{"__index", tchan_builder_index}, {nullptr, nullptr}};

    register_metatable(L, kMtXY, kXYMt);
    register_metatable(L, kMtXYZ, kXYZMt);
    register_metatable(L, kMtRGBA, kRGBAMt);
    register_metatable(L, kMtHSVA, kHSVAMt);
    register_metatable(L, kMtConvert, kConvMt);
    register_metatable(L, kMtValChan, kValChanMt);
    register_metatable(L, kMtStrChan, kStrChanMt);
    register_metatable(L, kMtTxtChan, kTxtChanMt);
    register_metatable(L, kMtTrigger, kTrigMt);
    register_metatable(L, kMtCtrl, kCtrlMt);
    register_metatable(L, kMtScene, kSceneMt);
    register_metatable(L, kMtPost, kPostMt);
    register_metatable(L, kMtContext, kCtxMt);
    register_metatable(L, kMtChanBuilder, kChanBMt);
    register_metatable(L, kMtStrBuilder, kStrBMt);
    register_metatable(L, kMtTxtBuilder, kTxtBMt);
    register_metatable(L, kMtTrigBuilder, kTrigBMt);
    register_metatable(L, kMtTrigChanBuilder, kTrigChanBMt);

    // Expose ArcCreate globals (ZERO ark.* APIs!).
    lua_pushcfunction(L, lua_make_xy); lua_setglobal(L, "xy");
    lua_pushcfunction(L, lua_make_xyz); lua_setglobal(L, "xyz");
    lua_pushcfunction(L, lua_make_rgba); lua_setglobal(L, "rgba");
    lua_pushcfunction(L, lua_make_hsva); lua_setglobal(L, "hsva");
    lua_pushcfunction(L, lua_to_number); lua_setglobal(L, "toNumber");
    lua_pushcfunction(L, lua_to_bool); lua_setglobal(L, "toBool");
    lua_pushcfunction(L, lua_log_info); lua_setglobal(L, "log");
    lua_pushcfunction(L, lua_log_info); lua_setglobal(L, "print");
    lua_pushcfunction(L, lua_log_info); lua_setglobal(L, "notify");
    lua_pushcfunction(L, lua_log_warn); lua_setglobal(L, "notifyWarn");
    lua_pushcfunction(L, lua_log_error); lua_setglobal(L, "notifyError");
    lua_pushcfunction(L, lua_add_scenecontrol); lua_setglobal(L, "addScenecontrol");

    auto push_singleton = [&](const char* global_name, const char* mt) {
        (void)lua_newuserdatauv(L, 1, 0);
        luaL_setmetatable(L, mt);
        lua_setglobal(L, global_name);
    };
    push_singleton("Convert", kMtConvert);
    push_singleton("Channel", kMtChanBuilder);
    push_singleton("StringChannel", kMtStrBuilder);
    push_singleton("TextChannel", kMtTxtBuilder);
    push_singleton("Trigger", kMtTrigBuilder);
    push_singleton("TriggerChannel", kMtTrigChanBuilder);
    push_singleton("Scene", kMtScene);
    push_singleton("PostProcessing", kMtPost);
    push_singleton("Context", kMtContext);

    // Arm instruction-limit watchdog hook.
    lua_sethook(L, &instruction_hook, LUA_MASKCOUNT, static_cast<int>(kHookStep));
}

// Only trivial locals may be live across Lua errors in these C frames.
// Both call descriptors and all owned buffers live outside lua_pcall.
int setup_protected(lua_State* L) {
    auto* env = static_cast<CompilerEnv*>(lua_touserdata(L, 1));
    lua_settop(L, 0);
    setup_sandbox_vm(L, env);
    return 0;
}

const char* lua_error_message(lua_State* L) noexcept {
    // Converting a number to a string can allocate outside the protected frame.
    return lua_type(L, -1) == LUA_TSTRING ? lua_tostring(L, -1) : "non-string Lua error";
}

struct EventCall {
    const ark_scenecontrol_ext::AcScenecontrolEvent* event;
    RegisteredScCommand command;
    BoundedAllocState* allocator;
};

int dispatch_event_protected(lua_State* L) {
    const auto* call = static_cast<const EventCall*>(lua_touserdata(L, 1));
    const auto& ev = *call->event;
    lua_rawgeti(L, LUA_REGISTRYINDEX, call->command.lua_func_ref);

    // Build event table matching LuaScenecontrol.cs (both PascalCase & camelCase fields!)
    lua_createtable(L, 0, 8);
    lua_pushinteger(L, ev.time_ms);
    lua_pushvalue(L, -1);
    lua_setfield(L, -3, "timing");
    lua_setfield(L, -2, "Timing");

    lua_pushinteger(L, ev.timing_group);
    lua_pushvalue(L, -1);
    lua_setfield(L, -3, "timingGroup");
    lua_setfield(L, -2, "TimingGroup");

    lua_pushlstring(L, ev.type_name.data(), ev.type_name.size());
    lua_pushvalue(L, -1);
    lua_setfield(L, -3, "type");
    lua_setfield(L, -2, "Type");

    const int total_args = std::max<int>(call->command.arg_count, static_cast<int>(ev.args.size()));
    lua_createtable(L, total_args, 0);
    for (int i = 0; i < total_args; ++i) {
        if (static_cast<size_t>(i) < ev.args.size()) {
            const auto& a = ev.args[static_cast<size_t>(i)];
            if (a.is_string) {
                call->allocator->stage = ScLuaAllocationStage::EventString;
                lua_pushlstring(L, a.string_val.data(), a.string_val.size());
                call->allocator->stage = ScLuaAllocationStage::EventTable;
            } else {
                lua_pushnumber(L, a.number_val);
            }
        } else {
            lua_pushliteral(L, "");
        }
        lua_rawseti(L, -2, i + 1);
    }
    lua_pushvalue(L, -1);
    lua_setfield(L, -3, "args");
    lua_setfield(L, -2, "Args");

    call->allocator->stage = ScLuaAllocationStage::Script;
    lua_call(L, 1, 0);
    return 0;
}

// Store the dependency list and graph in a single atomically replaced record.
// Module names have already been normalized and cannot contain line breaks.
bool read_cache(const fs::path& path, const CompilerEnv& env, ScLuaCompileResult& res) {
    std::error_code ec;
    if (!fs::is_regular_file(path, ec) || fs::is_symlink(path, ec) ||
        fs::file_size(path, ec) > kMaxScJsonBytes + kMaxScTotalTextBytes) return false;
    std::ifstream in(path, std::ios::binary);
    std::string line;
    if (!std::getline(in, line) || line != "SC2 " + res.content_hash) return false;
    for (;;) {
        if (!std::getline(in, line)) return false;
        if (line.empty()) break;
        if (line.size() < 34 || line[32] != ' ') return false;
        std::string name, source, error;
        const auto rel = std::string_view(line).substr(33);
        if (!sanitize_module_relpath(rel, &name) || name != rel ||
            !read_confined_lua_file(env, name, &source, &error) ||
            module_digest(source) != line.substr(0, 32)) return false;
    }
    std::string json(std::istreambuf_iterator<char>(in), {});
    std::string error;
    if (in.bad() || !ScGraph::parse_sc_json(json, &res.graph, &error)) return false;
    if (env.opts->export_json) res.exported_json = std::move(json);
    res.cache_hit = true;
    res.ok = true;
    return true;
}

void write_cache(const fs::path& path, const CompilerEnv& env, const ScLuaCompileResult& res) {
    std::error_code ec;
    fs::create_directories(path.parent_path(), ec);
    if (ec) return;
    static std::atomic<uint64_t> sequence{};
    auto tmp = path;
    tmp += "." + std::to_string(sequence.fetch_add(1, std::memory_order_relaxed)) + ".tmp";
    if (fs::is_symlink(tmp, ec)) return;
    std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
    if (!out) return;
    out << "SC2 " << res.content_hash << '\n';
    for (const auto& [name, digest] : env.disk_modules) out << digest << ' ' << name << '\n';
    out << '\n' << res.exported_json;
    out.close();
    if (out) {
        fs::rename(tmp, path, ec);
        if (!ec) return;
    }
    fs::remove(tmp, ec);
}

bool read_file_if_present(const fs::path& p, size_t max_bytes, std::string* out, std::string* err) {
    std::error_code ec;
    if (fs::is_symlink(p, ec)) {
        *err = "Symlink forbidden in Scenecontrol directory";
        return false;
    }
    if (!fs::is_regular_file(p, ec)) return true;
    const uintmax_t sz = fs::file_size(p, ec);
    if (ec || sz > max_bytes) {
        *err = "Scenecontrol Lua script exceeds size limit";
        return false;
    }
    std::ifstream ifs(p, std::ios::binary);
    if (!ifs) {
        *err = "Failed to open Scenecontrol Lua script";
        return false;
    }
    out->assign(std::istreambuf_iterator<char>(ifs), std::istreambuf_iterator<char>());
    return true;
}

} // namespace

std::string ScenecontrolLuaCompiler::compute_input_hash(const ScLuaCompileOptions& opts) {
    Hash128 h;
    h.update("ark.sc.lua.v3");
    if (opts.document) {
        h.update(std::to_string(opts.document->content_fingerprint));
    }
    h.update(std::to_string(opts.memory_limit_bytes));
    h.update(std::to_string(opts.instruction_limit));
    h.update(std::to_string(opts.max_module_bytes));
    h.update(opts.chart_stem);
    h.update(opts.init_lua_source);
    h.update(opts.chart_lua_source);
    h.update(opts.song_title);
    h.update(opts.song_composer);
    h.update(opts.difficulty_name);

    // Deterministic order for virtual modules.
    std::vector<std::string> mod_keys;
    mod_keys.reserve(opts.virtual_modules.size());
    for (const auto& [k, _] : opts.virtual_modules) mod_keys.push_back(k);
    std::sort(mod_keys.begin(), mod_keys.end());
    for (const auto& k : mod_keys) {
        h.update(k);
        h.update(opts.virtual_modules.at(k));
    }

    for (const auto& ev : opts.aff_events) {
        h.update(std::to_string(ev.time_ms));
        h.update(std::to_string(ev.timing_group));
        h.update(ev.type_name);
        for (const auto& a : ev.args) {
            h.update(a.is_string ? ("S:" + a.string_val) : ("N:" + fmt_float(a.number_val)));
        }
    }
    return h.hex();
}

ScLuaCompileResult ScenecontrolLuaCompiler::compile(const ScLuaCompileOptions& opts) {
    ScLuaCompileResult res;

    // Bound argument processing before copying inputs for hashing or sorting.
    const size_t budget = opts.memory_limit_bytes ? opts.memory_limit_bytes : kDefaultScLuaMemoryLimitBytes;
    for (const auto& ev : opts.aff_events) {
        if (ev.args.size() > kMaxCommandArgs || ev.type_name.size() > budget) {
            res.error = "Scenecontrol event exceeds argument budget";
            return res;
        }
        size_t remaining = budget - ev.type_name.size();
        for (const auto& arg : ev.args) {
            const size_t n = arg.is_string ? arg.string_val.size() : sizeof(lua_Number);
            if (n > remaining) {
                res.error = "Scenecontrol event exceeds byte budget";
                return res;
            }
            remaining -= n;
        }
    }

    // Resolve on-disk init.lua & <chart_stem>.lua if in-memory sources were not provided.
    std::string init_src = opts.init_lua_source;
    std::string chart_src = opts.chart_lua_source;

    CompilerEnv env;
    env.opts = &opts;
    if (opts.timeline) {
        env.timeline = opts.timeline;
    } else if (opts.document) {
        env.owned_timeline.build(*opts.document);
        env.timeline = &env.owned_timeline;
    }
    env.instruction_limit = opts.instruction_limit > 0 ? opts.instruction_limit : kDefaultScLuaInstructionLimit;

    if (!opts.scenecontrol_dir.empty()) {
        std::error_code ec;
        const fs::path sc_dir = path_from_utf8(opts.scenecontrol_dir);
        if (fs::is_directory(sc_dir, ec) && !fs::is_symlink(sc_dir, ec)) {
            env.canonical_sc_dir = fs::weakly_canonical(sc_dir, ec);
            env.has_sc_dir = !ec;
            if (env.has_sc_dir) {
                if (init_src.empty()) {
                    if (!read_file_if_present(env.canonical_sc_dir / "init.lua",
                                              opts.max_module_bytes, &init_src, &res.error)) {
                        return res;
                    }
                }
                if (chart_src.empty() && !opts.chart_stem.empty()) {
                    std::string safe_stem;
                    if (sanitize_module_relpath(opts.chart_stem, &safe_stem)) {
                        if (!read_file_if_present(env.canonical_sc_dir / path_from_utf8(safe_stem),
                                                  opts.max_module_bytes, &chart_src, &res.error)) {
                            return res;
                        }
                    }
                }
            }
        }
    }

    // Compute content hash including loaded disk sources for cache lookup.
    ScLuaCompileOptions hash_opts = opts;
    hash_opts.init_lua_source = init_src;
    hash_opts.chart_lua_source = chart_src;
    res.content_hash = compute_input_hash(hash_opts);

    const bool use_cache = opts.enable_cache && !opts.cache_dir.empty();
    fs::path cache_file;
    if (use_cache) {
        cache_file = path_from_utf8(opts.cache_dir) / (res.content_hash + ".sc-cache");
        if (!opts.allow_growth && read_cache(cache_file, env, res)) return res;
    }

    // Initialize context defaults (LaneFrom = 1, LaneTo = 4).
    env.ctx_lane_from = env.make_const(1.0f);
    env.ctx_lane_to = env.make_const(4.0f);

    // Spawn isolated short-lived Lua 5.4.7 VM with bounded memory allocator.
    BoundedAllocState alloc_state;
    alloc_state.allow_growth = opts.allow_growth;
    alloc_state.limit = opts.memory_limit_bytes > 0 ? opts.memory_limit_bytes : kDefaultScLuaMemoryLimitBytes;

    lua_State* L = lua_newstate(&bounded_lua_alloc, &alloc_state);
    if (!L) {
        res.error = "Failed to create isolated Scenecontrol Lua VM";
        return res;
    }

    struct LuaGuard {
        lua_State* state;
        ~LuaGuard() {
            if (state) lua_close(state);
        }
    } guard{L};

    env.L = L;
    alloc_state.stage = ScLuaAllocationStage::Setup;
    lua_pushcfunction(L, setup_protected);
    lua_pushlightuserdata(L, &env);
    if (lua_pcall(L, 1, 0, 0) != LUA_OK) {
        res.error = std::string("Lua initialization failed: ") + lua_error_message(L);
        res.peak_memory_bytes = alloc_state.peak;
        return res;
    }
    alloc_state.stage = ScLuaAllocationStage::Script;

    auto run_chunk = [&](const std::string& src, const char* chunk_name) -> bool {
        if (src.empty()) return true;
        if (static_cast<unsigned char>(src[0]) == 0x1Bu) {
            res.error = "Binary Lua bytecode is forbidden in Scenecontrol";
            return false;
        }
        const int load_rc = luaL_loadbufferx(L, src.data(), src.size(), chunk_name, "t");
        if (load_rc != LUA_OK) {
            const char* msg = lua_error_message(L);
            res.error = msg ? msg : "Lua syntax error";
            lua_pop(L, 1);
            return false;
        }
        const int call_rc = lua_pcall(L, 0, 0, 0);
        if (call_rc != LUA_OK) {
            const char* msg = lua_error_message(L);
            res.error = msg ? msg : "Lua runtime error";
            lua_pop(L, 1);
            return false;
        }
        return true;
    };

    // Execution order matches ArcCreate ScenecontrolLuaEnvironment.cs:
    // 1. init.lua
    // 2. <chart_stem>.lua
    // 3. AFF ScenecontrolEvents in chronological order
    if (!run_chunk(init_src, "@init.lua") || !run_chunk(chart_src, "@chart.lua")) {
        res.instructions_executed = env.instructions;
        res.peak_memory_bytes = alloc_state.peak;
        res.logs = std::move(env.logs);
        return res;
    }

    std::vector<ark_scenecontrol_ext::AcScenecontrolEvent> sorted_events = opts.aff_events;
    std::stable_sort(sorted_events.begin(), sorted_events.end(),
                     [](const auto& a, const auto& b) { return a.time_ms < b.time_ms; });

    for (const auto& ev : sorted_events) {
        if (ev.type_name == "trackdisplay") {
            exec_builtin_trackdisplay(env, ev);
        } else if (ev.type_name == "hidegroup") {
            exec_builtin_hidegroup(env, ev);
        } else if (ev.type_name == "groupalpha") {
            exec_builtin_groupalpha(env, ev);
        } else if (ev.type_name == "enwidenlanes") {
            exec_builtin_enwidenlanes(env, ev);
        } else if (ev.type_name == "enwidencamera") {
            exec_builtin_enwidencamera(env, ev);
        } else if (auto it = env.lua_commands.find(ev.type_name); it != env.lua_commands.end()) {
            EventCall call{&ev, it->second, &alloc_state};
            alloc_state.stage = ScLuaAllocationStage::EventTable;
            lua_pushcfunction(L, dispatch_event_protected);
            lua_pushlightuserdata(L, &call);
            if (lua_pcall(L, 1, 0, 0) != LUA_OK) {
                const char* msg = lua_error_message(L);
                res.error = "Scenecontrol command '" + ev.type_name + "' failed: " +
                            std::string(msg ? msg : "unknown error");
                lua_pop(L, 1);
                res.instructions_executed = env.instructions;
                res.peak_memory_bytes = alloc_state.peak;
                res.logs = std::move(env.logs);
                return res;
            }
        }
    }

    // Close the isolated Lua VM immediately BEFORE compiling ScGraph!
    lua_close(guard.state);
    guard.state = nullptr;
    env.L = nullptr;

    res.instructions_executed = env.instructions;
    res.peak_memory_bytes = alloc_state.peak;
    res.logs = std::move(env.logs);

    const std::vector<ScUnitSpec> units = env.emit_units();
    if (!ScGraph::compile_units(units, &res.graph, &res.error)) {
        return res;
    }

    if (opts.export_json || (use_cache && env.cacheable)) {
        res.exported_json = res.graph.to_json();
        if (use_cache && env.cacheable) write_cache(cache_file, env, res);
        if (!opts.export_json) {
            res.exported_json.clear();
            res.exported_json.shrink_to_fit();
        }
    }

    res.ok = true;
    return res;
}

} // namespace ark_scenecontrol
