#include "sc_graph.hpp"

#include <algorithm>
#include <cctype>
#include <cfloat>
#include <climits>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <utility>

namespace ark_scenecontrol {

namespace {

constexpr float kPi = 3.14159265358979323846f;

inline bool is_finite_double(double v) noexcept {
    return std::isfinite(v);
}

inline bool is_finite_float(float v) noexcept {
    return std::isfinite(v);
}

inline double round_half_even(double v) noexcept {
    const double floored = std::floor(v);
    const double diff = v - floored;
    if (diff < 0.5) return floored;
    if (diff > 0.5) return floored + 1.0;
    const double half = floored * 0.5;
    return (half == std::floor(half)) ? floored : (floored + 1.0);
}

inline int32_t round_to_int_unity(float v) noexcept {
    if (!is_finite_float(v)) return 0;
    const double r = round_half_even(static_cast<double>(v));
    if (r <= static_cast<double>(INT32_MIN)) return INT32_MIN;
    if (r >= static_cast<double>(INT32_MAX)) return INT32_MAX;
    return static_cast<int32_t>(r);
}

inline int32_t trigger_duration(float value) noexcept {
    if (!(value > 1.0f)) return 1;
    if (value >= static_cast<float>(INT32_MAX)) return INT32_MAX;
    return static_cast<int32_t>(value);
}

inline bool as_exact_i32(double v, int32_t* out) noexcept {
    if (!is_finite_double(v)) return false;
    if (v < static_cast<double>(INT32_MIN) || v > static_cast<double>(INT32_MAX)) return false;
    const double trunc_v = std::trunc(v);
    if (trunc_v != v) return false;
    if (out) *out = static_cast<int32_t>(trunc_v);
    return true;
}

inline float eval_out_bounce(float start, float end, float x) noexcept {
    constexpr float kN1 = 7.5625f;
    constexpr float kD1 = 2.75f;
    float f = 0.0f;
    if (x < 1.0f / kD1) {
        f = 1.0f * x * x;
    } else if (x < 2.0f / kD1) {
        const float t = x - (1.5f / kD1);
        f = (1.0f * t * t) + 0.75f;
    } else if (x < 2.5f / kD1) {
        const float t = x - (2.25f / kD1);
        f = (1.0f * t * t) + 0.9375f;
    } else {
        const float t = x - (2.625f / kD1);
        f = (kN1 * t * t) + 0.984375f;
    }
    return start + ((end - start) * f);
}

// Keijiro Takahashi 1D Perlin + fBm matching ArcCreate NoiseChannel.cs verbatim.
constexpr int32_t kPerlinPerm[257] = {
    151,160,137,91,90,15,
    131,13,201,95,96,53,194,233,7,225,140,36,103,30,69,142,8,99,37,240,21,10,23,
    190,6,148,247,120,234,75,0,26,197,62,94,252,219,203,117,35,11,32,57,177,33,
    88,237,149,56,87,174,20,125,136,171,168,68,175,74,165,71,134,139,48,27,166,
    77,146,158,231,83,111,229,122,60,211,133,230,220,105,92,41,55,46,245,40,244,
    102,143,54,65,25,63,161,1,216,80,73,209,76,132,187,208,89,18,169,200,196,
    135,130,116,188,159,86,164,100,109,198,173,186,3,64,52,217,226,250,124,123,
    5,202,38,147,118,126,255,82,85,212,207,206,59,227,47,16,58,17,182,189,28,42,
    223,183,170,213,119,248,152,2,44,154,163,70,221,153,101,155,167,43,172,9,
    129,22,39,253,19,98,108,110,79,113,224,232,178,185,112,104,218,246,97,228,
    251,34,242,193,238,210,144,12,191,179,162,241,81,51,145,235,249,14,239,107,
    49,192,214,31,181,199,106,157,184,84,204,176,115,121,50,45,127,4,150,254,
    138,236,205,93,222,114,67,29,24,72,243,141,128,195,78,66,215,61,156,180,
    151
};

inline float perlin_fade(float t) noexcept {
    return t * t * t * (t * (t * 6.0f - 15.0f) + 10.0f);
}

inline float perlin_grad(int32_t hash, float x) noexcept {
    return (hash & 1) == 0 ? x : -x;
}

inline float perlin_noise_1d(float x) noexcept {
    const float fl = std::floor(x);
    if (!is_finite_float(fl)) return 0.0f;
    const int32_t xi = static_cast<int32_t>(std::fmod(fl, 256.0f)) & 0xFF;
    const float xf = x - fl;
    const float u = perlin_fade(xf);
    const float a = perlin_grad(kPerlinPerm[xi], xf);
    const float b = perlin_grad(kPerlinPerm[xi + 1], xf - 1.0f);
    return (a + u * (b - a)) * 2.0f;
}

inline float perlin_fbm_1d(float x, int32_t octaves) noexcept {
    float f = 0.0f;
    float w = 0.5f;
    for (int32_t i = 0; i < octaves; ++i) {
        f += w * perlin_noise_1d(x);
        x *= 2.0f;
        w *= 0.5f;
    }
    return f;
}

// Mono/.NET System.Random(int32_t seed) exact implementation.
void random_init(ScRandomState& st, int32_t seed) noexcept {
    st.seed = seed;
    st.seed_array.fill(0);
    const int32_t subtraction = (seed == INT32_MIN) ? INT32_MAX : (seed < 0 ? -seed : seed);
    int32_t mj = 161803398 - subtraction;
    st.seed_array[55] = mj;
    int32_t mk = 1;
    for (int i = 1; i < 55; ++i) {
        const int ii = (21 * i) % 55;
        st.seed_array[ii] = mk;
        mk = mj - mk;
        if (mk < 0) mk += INT32_MAX;
        mj = st.seed_array[ii];
    }
    for (int k = 1; k < 5; ++k) {
        for (int i = 1; i < 56; ++i) {
            st.seed_array[i] -= st.seed_array[1 + (i + 30) % 55];
            if (st.seed_array[i] < 0) st.seed_array[i] += INT32_MAX;
        }
    }
    st.inext = 0;
    st.inextp = 21;
}

double random_next_double(ScRandomState& st) noexcept {
    int32_t loc_inext = st.inext + 1;
    int32_t loc_inextp = st.inextp + 1;
    if (loc_inext >= 56) loc_inext = 1;
    if (loc_inextp >= 56) loc_inextp = 1;
    int32_t ret = st.seed_array[loc_inext] - st.seed_array[loc_inextp];
    if (ret == INT32_MAX) --ret;
    if (ret < 0) ret += INT32_MAX;
    st.seed_array[loc_inext] = ret;
    st.inext = loc_inext;
    st.inextp = loc_inextp;
    return static_cast<double>(ret) * (1.0 / static_cast<double>(INT32_MAX));
}

// Controller module mask bits.
enum ScModMask : uint32_t {
    kModPosition = 1u << 0,
    kModColor = 1u << 1,
    kModLayer = 1u << 2,
    kModText = 1u << 3,
    kModNoteGroup = 1u << 4,
    kModDropRate = 1u << 5,
    kModCamera = 1u << 6,
    kModRect = 1u << 7,
    kModTexture = 1u << 8,
    kModTrack = 1u << 9,
};

uint32_t controller_modules_for_type(std::string_view type) noexcept {
    if (!type.empty() && type.front() == '$') type.remove_prefix(1);
    if (type == "camera") return kModPosition | kModCamera;
    if (type == "beatlines") return kModPosition;
    if (type.starts_with("tg.")) return kModPosition | kModColor | kModNoteGroup;
    if (type == "track") return kModPosition | kModColor | kModLayer | kModTexture | kModTrack;
    if (type.starts_with("image.")) return kModPosition | kModColor | kModRect;
    if (type.starts_with("sprite.")) return kModPosition | kModColor | kModLayer | kModTexture;
    if (type.starts_with("text.")) return kModPosition | kModColor | kModText | kModRect;
    if (type.starts_with("canvas.")) return kModPosition | kModLayer | kModRect;

    static constexpr std::string_view kTexts[] = {
        "combo", "scoreTitle", "score", "predictedGrade", "title", "composer", "diff"
    };
    for (std::string_view t : kTexts) {
        if (type == t) return kModPosition | kModColor | kModText | kModRect;
    }
    static constexpr std::string_view kImages[] = {
        "predictedGradeBg", "jacket", "jacketBg", "diffBg", "info", "pause", "bg"
    };
    for (std::string_view t : kImages) {
        if (type == t) return kModPosition | kModColor | kModRect;
    }
    static constexpr std::string_view kSprites[] = {
        "videobg", "singlelinel", "singleliner", "skyinputline", "skyinputlabel", "darken",
        "divline01", "divline12", "divline23", "divline34", "divline45",
        "critline0", "critline1", "critline2", "critline3", "critline4", "critline5",
        "edgeextraL", "edgeextraR", "extraL", "extraR"
    };
    for (std::string_view t : kSprites) {
        if (type == t) return kModPosition | kModColor | kModLayer | kModTexture;
    }
    static constexpr std::string_view kCanvases[] = {
        "hud", "worldcanvas", "screencanvas", "cameracanvas"
    };
    for (std::string_view t : kCanvases) {
        if (type == t) return kModPosition | kModLayer | kModRect;
    }
    return 0u;
}

struct PostSchema {
    std::string_view name;
    ScPostEffectKind kind;
    uint32_t bool_count;
    uint32_t ref_count;
    uint32_t tail_kind; // 0 = none, 1 = bool, 2 = int(0..1)
};

constexpr PostSchema kPostSchemas[] = {
    {"autoExposure",        ScPostEffectKind::AutoExposure,        7,  7, 2},
    {"bloom",               ScPostEffectKind::Bloom,               8, 13, 1},
    {"chromaticAberration", ScPostEffectKind::ChromaticAberration, 2,  1, 1},
    {"colorGrading",        ScPostEffectKind::ColorGrading,       20, 31, 0},
    {"depthOfField",        ScPostEffectKind::DepthOfField,        4,  3, 0},
    {"grain",               ScPostEffectKind::Grain,               4,  3, 0},
    {"lensDistortion",      ScPostEffectKind::LensDistortion,      7,  6, 0},
    {"motionBlur",          ScPostEffectKind::MotionBlur,          3,  2, 0},
    {"vignette",            ScPostEffectKind::Vignette,            6, 12, 1},
};

const PostSchema* find_post_schema(std::string_view type) noexcept {
    for (const auto& s : kPostSchemas) {
        if (s.name == type) return &s;
    }
    return nullptr;
}

ScNodeOp classify_node_op(std::string_view type, ScPostEffectKind* out_post) noexcept {
    if (out_post) *out_post = ScPostEffectKind::None;
    if (type == "versioning") return ScNodeOp::Versioning;
    if (type == "context") return ScNodeOp::Context;

    if (type == "channel.const") return ScNodeOp::Const;
    if (type == "channel.key") return ScNodeOp::Key;
    if (type == "channel.sum") return ScNodeOp::Sum;
    if (type == "channel.product") return ScNodeOp::Product;
    if (type == "channel.negate") return ScNodeOp::Negate;
    if (type == "channel.inverse") return ScNodeOp::Inverse;
    if (type == "channel.min") return ScNodeOp::Min;
    if (type == "channel.max") return ScNodeOp::Max;
    if (type == "channel.clamp") return ScNodeOp::Clamp;
    if (type == "channel.condition") return ScNodeOp::Condition;
    if (type == "channel.exp") return ScNodeOp::Exp;
    if (type == "channel.modulo") return ScNodeOp::Modulo;
    if (type == "channel.sine") return ScNodeOp::Sine;
    if (type == "channel.cos") return ScNodeOp::Cos;
    if (type == "channel.saw") return ScNodeOp::Saw;
    if (type == "channel.noise") return ScNodeOp::Noise;
    if (type == "channel.random") return ScNodeOp::Random;
    if (type == "channel.fft") return ScNodeOp::Fft;

    if (type == "channel.context.currenttiming") return ScNodeOp::CtxTiming;
    if (type == "channel.context.currentscore") return ScNodeOp::CtxScore;
    if (type == "channel.context.currentcombo") return ScNodeOp::CtxCombo;
    if (type == "channel.context.droprate") return ScNodeOp::CtxDropRate;
    if (type == "channel.context.bpm") return ScNodeOp::CtxBpm;
    if (type == "channel.context.divisor") return ScNodeOp::CtxDivisor;
    if (type == "channel.context.floorposition") return ScNodeOp::CtxFloor;
    if (type == "channel.context.globaloffset") return ScNodeOp::CtxGlobalOffset;
    if (type == "channel.context.screenwidth") return ScNodeOp::CtxScreenWidth;
    if (type == "channel.context.screenheight") return ScNodeOp::CtxScreenHeight;
    if (type == "channel.context.is16by9") return ScNodeOp::CtxIs16By9;
    if (type == "channel.context.ismirroron") return ScNodeOp::CtxIsMirrorOn;

    if (type == "channel.trigger.accumulate") return ScNodeOp::TriggerAccumulate;
    if (type == "channel.trigger.loop") return ScNodeOp::TriggerLoop;
    if (type == "channel.trigger.stack") return ScNodeOp::TriggerStack;
    if (type == "channel.trigger.set") return ScNodeOp::TriggerSet;

    if (type == "trigger.observe") return ScNodeOp::TriggerObserve;
    if (type == "trigger.judgement") return ScNodeOp::TriggerJudgement;

    if (type == "channel.string.key") return ScNodeOp::StringKey;
    if (type == "channel.text.constant") return ScNodeOp::TextConst;
    if (type == "channel.text.key") return ScNodeOp::TextKey;
    if (type == "channel.text.concat") return ScNodeOp::TextConcat;
    if (type == "channel.text.value") return ScNodeOp::TextValue;

    if (const auto* ps = find_post_schema(type)) {
        if (out_post) *out_post = ps->kind;
        return ScNodeOp::PostProcess;
    }
    if (controller_modules_for_type(type) != 0u) return ScNodeOp::Controller;
    return ScNodeOp::Unknown;
}

bool parse_number_prefix(const char*& p, const char* end, double* out) noexcept {
    while (p < end && (*p == ' ' || *p == '\t')) ++p;
    if (p >= end) return false;
    const char* start = p;
    if (*p == '+' || *p == '-') ++p;
    bool has_digit = false;
    while (p < end && *p >= '0' && *p <= '9') {
        has_digit = true;
        ++p;
    }
    if (p < end && *p == '.') {
        ++p;
        while (p < end && *p >= '0' && *p <= '9') {
            has_digit = true;
            ++p;
        }
    }
    if (!has_digit) return false;
    if (p < end && (*p == 'e' || *p == 'E')) {
        ++p;
        if (p < end && (*p == '+' || *p == '-')) ++p;
        bool exp_digit = false;
        while (p < end && *p >= '0' && *p <= '9') {
            exp_digit = true;
            ++p;
        }
        if (!exp_digit) return false;
    }
    // Copy to small stack buffer so strtod is strictly NUL-terminated.
    const size_t len = static_cast<size_t>(p - start);
    if (len >= 127) return false;
    char buf[128];
    std::memcpy(buf, start, len);
    buf[len] = '\0';
    char* parse_end = nullptr;
    const double val = std::strtod(buf, &parse_end);
    if (parse_end != buf + len || !is_finite_double(val)) return false;
    while (p < end && (*p == ' ' || *p == '\t')) ++p;
    if (out) *out = val;
    return true;
}

// Build UTF-16 code unit -> UTF-8 byte offset table for C# char[] compatible KeyTextChannel slicing.
bool build_utf16_map(std::string_view utf8, std::vector<uint32_t>& pool,
                     uint32_t* out_offset, uint32_t* out_units) {
    *out_offset = static_cast<uint32_t>(pool.size());
    uint32_t units = 0;
    size_t i = 0;
    const size_t n = utf8.size();
    while (i < n) {
        const uint8_t b = static_cast<uint8_t>(utf8[i]);
        uint32_t cp = 0;
        size_t adv = 1;
        if (b < 0x80u) {
            cp = b;
            adv = 1;
        } else if ((b & 0xE0u) == 0xC0u && i + 1 < n) {
            cp = ((b & 0x1Fu) << 6) | (static_cast<uint8_t>(utf8[i + 1]) & 0x3Fu);
            adv = 2;
        } else if ((b & 0xF0u) == 0xE0u && i + 2 < n) {
            cp = ((b & 0x0Fu) << 12) |
                 ((static_cast<uint8_t>(utf8[i + 1]) & 0x3Fu) << 6) |
                 (static_cast<uint8_t>(utf8[i + 2]) & 0x3Fu);
            adv = 3;
        } else if ((b & 0xF8u) == 0xF0u && i + 3 < n) {
            cp = ((b & 0x07u) << 18) |
                 ((static_cast<uint8_t>(utf8[i + 1]) & 0x3Fu) << 12) |
                 ((static_cast<uint8_t>(utf8[i + 2]) & 0x3Fu) << 6) |
                 (static_cast<uint8_t>(utf8[i + 3]) & 0x3Fu);
            adv = 4;
        } else {
            cp = b;
            adv = 1;
        }
        pool.push_back(static_cast<uint32_t>(i));
        ++units;
        if (cp > 0xFFFFu) {
            // Surrogate pair occupies 2 UTF-16 units; map trailing unit to same full sequence end on cut.
            pool.push_back(static_cast<uint32_t>(i));
            ++units;
        }
        i += adv;
    }
    pool.push_back(static_cast<uint32_t>(n));
    *out_units = units;
    return true;
}

// Standalone bounded RFC 8259 decoder for ArcCreate .sc.json unit arrays.
class ScWireArrayDecoder {
public:
    explicit ScWireArrayDecoder(std::string_view input) : s_(input) {}

    bool decode(std::vector<ScUnitSpec>& out, std::string* err) {
        if (s_.size() > kMaxScJsonBytes) {
            return fail(err, "ScGraph document exceeds 16 MiB limit");
        }
        skip_ws();
        if (!consume('[')) return fail(err, "ScGraph root must be an array");
        skip_ws();
        if (peek() == ']') {
            ++pos_;
            skip_ws();
            if (pos_ != s_.size()) return fail(err, "Trailing tokens after ScGraph root array");
            return true;
        }
        while (true) {
            if (out.size() >= kMaxScNodes) {
                return fail(err, "ScGraph exceeds maximum node count (262144)");
            }
            ScUnitSpec unit;
            if (!decode_unit(unit, err)) return false;
            out.push_back(std::move(unit));
            skip_ws();
            if (consume(',')) {
                skip_ws();
                continue;
            }
            if (consume(']')) break;
            return fail(err, "Expected ',' or ']' in ScGraph unit array");
        }
        skip_ws();
        if (pos_ != s_.size()) return fail(err, "Trailing tokens after ScGraph root array");
        return true;
    }

private:
    bool fail(std::string* err, const char* msg) noexcept {
        if (err) *err = msg;
        return false;
    }

    char peek() const noexcept { return pos_ < s_.size() ? s_[pos_] : '\0'; }

    bool consume(char ch) noexcept {
        if (pos_ < s_.size() && s_[pos_] == ch) {
            ++pos_;
            return true;
        }
        return false;
    }

    void skip_ws() noexcept {
        while (pos_ < s_.size()) {
            const unsigned char c = static_cast<unsigned char>(s_[pos_]);
            if (c == 0x20u || c == 0x09u || c == 0x0Au || c == 0x0Du) ++pos_;
            else break;
        }
    }

    static bool append_utf8(std::string& dst, uint32_t cp) {
        if (cp <= 0x7Fu) {
            dst.push_back(static_cast<char>(cp));
        } else if (cp <= 0x7FFu) {
            dst.push_back(static_cast<char>(0xC0u | (cp >> 6)));
            dst.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
        } else if (cp <= 0xFFFFu) {
            dst.push_back(static_cast<char>(0xE0u | (cp >> 12)));
            dst.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
            dst.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
        } else if (cp <= 0x10FFFFu) {
            dst.push_back(static_cast<char>(0xF0u | (cp >> 18)));
            dst.push_back(static_cast<char>(0x80u | ((cp >> 12) & 0x3Fu)));
            dst.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
            dst.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
        } else {
            return false;
        }
        return true;
    }

    bool decode_hex4(uint32_t* out) noexcept {
        if (pos_ + 4 > s_.size()) return false;
        uint32_t v = 0;
        for (int i = 0; i < 4; ++i) {
            const char c = s_[pos_++];
            v <<= 4;
            if (c >= '0' && c <= '9') v |= static_cast<uint32_t>(c - '0');
            else if (c >= 'a' && c <= 'f') v |= static_cast<uint32_t>(10 + (c - 'a'));
            else if (c >= 'A' && c <= 'F') v |= static_cast<uint32_t>(10 + (c - 'A'));
            else return false;
        }
        *out = v;
        return true;
    }

    bool decode_text(std::string& out, std::string* err) {
        if (!consume('"')) return fail(err, "Expected quoted string");
        out.clear();
        while (pos_ < s_.size()) {
            const unsigned char c = static_cast<unsigned char>(s_[pos_++]);
            if (c == '"') return true;
            if (c < 0x20u) return fail(err, "Unescaped control character in string");
            if (c != '\\') {
                if (total_text_bytes_ + 1 > kMaxScTotalTextBytes) {
                    return fail(err, "ScGraph total text limit exceeded");
                }
                out.push_back(static_cast<char>(c));
                ++total_text_bytes_;
                continue;
            }
            if (pos_ >= s_.size()) return fail(err, "Unterminated escape in string");
            const char esc = s_[pos_++];
            const size_t before = out.size();
            switch (esc) {
                case '"':  out.push_back('"'); break;
                case '\\': out.push_back('\\'); break;
                case '/':  out.push_back('/'); break;
                case 'b':  out.push_back('\b'); break;
                case 'f':  out.push_back('\f'); break;
                case 'n':  out.push_back('\n'); break;
                case 'r':  out.push_back('\r'); break;
                case 't':  out.push_back('\t'); break;
                case 'u': {
                    uint32_t cp = 0;
                    if (!decode_hex4(&cp)) return fail(err, "Invalid \\uXXXX escape");
                    if (cp >= 0xD800u && cp <= 0xDBFFu) {
                        if (pos_ + 2 > s_.size() || s_[pos_] != '\\' || s_[pos_ + 1] != 'u') {
                            return fail(err, "Unpaired high UTF-16 surrogate");
                        }
                        pos_ += 2;
                        uint32_t low = 0;
                        if (!decode_hex4(&low) || low < 0xDC00u || low > 0xDFFFu) {
                            return fail(err, "Invalid low UTF-16 surrogate");
                        }
                        cp = 0x10000u + (((cp - 0xD800u) << 10) | (low - 0xDC00u));
                    } else if (cp >= 0xDC00u && cp <= 0xDFFFu) {
                        return fail(err, "Unexpected low UTF-16 surrogate");
                    }
                    if (!append_utf8(out, cp)) return fail(err, "Invalid Unicode codepoint");
                    break;
                }
                default:
                    return fail(err, "Unsupported string escape");
            }
            total_text_bytes_ += (out.size() - before);
            if (total_text_bytes_ > kMaxScTotalTextBytes) {
                return fail(err, "ScGraph total text limit exceeded");
            }
        }
        return fail(err, "Unterminated string literal");
    }

    bool decode_num(double* out, std::string* err) {
        const size_t start = pos_;
        if (pos_ < s_.size() && s_[pos_] == '-') ++pos_;
        if (pos_ >= s_.size()) return fail(err, "Invalid numeric literal");
        if (s_[pos_] == '0') {
            ++pos_;
        } else if (s_[pos_] >= '1' && s_[pos_] <= '9') {
            while (pos_ < s_.size() && s_[pos_] >= '0' && s_[pos_] <= '9') ++pos_;
        } else {
            return fail(err, "Invalid numeric literal");
        }
        if (pos_ < s_.size() && s_[pos_] == '.') {
            ++pos_;
            if (pos_ >= s_.size() || s_[pos_] < '0' || s_[pos_] > '9') {
                return fail(err, "Invalid fractional numeric literal");
            }
            while (pos_ < s_.size() && s_[pos_] >= '0' && s_[pos_] <= '9') ++pos_;
        }
        if (pos_ < s_.size() && (s_[pos_] == 'e' || s_[pos_] == 'E')) {
            ++pos_;
            if (pos_ < s_.size() && (s_[pos_] == '+' || s_[pos_] == '-')) ++pos_;
            if (pos_ >= s_.size() || s_[pos_] < '0' || s_[pos_] > '9') {
                return fail(err, "Invalid exponent in numeric literal");
            }
            while (pos_ < s_.size() && s_[pos_] >= '0' && s_[pos_] <= '9') ++pos_;
        }
        const size_t len = pos_ - start;
        if (len >= 127) return fail(err, "Numeric literal too long");
        char buf[128];
        std::memcpy(buf, s_.data() + start, len);
        buf[len] = '\0';
        char* endp = nullptr;
        const double val = std::strtod(buf, &endp);
        if (endp != buf + len || !is_finite_double(val)) {
            return fail(err, "Out-of-range numeric literal");
        }
        *out = val;
        return true;
    }

    bool skip_arbitrary(int depth, std::string* err) {
        if (depth > kMaxScJsonDepth) return fail(err, "Maximum nesting depth exceeded");
        skip_ws();
        const char c = peek();
        if (c == '"') {
            std::string tmp;
            return decode_text(tmp, err);
        }
        if (c == '{') {
            ++pos_;
            skip_ws();
            if (consume('}')) return true;
            while (true) {
                std::string k;
                if (!decode_text(k, err)) return false;
                skip_ws();
                if (!consume(':')) return fail(err, "Expected ':' in object");
                if (!skip_arbitrary(depth + 1, err)) return false;
                skip_ws();
                if (consume(',')) {
                    skip_ws();
                    continue;
                }
                if (consume('}')) return true;
                return fail(err, "Expected ',' or '}' in object");
            }
        }
        if (c == '[') {
            ++pos_;
            skip_ws();
            if (consume(']')) return true;
            while (true) {
                if (!skip_arbitrary(depth + 1, err)) return false;
                skip_ws();
                if (consume(',')) {
                    skip_ws();
                    continue;
                }
                if (consume(']')) return true;
                return fail(err, "Expected ',' or ']' in array");
            }
        }
        if (c == 't') {
            if (s_.substr(pos_, 4) == "true") { pos_ += 4; return true; }
            return fail(err, "Invalid literal");
        }
        if (c == 'f') {
            if (s_.substr(pos_, 5) == "false") { pos_ += 5; return true; }
            return fail(err, "Invalid literal");
        }
        if (c == 'n') {
            if (s_.substr(pos_, 4) == "null") { pos_ += 4; return true; }
            return fail(err, "Invalid literal");
        }
        double dummy = 0.0;
        return decode_num(&dummy, err);
    }

    bool decode_prop(ScUnitProp& out, std::string* err) {
        skip_ws();
        const char c = peek();
        if (c == 'n') {
            if (s_.substr(pos_, 4) != "null") return fail(err, "Invalid null literal");
            pos_ += 4;
            out = ScUnitProp::null_prop();
            return true;
        }
        if (c == 't') {
            if (s_.substr(pos_, 4) != "true") return fail(err, "Invalid true literal");
            pos_ += 4;
            out = ScUnitProp::boolean(true);
            return true;
        }
        if (c == 'f') {
            if (s_.substr(pos_, 5) != "false") return fail(err, "Invalid false literal");
            pos_ += 5;
            out = ScUnitProp::boolean(false);
            return true;
        }
        if (c == '"') {
            std::string str;
            if (!decode_text(str, err)) return false;
            out = ScUnitProp::string(std::move(str));
            return true;
        }
        if (c == '-' || (c >= '0' && c <= '9')) {
            double v = 0.0;
            if (!decode_num(&v, err)) return false;
            out = ScUnitProp::number(v);
            return true;
        }
        return fail(err, "ScGraph property must be null, bool, number, or string");
    }

    bool decode_props_array(std::vector<ScUnitProp>& props, std::string* err) {
        skip_ws();
        if (peek() == 'n') {
            if (s_.substr(pos_, 4) != "null") return fail(err, "Invalid Properties null");
            pos_ += 4;
            props.clear();
            return true;
        }
        if (!consume('[')) return fail(err, "ScGraph Properties must be an array or null");
        skip_ws();
        if (consume(']')) return true;
        while (true) {
            if (++total_props_ > kMaxScNodes * 64u) {
                return fail(err, "ScGraph total property count exceeded");
            }
            ScUnitProp p;
            if (!decode_prop(p, err)) return false;
            props.push_back(std::move(p));
            skip_ws();
            if (consume(',')) {
                skip_ws();
                continue;
            }
            if (consume(']')) return true;
            return fail(err, "Expected ',' or ']' in ScGraph Properties");
        }
    }

    bool decode_unit(ScUnitSpec& unit, std::string* err) {
        skip_ws();
        if (!consume('{')) return fail(err, "ScGraph unit must be an object");
        bool has_type = false;
        skip_ws();
        if (consume('}')) return fail(err, "ScGraph unit missing Type field");
        while (true) {
            std::string key;
            if (!decode_text(key, err)) return false;
            skip_ws();
            if (!consume(':')) return fail(err, "Expected ':' after unit field name");
            skip_ws();
            if (key == "Type" || key == "type") {
                if (!decode_text(unit.type, err)) return false;
                has_type = true;
            } else if (key == "Properties" || key == "properties") {
                if (!decode_props_array(unit.properties, err)) return false;
            } else {
                if (!skip_arbitrary(2, err)) return false;
            }
            skip_ws();
            if (consume(',')) {
                skip_ws();
                continue;
            }
            if (consume('}')) break;
            return fail(err, "Expected ',' or '}' in ScGraph unit");
        }
        if (!has_type || unit.type.empty()) {
            return fail(err, "ScGraph unit missing non-empty Type");
        }
        return true;
    }

    std::string_view s_;
    size_t pos_ = 0;
    size_t total_text_bytes_ = 0;
    size_t total_props_ = 0;
};

void append_escaped_wire_string(std::string& out, std::string_view s) {
    out.push_back('"');
    for (unsigned char c : s) {
        switch (c) {
            case '"':  out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20u) {
                    char hex[8]{};
                    std::snprintf(hex, sizeof(hex), "\\u%04x", static_cast<unsigned>(c));
                    out += hex;
                } else {
                    out.push_back(static_cast<char>(c));
                }
                break;
        }
    }
    out.push_back('"');
}

std::string describe_missing_context(uint32_t mask) {
    std::string out;
    auto add = [&](uint32_t bit, const char* label) {
        if ((mask & bit) == 0u) return;
        if (!out.empty()) out += ", ";
        out += label;
    };
    add(SC_CTX_FFT, "fft");
    add(SC_CTX_TRIGGER, "trigger");
    add(SC_CTX_JUDGEMENT_TRIGGER, "judgement_trigger");
    add(SC_CTX_OBSERVE_TRIGGER, "observe_trigger");
    add(SC_CTX_CHART_TIMING, "chart_timing");
    add(SC_CTX_SCORE, "score");
    add(SC_CTX_COMBO, "combo");
    add(SC_CTX_DROP_RATE, "drop_rate");
    add(SC_CTX_GLOBAL_OFFSET, "global_offset");
    add(SC_CTX_SCREEN, "screen");
    add(SC_CTX_MIRROR, "mirror");
    add(SC_CTX_RANDOM, "random");
    add(SC_CTX_TIMING, "timing");
    return out.empty() ? std::string("unknown") : out;
}

// Match ArcCreate ValueToTextChannel.cs formatting into preallocated buffer with 0 heap allocs.
uint32_t format_value_to_text(float number, int32_t precision, char* buf, uint32_t cap) noexcept {
    if (!buf || cap == 0u) return 0u;
    if (!is_finite_float(number)) number = 0.0f;
    if (precision < 0) precision = 0;
    if (precision > 16) precision = 16;

    bool is_negative = number < 0.0f;
    if (is_negative) number = -number;

    // Clamp extremely large floats to int32 range just like C# (int)number.
    int64_t integer = 0;
    double fraction = 0.0;
    if (number >= static_cast<float>(INT32_MAX)) {
        integer = INT32_MAX;
        fraction = 0.0;
    } else {
        integer = static_cast<int64_t>(static_cast<int32_t>(number));
        fraction = static_cast<double>(number) - static_cast<double>(integer);
    }

    const float epsilon = std::pow(10.0f, static_cast<float>(-precision));

    // Work in a local stack buffer large enough for any float32 + precision <= 16.
    char tmp[64]{};
    int char_index = precision;
    int truncate_amount = 0;
    for (int i = 0; i < precision; ++i) {
        if (fraction >= 0.0) fraction *= 10.0;
        else fraction *= -10.0;

        int digit = 0;
        const double rounded = round_half_even(fraction);
        if (std::fabs(fraction - rounded) <= static_cast<double>(epsilon)) {
            digit = static_cast<int>(rounded);
        } else {
            digit = static_cast<int>(fraction);
        }
        if (digit <= 0) {
            digit = 0;
            ++truncate_amount;
        } else {
            if (digit > 9) digit = 9;
            truncate_amount = 0;
        }
        tmp[--char_index] = static_cast<char>('0' + digit);
        fraction -= static_cast<double>(digit);
    }

    if (truncate_amount < precision) {
        if (truncate_amount > 0) {
            const int kept = precision - truncate_amount;
            for (int i = 0; i < kept; ++i) {
                tmp[i] = tmp[i + truncate_amount];
            }
        }
        char_index = precision - truncate_amount;
        tmp[char_index++] = '.';
    } else if (integer == 0) {
        is_negative = false;
    }

    if (truncate_amount == precision || precision == 0) {
        integer = round_to_int_unity(number);
        if (integer < 0) integer = 0;
        if (integer == 0) is_negative = false;
    }

    if (integer == 0) {
        tmp[char_index++] = '0';
    } else {
        while (integer > 0 && char_index < 62) {
            tmp[char_index++] = static_cast<char>('0' + (integer % 10));
            integer /= 10;
        }
    }

    if (is_negative && char_index < 63) {
        tmp[char_index++] = '-';
    }

    for (int i = (char_index / 2) - 1; i >= 0; --i) {
        const int j = char_index - 1 - i;
        std::swap(tmp[i], tmp[j]);
    }

    const uint32_t out_len = std::min<uint32_t>(static_cast<uint32_t>(char_index), cap);
    std::memcpy(buf, tmp, out_len);
    return out_len;
}

} // namespace

ScEasing parse_sc_easing(std::string_view name) noexcept {
    if (name.empty()) return ScEasing::Linear;
    // Fast lowercase normalize onto small stack buffer.
    char buf[32];
    if (name.size() >= sizeof(buf)) return ScEasing::Linear;
    for (size_t i = 0; i < name.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(name[i]);
        buf[i] = (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : static_cast<char>(c);
    }
    const std::string_view s(buf, name.size());

    if (s == "linear" || s == "l" || s == "s") return ScEasing::Linear;
    if (s == "inconstant" || s == "inconst" || s == "cnsti") return ScEasing::InConst;
    if (s == "outconstant" || s == "outconst" || s == "cnsto") return ScEasing::OutConst;
    if (s == "inoutconstant" || s == "inoutconst" || s == "cnstb") return ScEasing::InOutConst;
    if (s == "insine" || s == "si") return ScEasing::InSine;
    if (s == "outsine" || s == "so") return ScEasing::OutSine;
    if (s == "inoutsine" || s == "b") return ScEasing::InOutSine;
    if (s == "inquadratic" || s == "inquad" || s == "2i") return ScEasing::InQuad;
    if (s == "outquadratic" || s == "outquad" || s == "2o") return ScEasing::OutQuad;
    if (s == "inoutquadratic" || s == "inoutquad" || s == "2b") return ScEasing::InOutQuad;
    if (s == "incubic" || s == "3i") return ScEasing::InCubic;
    if (s == "outcubic" || s == "outcube" || s == "3o") return ScEasing::OutCubic;
    if (s == "inoutcubic" || s == "inoutcube" || s == "3b") return ScEasing::InOutCubic;
    if (s == "inquartic" || s == "inquart" || s == "4i") return ScEasing::InQuart;
    if (s == "outquartic" || s == "outquart" || s == "4o") return ScEasing::OutQuart;
    if (s == "inoutquartic" || s == "inoutquart" || s == "4b") return ScEasing::InOutQuart;
    if (s == "inquintic" || s == "inquint" || s == "5i") return ScEasing::InQuint;
    if (s == "outquintic" || s == "outquint" || s == "5o") return ScEasing::OutQuint;
    if (s == "inoutquintic" || s == "inoutquint" || s == "5b") return ScEasing::InOutQuint;
    if (s == "inexponential" || s == "inexpo" || s == "exi") return ScEasing::InExpo;
    if (s == "outexponential" || s == "outexpo" || s == "exo") return ScEasing::OutExpo;
    if (s == "inoutexponential" || s == "inoutexpo" || s == "exb") return ScEasing::InOutExpo;
    if (s == "incircle" || s == "incirc" || s == "ci") return ScEasing::InCirc;
    if (s == "outcircle" || s == "outcirc" || s == "co") return ScEasing::OutCirc;
    if (s == "inoutcircle" || s == "inoutcirc" || s == "cb") return ScEasing::InOutCirc;
    if (s == "inback" || s == "bki") return ScEasing::InBack;
    if (s == "outback" || s == "bko") return ScEasing::OutBack;
    if (s == "inoutback" || s == "bkb") return ScEasing::InOutBack;
    if (s == "inelastic" || s == "eli") return ScEasing::InElastic;
    if (s == "outelastic" || s == "elo") return ScEasing::OutElastic;
    if (s == "inoutelastic" || s == "elb") return ScEasing::InOutElastic;
    if (s == "inbounce" || s == "bni") return ScEasing::InBounce;
    // ArcCreate Easing.cs explicitly maps "bnb" to OutBounce (while "inoutbounce" maps to InOutBounce).
    if (s == "outbounce" || s == "bno" || s == "bnb") return ScEasing::OutBounce;
    if (s == "inoutbounce") return ScEasing::InOutBounce;
    return ScEasing::Linear;
}

float eval_sc_easing(ScEasing easing, float start, float end, float x) noexcept {
    const float d = end - start;
    switch (easing) {
        case ScEasing::Linear:
            return start + d * x;
        case ScEasing::InConst:
            return start;
        case ScEasing::OutConst:
            return end;
        case ScEasing::InOutConst:
            return (x >= 0.5f) ? end : start;
        case ScEasing::InSine:
            return start + d * (1.0f - std::cos(x * kPi * 0.5f));
        case ScEasing::OutSine:
            return start + d * std::sin(x * kPi * 0.5f);
        case ScEasing::InOutSine:
            return start + d * ((1.0f - std::cos(x * kPi)) * 0.5f);
        case ScEasing::InQuad:
            return start + d * x * x;
        case ScEasing::OutQuad: {
            const float u = 1.0f - x;
            return start + d * (1.0f - u * u);
        }
        case ScEasing::InOutQuad:
            if (x < 0.5f) return start + d * (2.0f * x * x);
            {
                const float u = 2.0f - (2.0f * x);
                return start + d * (1.0f - (u * u * 0.5f));
            }
        case ScEasing::InCubic:
            return start + d * x * x * x;
        case ScEasing::OutCubic: {
            const float u = 1.0f - x;
            return start + d * (1.0f - u * u * u);
        }
        case ScEasing::InOutCubic:
            if (x < 0.5f) return start + d * (4.0f * x * x * x);
            {
                const float u = (-2.0f * x) + 2.0f;
                return start + d * (1.0f - (u * u * u * 0.5f));
            }
        case ScEasing::InQuart: {
            const float x2 = x * x;
            return start + d * (x2 * x2);
        }
        case ScEasing::OutQuart: {
            const float u = 1.0f - x;
            const float u2 = u * u;
            return start + d * (1.0f - u2 * u2);
        }
        case ScEasing::InOutQuart:
            if (x < 0.5f) {
                const float x2 = x * x;
                return start + d * (8.0f * x2 * x2);
            }
            {
                const float u = (-2.0f * x) + 2.0f;
                const float u2 = u * u;
                return start + d * (1.0f - (u2 * u2 * 0.5f));
            }
        case ScEasing::InQuint: {
            const float x2 = x * x;
            return start + d * (x2 * x2 * x);
        }
        case ScEasing::OutQuint: {
            const float u = 1.0f - x;
            const float u2 = u * u;
            return start + d * (1.0f - u2 * u2 * u);
        }
        case ScEasing::InOutQuint:
            if (x < 0.5f) {
                const float x2 = x * x;
                return start + d * (16.0f * x2 * x2 * x);
            }
            {
                const float u = (-2.0f * x) + 2.0f;
                const float u2 = u * u;
                return start + d * (1.0f - (u2 * u2 * u * 0.5f));
            }
        case ScEasing::InExpo:
            return start + d * (x == 0.0f ? 0.0f : std::pow(2.0f, (10.0f * x) - 10.0f));
        case ScEasing::OutExpo:
            return start + d * (x == 1.0f ? 1.0f : (1.0f - std::pow(2.0f, -10.0f * x)));
        case ScEasing::InOutExpo:
            if (x == 0.0f) return start;
            if (x == 1.0f) return end;
            if (x < 0.5f) return start + d * (std::pow(2.0f, (20.0f * x) - 10.0f) * 0.5f);
            return start + d * ((2.0f - std::pow(2.0f, (-20.0f * x) + 10.0f)) * 0.5f);
        case ScEasing::InCirc:
            return start + d * (1.0f - std::sqrt(std::max(0.0f, 1.0f - (x * x))));
        case ScEasing::OutCirc: {
            const float u = x - 1.0f;
            return start + d * std::sqrt(std::max(0.0f, 1.0f - (u * u)));
        }
        case ScEasing::InOutCirc:
            if (x < 0.5f) {
                const float u = 2.0f * x;
                return start + d * ((1.0f - std::sqrt(std::max(0.0f, 1.0f - u * u))) * 0.5f);
            }
            {
                const float u = (-2.0f * x) + 2.0f;
                return start + d * ((std::sqrt(std::max(0.0f, 1.0f - u * u)) + 1.0f) * 0.5f);
            }
        case ScEasing::InBack: {
            constexpr float c1 = 1.70158f;
            constexpr float c3 = c1 + 1.0f;
            return start + d * ((c3 * x * x * x) - (c1 * x * x));
        }
        case ScEasing::OutBack: {
            constexpr float c1 = 1.70158f;
            constexpr float c3 = c1 + 1.0f;
            const float u = x - 1.0f;
            return start + d * (1.0f + (c3 * u * u * u) + (c1 * u * u));
        }
        case ScEasing::InOutBack: {
            constexpr float c1 = 1.70158f;
            constexpr float c2 = c1 * 1.525f;
            if (x < 0.5f) {
                const float u = 2.0f * x;
                return start + d * ((u * u * (((c2 + 1.0f) * u) - c2)) * 0.5f);
            }
            const float u = (2.0f * x) - 2.0f;
            return start + d * (((u * u * (((c2 + 1.0f) * u) + c2)) + 2.0f) * 0.5f);
        }
        case ScEasing::InElastic: {
            constexpr float c4 = (2.0f * kPi) / 3.0f;
            if (x == 0.0f) return start;
            if (x == 1.0f) return end;
            return start + d * (-std::pow(2.0f, (10.0f * x) - 10.0f) *
                                std::sin(((x * 10.0f) - 10.75f) * c4));
        }
        case ScEasing::OutElastic: {
            constexpr float c4 = (2.0f * kPi) / 3.0f;
            if (x == 0.0f) return start;
            if (x == 1.0f) return end;
            return start + d * ((std::pow(2.0f, -10.0f * x) *
                                 std::sin(((x * 10.0f) - 0.75f) * c4)) + 1.0f);
        }
        case ScEasing::InOutElastic: {
            constexpr float c5 = (2.0f * kPi) / 4.5f;
            if (x == 0.0f) return start;
            if (x == 1.0f) return end;
            if (x < 0.5f) {
                return start + d * (-(std::pow(2.0f, (20.0f * x) - 10.0f) *
                                      std::sin(((20.0f * x) - 11.125f) * c5)) * 0.5f);
            }
            return start + d * (((std::pow(2.0f, (-20.0f * x) + 10.0f) *
                                  std::sin(((20.0f * x) - 11.125f) * c5)) * 0.5f) + 1.0f);
        }
        case ScEasing::InBounce:
            // Exact ArcCreate Easing.cs formula: end - OutBounce(start, end, 1 - x)
            return end - eval_out_bounce(start, end, 1.0f - x);
        case ScEasing::OutBounce:
            return eval_out_bounce(start, end, x);
        case ScEasing::InOutBounce:
            if (x < 0.5f) {
                return start + d * ((1.0f - eval_out_bounce(0.0f, 1.0f, 1.0f - (2.0f * x))) * 0.5f);
            }
            return start + d * ((1.0f + eval_out_bounce(0.0f, 1.0f, (2.0f * x) - 1.0f)) * 0.5f);
    }
    return start + d * x;
}

uint32_t ScGraph::add_pool_string(std::string_view sv) {
    const uint32_t off = static_cast<uint32_t>(string_pool_.size());
    string_pool_.append(sv.data(), sv.size());
    string_pool_.push_back('\0');
    return off;
}

std::string_view ScGraph::pool_string(uint32_t offset, uint32_t len) const noexcept {
    if (offset + len > string_pool_.size()) return {};
    return std::string_view(string_pool_.data() + offset, len);
}

float ScGraph::read_val(uint32_t node_id) const noexcept {
    if (node_id >= nodes_.size()) return 0.0f;
    return static_cast<float>(nodes_[node_id].value);
}

bool ScGraph::parse_sc_json(std::string_view utf8, ScGraph* out, std::string* out_error) {
    if (!out) {
        if (out_error) *out_error = "Null output ScGraph pointer";
        return false;
    }
    std::vector<ScUnitSpec> units;
    ScWireArrayDecoder decoder(utf8);
    if (!decoder.decode(units, out_error)) {
        return false;
    }
    return compile_units(units, out, out_error);
}

bool ScGraph::compile_units(const std::vector<ScUnitSpec>& units, ScGraph* out, std::string* out_error) {
    if (!out) {
        if (out_error) *out_error = "Null output ScGraph pointer";
        return false;
    }
    if (units.size() > kMaxScNodes) {
        if (out_error) *out_error = "ScGraph exceeds maximum node count (262144)";
        return false;
    }

    ScGraph g;
    g.nodes_.resize(units.size());
    size_t total_props = 0;
    for (const auto& u : units) total_props += u.properties.size();
    g.properties_.reserve(total_props);

    // Pass 1: ingest nodes, raw properties, classify ops, extract versioning flags.
    bool seen_versioning = false;
    for (size_t i = 0; i < units.size(); ++i) {
        const auto& u = units[i];
        Node& node = g.nodes_[i];
        node.type_offset = g.add_pool_string(u.type);
        node.type_len = static_cast<uint32_t>(u.type.size());
        node.op = classify_node_op(u.type, &node.post_effect);
        if (node.op == ScNodeOp::Unknown) {
            if (out_error) *out_error = "Unknown ScGraph unit type: " + u.type;
            return false;
        }
        node.is_clone = (node.op == ScNodeOp::Controller && !u.type.empty() && u.type[0] == '$');

        node.prop_offset = static_cast<uint32_t>(g.properties_.size());
        node.prop_count = static_cast<uint32_t>(u.properties.size());
        for (const auto& up : u.properties) {
            ScProperty p{};
            p.kind = up.kind;
            p.bool_val = up.bool_val;
            p.ref_val = up.ref_val;
            p.num_val = up.num_val;
            if (up.kind == ScPropKind::String) {
                p.str_offset = g.add_pool_string(up.str_val);
                p.str_len = static_cast<uint32_t>(up.str_val.size());
            } else if (up.kind == ScPropKind::Ref) {
                p.num_val = static_cast<double>(up.ref_val);
            }
            g.properties_.push_back(p);
        }

        // Categorize node kind.
        switch (node.op) {
            case ScNodeOp::Const:
            case ScNodeOp::Key:
            case ScNodeOp::Sum:
            case ScNodeOp::Product:
            case ScNodeOp::Negate:
            case ScNodeOp::Inverse:
            case ScNodeOp::Min:
            case ScNodeOp::Max:
            case ScNodeOp::Clamp:
            case ScNodeOp::Condition:
            case ScNodeOp::Exp:
            case ScNodeOp::Modulo:
            case ScNodeOp::Sine:
            case ScNodeOp::Cos:
            case ScNodeOp::Saw:
            case ScNodeOp::Noise:
            case ScNodeOp::Random:
            case ScNodeOp::Fft:
            case ScNodeOp::CtxTiming:
            case ScNodeOp::CtxScore:
            case ScNodeOp::CtxCombo:
            case ScNodeOp::CtxDropRate:
            case ScNodeOp::CtxBpm:
            case ScNodeOp::CtxDivisor:
            case ScNodeOp::CtxFloor:
            case ScNodeOp::CtxGlobalOffset:
            case ScNodeOp::CtxScreenWidth:
            case ScNodeOp::CtxScreenHeight:
            case ScNodeOp::CtxIs16By9:
            case ScNodeOp::CtxIsMirrorOn:
            case ScNodeOp::TriggerAccumulate:
            case ScNodeOp::TriggerLoop:
            case ScNodeOp::TriggerStack:
            case ScNodeOp::TriggerSet:
                node.is_numeric = true;
                break;
            case ScNodeOp::TriggerObserve:
            case ScNodeOp::TriggerJudgement:
                node.is_trigger = true;
                break;
            case ScNodeOp::StringKey:
                node.is_string = true;
                break;
            case ScNodeOp::TextConst:
            case ScNodeOp::TextKey:
            case ScNodeOp::TextConcat:
            case ScNodeOp::TextValue:
                node.is_text = true;
                break;
            case ScNodeOp::Controller:
            case ScNodeOp::PostProcess:
                node.is_controller = true;
                g.controller_nodes_.push_back(static_cast<uint32_t>(i));
                break;
            case ScNodeOp::Context:
                g.context_node_id_ = static_cast<uint32_t>(i);
                break;
            case ScNodeOp::Versioning: {
                if (seen_versioning) {
                    if (out_error) *out_error = "Duplicate versioning node in ScGraph";
                    return false;
                }
                seen_versioning = true;
                if (node.prop_count != 1) {
                    if (out_error) *out_error = "Invalid versioning property count";
                    return false;
                }
                const ScProperty& fp = g.properties_[node.prop_offset];
                int32_t flags = 0;
                if (fp.kind != ScPropKind::Number || !as_exact_i32(fp.num_val, &flags) || flags < 0) {
                    if (out_error) *out_error = "Invalid versioning feature bitmask";
                    return false;
                }
                g.feature_flags_ = static_cast<uint32_t>(flags);
                break;
            }
            default:
                break;
        }
    }

    if (!g.finalize(out_error)) {
        return false;
    }

    *out = std::move(g);
    return true;
}

bool ScGraph::finalize(std::string* out_error) {
    const size_t n = nodes_.size();
    auto fail = [&](std::string msg) -> bool {
        if (out_error) *out_error = std::move(msg);
        return false;
    };

    // Dependency adjacency lists: dep -> list of dependents, plus in-degrees for Kahn topo sort.
    std::vector<std::vector<uint32_t>> dependents(n);
    std::vector<std::vector<uint32_t>> dependencies(n);
    std::vector<uint32_t> in_degree(n, 0);

    auto add_edge = [&](uint32_t dep, uint32_t user) {
        dependents[dep].push_back(user);
        dependencies[user].push_back(dep);
        ++in_degree[user];
    };

    enum class ExpectedTarget { Value, Trigger, String, Text, Controller };

    auto resolve_ref = [&](uint32_t node_idx, size_t prop_idx, ExpectedTarget expected,
                           bool nullable, uint32_t* out_ref) -> bool {
        const Node& node = nodes_[node_idx];
        if (prop_idx >= node.prop_count) {
            return fail("Missing property reference in node");
        }
        ScProperty& p = properties_[node.prop_offset + prop_idx];
        if (p.kind == ScPropKind::Null) {
            if (!nullable) return fail("Unexpected null reference in node");
            if (out_ref) *out_ref = kInvalidNode;
            return true;
        }
        int32_t target_id = -1;
        if (p.kind == ScPropKind::Ref) {
            target_id = p.ref_val;
        } else if (p.kind == ScPropKind::Number) {
            if (!as_exact_i32(p.num_val, &target_id)) {
                return fail("Non-integer node reference");
            }
            p.kind = ScPropKind::Ref;
            p.ref_val = target_id;
        } else {
            return fail("Property reference has wrong type");
        }
        if (target_id < 0 || static_cast<size_t>(target_id) >= n) {
            return fail("Out-of-bounds node reference");
        }
        const Node& target = nodes_[static_cast<size_t>(target_id)];
        bool ok_kind = false;
        switch (expected) {
            case ExpectedTarget::Value:      ok_kind = target.is_numeric; break;
            case ExpectedTarget::Trigger:    ok_kind = target.is_trigger; break;
            case ExpectedTarget::String:     ok_kind = target.is_string; break;
            case ExpectedTarget::Text:       ok_kind = target.is_text; break;
            case ExpectedTarget::Controller: ok_kind = target.is_controller; break;
        }
        if (!ok_kind) {
            return fail("Type mismatch in node reference");
        }
        if (out_ref) *out_ref = static_cast<uint32_t>(target_id);
        add_edge(static_cast<uint32_t>(target_id), node_idx);
        return true;
    };

    auto need_count = [&](const Node& node, size_t expected) -> bool {
        if (node.prop_count != expected) {
            return fail("Unexpected property count for ScGraph node");
        }
        return true;
    };

    auto need_kind = [&](const Node& node, size_t prop_idx, ScPropKind k) -> bool {
        if (prop_idx >= node.prop_count || properties_[node.prop_offset + prop_idx].kind != k) {
            return fail("Unexpected property type in ScGraph node");
        }
        return true;
    };

    auto need_nullable_string = [&](const Node& node, size_t prop_idx) -> bool {
        if (prop_idx >= node.prop_count) return fail("Missing string property");
        const ScPropKind k = properties_[node.prop_offset + prop_idx].kind;
        if (k != ScPropKind::String && k != ScPropKind::Null) {
            return fail("Expected nullable string property");
        }
        return true;
    };

    // Pass 2: validate all node schemas, parse keyframes, build dependency graph.
    for (size_t i = 0; i < n; ++i) {
        Node& node = nodes_[i];
        const uint32_t uid = static_cast<uint32_t>(i);
        switch (node.op) {
            case ScNodeOp::Versioning:
                break;

            case ScNodeOp::Context: {
                if (!need_count(node, 2)) return false;
                if (!resolve_ref(uid, 0, ExpectedTarget::Value, false, &node.arg[0])) return false;
                if (!resolve_ref(uid, 1, ExpectedTarget::Value, false, &node.arg[1])) return false;
                break;
            }

            case ScNodeOp::Const: {
                if (!need_count(node, 1) || !need_kind(node, 0, ScPropKind::Number)) return false;
                const float v = static_cast<float>(properties_[node.prop_offset].num_val);
                if (!is_finite_float(v)) return fail("Constant channel out of float32 range");
                node.value = static_cast<double>(v);
                node.number_valid = true;
                node.varies = false;
                break;
            }

            case ScNodeOp::Key: {
                node.slice_offset = static_cast<uint32_t>(value_keys_.size());
                node.slice_count = node.prop_count;
                for (uint32_t k = 0; k < node.prop_count; ++k) {
                    if (!need_kind(node, k, ScPropKind::String)) return false;
                    const auto& pr = properties_[node.prop_offset + k];
                    const std::string_view sv = pool_string(pr.str_offset, pr.str_len);
                    const char* p = sv.data();
                    const char* end = p + sv.size();
                    double timing_d = 0.0;
                    double val_d = 0.0;
                    if (!parse_number_prefix(p, end, &timing_d) || p >= end || *p++ != ',') {
                        return fail("Invalid numeric keyframe timing");
                    }
                    const double rounded_t = round_half_even(static_cast<double>(static_cast<float>(timing_d)));
                    if (rounded_t < static_cast<double>(INT32_MIN) || rounded_t > static_cast<double>(INT32_MAX)) {
                        return fail("Numeric keyframe timing out of range");
                    }
                    if (!parse_number_prefix(p, end, &val_d) || p >= end || *p++ != ',') {
                        return fail("Invalid numeric keyframe value");
                    }
                    const float fv = static_cast<float>(val_d);
                    if (!is_finite_float(fv)) return fail("Numeric keyframe value out of range");
                    const std::string_view easing_sv(p, static_cast<size_t>(end - p));
                    if (easing_sv.find(',') != std::string_view::npos) {
                        return fail("Unexpected extra comma in numeric keyframe");
                    }
                    ScValueKey vk{};
                    vk.timing = static_cast<int32_t>(rounded_t);
                    vk.value = fv;
                    vk.easing = parse_sc_easing(easing_sv);
                    vk.ordinal = k;
                    value_keys_.push_back(vk);
                }
                std::sort(value_keys_.begin() + node.slice_offset,
                          value_keys_.begin() + node.slice_offset + node.slice_count,
                          [](const ScValueKey& a, const ScValueKey& b) {
                              if (a.timing != b.timing) return a.timing < b.timing;
                              return a.ordinal < b.ordinal;
                          });
                if (node.slice_count == 0) {
                    node.value = 0.0;
                    node.number_valid = true;
                    node.varies = false;
                } else if (node.slice_count == 1) {
                    node.value = static_cast<double>(value_keys_[node.slice_offset].value);
                    node.number_valid = true;
                    node.varies = false;
                } else {
                    node.varies = true;
                    node.required_context |= SC_CTX_TIMING;
                }
                break;
            }

            case ScNodeOp::Negate:
            case ScNodeOp::Inverse:
                if (!need_count(node, 1)) return false;
                if (!resolve_ref(uid, 0, ExpectedTarget::Value, false, &node.arg[0])) return false;
                break;

            case ScNodeOp::Sum:
            case ScNodeOp::Product:
            case ScNodeOp::Min:
            case ScNodeOp::Max:
            case ScNodeOp::Exp:
            case ScNodeOp::Modulo:
                if (!need_count(node, 2)) return false;
                if (!resolve_ref(uid, 0, ExpectedTarget::Value, false, &node.arg[0])) return false;
                if (!resolve_ref(uid, 1, ExpectedTarget::Value, false, &node.arg[1])) return false;
                break;

            case ScNodeOp::Clamp:
                if (!need_count(node, 3)) return false;
                for (size_t a = 0; a < 3; ++a) {
                    if (!resolve_ref(uid, a, ExpectedTarget::Value, false, &node.arg[a])) return false;
                }
                break;

            case ScNodeOp::Condition:
                if (!need_count(node, 5)) return false;
                for (size_t a = 0; a < 5; ++a) {
                    if (!resolve_ref(uid, a, ExpectedTarget::Value, false, &node.arg[a])) return false;
                }
                break;

            case ScNodeOp::Sine:
            case ScNodeOp::Cos:
                if (!need_count(node, 4)) return false;
                for (size_t a = 0; a < 4; ++a) {
                    if (!resolve_ref(uid, a, ExpectedTarget::Value, false, &node.arg[a])) return false;
                }
                node.varies = true;
                node.required_context |= SC_CTX_TIMING;
                break;

            case ScNodeOp::Saw: {
                if (!need_count(node, 5) || !need_kind(node, 4, ScPropKind::String)) return false;
                for (size_t a = 0; a < 4; ++a) {
                    if (!resolve_ref(uid, a, ExpectedTarget::Value, false, &node.arg[a])) return false;
                }
                const auto& ep = properties_[node.prop_offset + 4];
                node.easing = parse_sc_easing(pool_string(ep.str_offset, ep.str_len));
                node.varies = true;
                node.required_context |= SC_CTX_TIMING;
                break;
            }

            case ScNodeOp::Noise:
                if (!need_count(node, 5)) return false;
                for (size_t a = 0; a < 5; ++a) {
                    if (!resolve_ref(uid, a, ExpectedTarget::Value, false, &node.arg[a])) return false;
                }
                node.varies = true;
                node.required_context |= SC_CTX_TIMING;
                break;

            case ScNodeOp::Random: {
                if (!need_count(node, 3) || !need_kind(node, 0, ScPropKind::Number)) return false;
                int32_t seed = 0;
                if (!as_exact_i32(properties_[node.prop_offset].num_val, &seed)) {
                    return fail("Invalid random channel seed");
                }
                if (!resolve_ref(uid, 1, ExpectedTarget::Value, false, &node.arg[0])) return false;
                if (!resolve_ref(uid, 2, ExpectedTarget::Value, false, &node.arg[1])) return false;
                node.int_param[0] = seed;
                node.state_index = static_cast<uint32_t>(random_states_.size());
                ScRandomState rst{};
                random_init(rst, seed);
                random_states_.push_back(rst);
                node.varies = true;
                node.required_context |= SC_CTX_RANDOM;
                break;
            }

            case ScNodeOp::Fft: {
                if (!need_count(node, 6)) return false;
                for (size_t a = 0; a < 6; ++a) {
                    if (!need_kind(node, a, ScPropKind::Number)) return false;
                }
                int32_t bmin = 0, bmax = 0;
                if (!as_exact_i32(properties_[node.prop_offset + 0].num_val, &bmin) ||
                    !as_exact_i32(properties_[node.prop_offset + 1].num_val, &bmax) ||
                    bmin < 0 || bmin > 255 || bmax < 0 || bmax > 255 || bmax < bmin) {
                    return fail("Invalid FFT channel frequency band range");
                }
                node.int_param[0] = bmin;
                node.int_param[1] = bmax;
                node.float_param[0] = static_cast<float>(properties_[node.prop_offset + 2].num_val); // min
                node.float_param[1] = static_cast<float>(properties_[node.prop_offset + 3].num_val); // max
                node.float_param[2] = static_cast<float>(properties_[node.prop_offset + 4].num_val); // smoothness
                node.float_param[3] = static_cast<float>(properties_[node.prop_offset + 5].num_val); // scalar
                node.varies = true;
                node.required_context |= SC_CTX_FFT;
                break;
            }

            case ScNodeOp::CtxTiming:
                if (!need_count(node, 0)) return false;
                node.varies = true;
                node.required_context |= SC_CTX_TIMING;
                break;
            case ScNodeOp::CtxScore:
                if (!need_count(node, 0)) return false;
                node.varies = true;
                node.required_context |= SC_CTX_SCORE;
                break;
            case ScNodeOp::CtxCombo:
                if (!need_count(node, 0)) return false;
                node.varies = true;
                node.required_context |= SC_CTX_COMBO;
                break;
            case ScNodeOp::CtxDropRate:
                if (!need_count(node, 0)) return false;
                node.varies = true;
                node.required_context |= SC_CTX_DROP_RATE;
                break;
            case ScNodeOp::CtxGlobalOffset:
                if (!need_count(node, 0)) return false;
                node.varies = true;
                node.required_context |= SC_CTX_GLOBAL_OFFSET;
                break;
            case ScNodeOp::CtxScreenWidth:
            case ScNodeOp::CtxScreenHeight:
            case ScNodeOp::CtxIs16By9:
                if (!need_count(node, 0)) return false;
                node.varies = true;
                node.required_context |= SC_CTX_SCREEN;
                break;
            case ScNodeOp::CtxIsMirrorOn:
                if (!need_count(node, 0)) return false;
                node.varies = true;
                node.required_context |= SC_CTX_MIRROR;
                break;
            case ScNodeOp::CtxBpm:
            case ScNodeOp::CtxDivisor:
            case ScNodeOp::CtxFloor: {
                if (!need_count(node, 1) || !need_kind(node, 0, ScPropKind::Number)) return false;
                int32_t tg = 0;
                if (!as_exact_i32(properties_[node.prop_offset].num_val, &tg) || tg < 0) {
                    return fail("Invalid chart timing group index in context channel");
                }
                node.int_param[0] = tg;
                node.varies = true;
                node.required_context |= SC_CTX_CHART_TIMING | SC_CTX_TIMING;
                break;
            }

            case ScNodeOp::TriggerObserve: {
                if (!need_count(node, 6)) return false;
                for (size_t a = 0; a < 5; ++a) {
                    if (!resolve_ref(uid, a, ExpectedTarget::Value, false, &node.arg[a])) return false;
                }
                if (!need_nullable_string(node, 5)) return false;
                const auto& ep = properties_[node.prop_offset + 5];
                node.easing = (ep.kind == ScPropKind::String)
                                  ? parse_sc_easing(pool_string(ep.str_offset, ep.str_len))
                                  : ScEasing::Linear;
                node.state_index = static_cast<uint32_t>(observe_states_.size());
                ScObserveState obs{};
                obs.last_diff_above = FLT_MAX;
                obs.last_diff_below = -FLT_MAX;
                obs.initialized = false;
                observe_states_.push_back(obs);
                node.varies = true;
                node.required_context |= SC_CTX_TRIGGER | SC_CTX_OBSERVE_TRIGGER;
                break;
            }

            case ScNodeOp::TriggerJudgement: {
                const bool has_tg = (feature_flags_ & SC_FEATURE_JUDGEMENT_TRIGGER_TIMING_GROUP) != 0u;
                const size_t expected = has_tg ? 11u : 10u;
                // Accept 11 properties even if feature flag omitted (ArcCreate Serialization writes 11).
                if (node.prop_count != expected && node.prop_count != 11u) {
                    return fail("Invalid judgement trigger property count");
                }
                uint32_t mask = 0;
                for (size_t b = 0; b < 7; ++b) {
                    if (!need_kind(node, b, ScPropKind::Bool)) return false;
                    if (properties_[node.prop_offset + b].bool_val) mask |= (1u << b);
                }
                node.judgement_mask = mask;
                if (!resolve_ref(uid, 7, ExpectedTarget::Value, false, &node.arg[0])) return false;
                if (!resolve_ref(uid, 8, ExpectedTarget::Value, false, &node.arg[1])) return false;
                if (!need_nullable_string(node, 9)) return false;
                const auto& ep = properties_[node.prop_offset + 9];
                node.easing = (ep.kind == ScPropKind::String)
                                  ? parse_sc_easing(pool_string(ep.str_offset, ep.str_len))
                                  : ScEasing::Linear;
                node.target_timing_group = -1;
                if (has_tg && node.prop_count >= 11u) {
                    if (!need_kind(node, 10, ScPropKind::Number)) return false;
                    int32_t tg = -1;
                    if (!as_exact_i32(properties_[node.prop_offset + 10].num_val, &tg)) {
                        return fail("Invalid judgement trigger timing group");
                    }
                    node.target_timing_group = tg;
                }
                node.varies = true;
                node.required_context |= SC_CTX_TRIGGER | SC_CTX_JUDGEMENT_TRIGGER;
                break;
            }

            case ScNodeOp::TriggerAccumulate:
            case ScNodeOp::TriggerLoop:
            case ScNodeOp::TriggerStack:
            case ScNodeOp::TriggerSet: {
                node.slice_offset = static_cast<uint32_t>(ref_list_pool_.size());
                node.slice_count = node.prop_count;
                for (uint32_t k = 0; k < node.prop_count; ++k) {
                    uint32_t trig_ref = kInvalidNode;
                    if (!resolve_ref(uid, k, ExpectedTarget::Trigger, false, &trig_ref)) return false;
                    ref_list_pool_.push_back(trig_ref);
                }
                node.state_index = static_cast<uint32_t>(trigger_chan_states_.size());
                ScTriggerChanState st{};
                if (node.op == ScNodeOp::TriggerStack) {
                    st.stack_offset = static_cast<uint32_t>(stack_pool_.size());
                    stack_pool_.resize(stack_pool_.size() + kMaxScStackSlotsPerChannel);
                }
                trigger_chan_states_.push_back(st);
                node.varies = true;
                node.required_context |= SC_CTX_TRIGGER;
                break;
            }

            case ScNodeOp::StringKey: {
                node.slice_offset = static_cast<uint32_t>(string_keys_.size());
                node.slice_count = node.prop_count;
                uint32_t max_len = 0;
                for (uint32_t k = 0; k < node.prop_count; ++k) {
                    if (!need_kind(node, k, ScPropKind::String)) return false;
                    const auto& pr = properties_[node.prop_offset + k];
                    const std::string_view sv = pool_string(pr.str_offset, pr.str_len);
                    const char* p = sv.data();
                    const char* end = p + sv.size();
                    double timing_d = 0.0;
                    if (!parse_number_prefix(p, end, &timing_d) || p >= end || *p++ != ',') {
                        return fail("Invalid string keyframe");
                    }
                    const double rounded_t = round_half_even(static_cast<double>(static_cast<float>(timing_d)));
                    if (rounded_t < static_cast<double>(INT32_MIN) || rounded_t > static_cast<double>(INT32_MAX)) {
                        return fail("String keyframe timing out of range");
                    }
                    const size_t val_len = static_cast<size_t>(end - p);
                    if (val_len > kMaxScSingleTextBytes) {
                        return fail("String keyframe exceeds 1 MiB limit");
                    }
                    ScStringKey sk{};
                    sk.timing = static_cast<int32_t>(rounded_t);
                    sk.str_offset = pr.str_offset + static_cast<uint32_t>(p - sv.data());
                    sk.str_len = static_cast<uint32_t>(val_len);
                    sk.ordinal = k;
                    if (sk.str_len > max_len) max_len = sk.str_len;
                    string_keys_.push_back(sk);
                }
                std::sort(string_keys_.begin() + node.slice_offset,
                          string_keys_.begin() + node.slice_offset + node.slice_count,
                          [](const ScStringKey& a, const ScStringKey& b) {
                              if (a.timing != b.timing) return a.timing < b.timing;
                              return a.ordinal < b.ordinal;
                          });
                node.text_capacity = max_len;
                node.varies = (node.slice_count > 1);
                if (node.varies) node.required_context |= SC_CTX_TIMING;
                break;
            }

            case ScNodeOp::TextConst: {
                if (!need_count(node, 1) || !need_kind(node, 0, ScPropKind::String)) return false;
                const auto& pr = properties_[node.prop_offset];
                if (pr.str_len > kMaxScSingleTextBytes) {
                    return fail("Constant text channel exceeds 1 MiB limit");
                }
                node.text_capacity = pr.str_len;
                node.varies = false;
                break;
            }

            case ScNodeOp::TextKey: {
                node.slice_offset = static_cast<uint32_t>(text_keys_.size());
                node.slice_count = node.prop_count;
                uint32_t max_len = 0;
                for (uint32_t k = 0; k < node.prop_count; ++k) {
                    if (!need_kind(node, k, ScPropKind::String)) return false;
                    const auto& pr = properties_[node.prop_offset + k];
                    const std::string_view sv = pool_string(pr.str_offset, pr.str_len);
                    const char* p = sv.data();
                    const char* end = p + sv.size();
                    double timing_d = 0.0;
                    if (!parse_number_prefix(p, end, &timing_d) || p >= end || *p++ != ',') {
                        return fail("Invalid text keyframe timing");
                    }
                    const double rounded_t = round_half_even(static_cast<double>(static_cast<float>(timing_d)));
                    if (rounded_t < static_cast<double>(INT32_MIN) || rounded_t > static_cast<double>(INT32_MAX)) {
                        return fail("Text keyframe timing out of range");
                    }
                    // Format: <timing>,<text>,<transitionFrom>,<easing>
                    const size_t last_comma = sv.rfind(',');
                    if (last_comma == std::string_view::npos || last_comma <= static_cast<size_t>(p - sv.data())) {
                        return fail("Invalid text keyframe format");
                    }
                    const size_t prev_comma = sv.rfind(',', last_comma - 1);
                    if (prev_comma == std::string_view::npos || prev_comma < static_cast<size_t>(p - sv.data())) {
                        return fail("Invalid text keyframe transitionFrom");
                    }
                    const char* tr_p = sv.data() + prev_comma + 1;
                    const char* tr_end = sv.data() + last_comma;
                    double tr_d = 0.0;
                    if (!parse_number_prefix(tr_p, tr_end, &tr_d) || tr_p != tr_end ||
                        tr_d < 0.0 || tr_d > static_cast<double>(kMaxScSingleTextBytes)) {
                        return fail("Invalid text keyframe transitionFrom value");
                    }
                    const uint32_t text_off = pr.str_offset + static_cast<uint32_t>(p - sv.data());
                    const uint32_t text_len = static_cast<uint32_t>(prev_comma - static_cast<size_t>(p - sv.data()));
                    if (text_len > kMaxScSingleTextBytes) {
                        return fail("Text keyframe exceeds 1 MiB limit");
                    }
                    ScTextKey tk{};
                    tk.timing = static_cast<int32_t>(rounded_t);
                    tk.str_offset = text_off;
                    tk.str_len = text_len;
                    tk.transition_from = static_cast<uint32_t>(round_half_even(static_cast<double>(static_cast<float>(tr_d))));
                    tk.easing = parse_sc_easing(sv.substr(last_comma + 1));
                    tk.ordinal = k;
                    build_utf16_map(pool_string(text_off, text_len), utf16_to_utf8_pool_,
                                    &tk.utf16_map_offset, &tk.utf16_units);
                    if (text_len > max_len) max_len = text_len;
                    text_keys_.push_back(tk);
                }
                std::sort(text_keys_.begin() + node.slice_offset,
                          text_keys_.begin() + node.slice_offset + node.slice_count,
                          [](const ScTextKey& a, const ScTextKey& b) {
                              if (a.timing != b.timing) return a.timing < b.timing;
                              return a.ordinal < b.ordinal;
                          });
                // Bound transition_from to min(prev_units, cur_units) so sampling never reads OOB.
                for (uint32_t k = 1; k < node.slice_count; ++k) {
                    ScTextKey& prev = text_keys_[node.slice_offset + k - 1];
                    ScTextKey& cur = text_keys_[node.slice_offset + k];
                    if (prev.timing < cur.timing) {
                        const uint32_t limit = std::min(prev.utf16_units, cur.utf16_units);
                        if (cur.transition_from > limit) cur.transition_from = limit;
                    }
                }
                node.text_capacity = max_len;
                node.varies = (node.slice_count > 1);
                if (node.varies) node.required_context |= SC_CTX_TIMING;
                break;
            }

            case ScNodeOp::TextValue: {
                if (!need_count(node, 3)) return false;
                if (!resolve_ref(uid, 0, ExpectedTarget::Value, false, &node.arg[0])) return false;
                if (!need_kind(node, 1, ScPropKind::Number) || !need_kind(node, 2, ScPropKind::Number)) {
                    return false;
                }
                int32_t max_len = 0, prec = 0;
                if (!as_exact_i32(properties_[node.prop_offset + 1].num_val, &max_len) ||
                    max_len < 1 || static_cast<size_t>(max_len) > kMaxScSingleTextBytes) {
                    return fail("Invalid value text channel max length");
                }
                if (!as_exact_i32(properties_[node.prop_offset + 2].num_val, &prec) ||
                    prec < 0 || prec > 32) {
                    return fail("Invalid value text channel precision");
                }
                node.int_param[0] = max_len;
                node.int_param[1] = prec;
                node.text_capacity = static_cast<uint32_t>(std::max<int32_t>(max_len, prec + 16));
                if (node.text_capacity > kMaxScSingleTextBytes) {
                    return fail("Value text channel capacity exceeds 1 MiB");
                }
                break;
            }

            case ScNodeOp::TextConcat: {
                node.slice_offset = static_cast<uint32_t>(ref_list_pool_.size());
                node.slice_count = node.prop_count;
                for (uint32_t k = 0; k < node.prop_count; ++k) {
                    uint32_t tref = kInvalidNode;
                    if (!resolve_ref(uid, k, ExpectedTarget::Text, false, &tref)) return false;
                    ref_list_pool_.push_back(tref);
                }
                break;
            }

            case ScNodeOp::Controller: {
                uint32_t mods = controller_modules_for_type(pool_string(node.type_offset, node.type_len));
                if ((mods & kModNoteGroup) && (feature_flags_ & SC_FEATURE_DROP_RATE_MANIPULATION)) {
                    mods |= kModDropRate;
                }
                if (!resolve_ref(uid, 0, ExpectedTarget::Controller, true, &node.arg[0])) return false;
                if (!resolve_ref(uid, 1, ExpectedTarget::Value, false, &node.arg[1])) return false;

                struct ModDef { uint32_t bit; ScModuleId id; uint32_t base_count; };
                static constexpr ModDef kLayout[] = {
                    {kModPosition,  ScModuleId::Position,  9},
                    {kModColor,     ScModuleId::Color,     7},
                    {kModLayer,     ScModuleId::Layer,     3},
                    {kModText,      ScModuleId::Text,      4},
                    {kModNoteGroup, ScModuleId::NoteGroup, 8},
                    {kModDropRate,  ScModuleId::DropRate,  1},
                    {kModCamera,    ScModuleId::Camera,    2},
                    {kModRect,      ScModuleId::Rect,      8},
                    {kModTexture,   ScModuleId::Texture,   4},
                    {kModTrack,     ScModuleId::Track,     7},
                };
                size_t offset = 2;
                for (const auto& def : kLayout) {
                    if ((mods & def.bit) == 0u) continue;
                    uint32_t count = def.base_count;
                    if (def.bit == kModNoteGroup && (feature_flags_ & SC_FEATURE_JUDGE_MANIPULATION)) {
                        count += 5;
                    }
                    if (!need_kind(node, offset, ScPropKind::Bool)) return false;
                    const bool mod_enabled = properties_[node.prop_offset + offset].bool_val;
                    ScModuleSpan span{};
                    span.flag_prop = static_cast<uint16_t>(offset);
                    span.first_prop = static_cast<uint16_t>(offset + 1);
                    span.prop_count = static_cast<uint16_t>(count);
                    span.present = true;
                    span.enabled = mod_enabled;
                    node.modules[static_cast<size_t>(def.id)] = span;
                    ++offset;

                    for (uint32_t j = 0; j < count; ++j, ++offset) {
                        if ((def.bit == kModText && j == 3) || (def.bit == kModTrack && j == 6)) {
                            if (!need_nullable_string(node, offset)) return false;
                        } else {
                            ExpectedTarget expected = ExpectedTarget::Value;
                            if (def.bit == kModLayer && j == 0) expected = ExpectedTarget::String;
                            else if (def.bit == kModText && j == 2) expected = ExpectedTarget::Text;
                            if (!resolve_ref(uid, offset, expected, false, nullptr)) return false;
                        }
                    }
                }
                if (!need_count(node, offset)) return false;
                break;
            }

            case ScNodeOp::PostProcess: {
                const auto* ps = find_post_schema(pool_string(node.type_offset, node.type_len));
                if (!ps) return fail("Unknown post-processing controller");
                const size_t expected = ps->bool_count + ps->ref_count + (ps->tail_kind ? 1u : 0u);
                if (!need_count(node, expected)) return false;
                size_t offset = 0;
                for (uint32_t k = 0; k < ps->bool_count; ++k, ++offset) {
                    if (!need_kind(node, offset, ScPropKind::Bool)) return false;
                }
                for (uint32_t k = 0; k < ps->ref_count; ++k, ++offset) {
                    if (!resolve_ref(uid, offset, ExpectedTarget::Value, false, nullptr)) return false;
                }
                if (ps->tail_kind == 1) {
                    if (!need_kind(node, offset, ScPropKind::Bool)) return false;
                } else if (ps->tail_kind == 2) {
                    int32_t mode = -1;
                    if (!need_kind(node, offset, ScPropKind::Number) ||
                        !as_exact_i32(properties_[node.prop_offset + offset].num_val, &mode) ||
                        mode < 0 || mode > 1) {
                        return fail("Invalid autoExposure adaptation mode");
                    }
                }
                break;
            }

            default:
                return fail("Unsupported ScGraph node op");
        }
    }

    // Pass 3: Kahn topological sort (explicitly detects and rejects any cyclic dependency).
    topo_order_.clear();
    topo_order_.reserve(n);
    std::vector<uint32_t> queue;
    queue.reserve(n);
    for (uint32_t i = 0; i < n; ++i) {
        if (in_degree[i] == 0) queue.push_back(i);
    }
    for (size_t head = 0; head < queue.size(); ++head) {
        const uint32_t u = queue[head];
        topo_order_.push_back(u);
        for (uint32_t v : dependents[u]) {
            if (--in_degree[v] == 0) queue.push_back(v);
        }
    }
    if (topo_order_.size() != n) {
        return fail("Cyclic dependency detected in ScGraph");
    }

    // Pass 4: Bottom-up propagation of varies, required_context, text capacities, and constant folding.
    size_t total_arena_bytes = 0;
    for (uint32_t uid : topo_order_) {
        Node& node = nodes_[uid];
        bool child_varies = false;
        uint32_t child_ctx = SC_CTX_NONE;

        if (node.op == ScNodeOp::Controller) {
            // Only active channel, customParent, and ENABLED modules contribute to a controller's required_context!
            if (node.arg[0] != kInvalidNode) {
                child_ctx |= nodes_[node.arg[0]].required_context;
                child_varies = child_varies || nodes_[node.arg[0]].varies;
            }
            if (node.arg[1] != kInvalidNode) {
                child_ctx |= nodes_[node.arg[1]].required_context;
                child_varies = child_varies || nodes_[node.arg[1]].varies;
            }
            for (const auto& span : node.modules) {
                if (!span.present || !span.enabled) continue;
                for (uint32_t j = 0; j < span.prop_count; ++j) {
                    const ScProperty& pr = properties_[node.prop_offset + span.first_prop + j];
                    if (pr.kind == ScPropKind::Ref && pr.ref_val >= 0) {
                        const Node& dep = nodes_[static_cast<size_t>(pr.ref_val)];
                        child_ctx |= dep.required_context;
                        child_varies = child_varies || dep.varies;
                    }
                }
            }
        } else {
            for (uint32_t dep_id : dependencies[uid]) {
                const Node& dep = nodes_[dep_id];
                child_varies = child_varies || dep.varies;
                child_ctx |= dep.required_context;
            }
        }

        node.varies = node.varies || child_varies;
        node.required_context |= child_ctx;

        if (node.op == ScNodeOp::TextConcat) {
            size_t cap_sum = 0;
            for (uint32_t k = 0; k < node.slice_count; ++k) {
                const uint32_t cid = ref_list_pool_[node.slice_offset + k];
                cap_sum += nodes_[cid].text_capacity;
                if (cap_sum > kMaxScSingleTextBytes) {
                    return fail("Concat text channel exceeds 1 MiB capacity");
                }
            }
            node.text_capacity = static_cast<uint32_t>(cap_sum);
        }

        if (node.is_string || node.is_text) {
            // Allocate capacity + 1 for NUL terminator inside flat text_arena_.
            const size_t need = static_cast<size_t>(node.text_capacity) + 1u;
            if (total_arena_bytes + need > kMaxScTotalTextBytes) {
                return fail("Total text buffer arena exceeds 8 MiB limit");
            }
            node.text_buf_offset = static_cast<uint32_t>(total_arena_bytes);
            total_arena_bytes += need;
        }
    }

    text_arena_.assign(total_arena_bytes, '\0');

    // Pass 5: Constant folding & initial population of constant numeric/string/text nodes.
    folded_constant_count_ = 0;
    ScContext dummy_ctx{};
    for (uint32_t uid : topo_order_) {
        Node& node = nodes_[uid];
        if (!node.varies) {
            if (node.is_numeric) {
                if (node.op != ScNodeOp::Const && node.op != ScNodeOp::Key) {
                    evaluate_node(uid, dummy_ctx, nullptr, 0, true);
                    node.folded_constant = true;
                    ++folded_constant_count_;
                }
                node.revision = 1u;
            } else if (node.is_string || node.is_text) {
                evaluate_node(uid, dummy_ctx, nullptr, 0, true);
                if (node.op == ScNodeOp::TextConcat || node.op == ScNodeOp::TextValue) {
                    node.folded_constant = true;
                    ++folded_constant_count_;
                }
            }
        }
    }

    // Collect observe trigger keyframe landmarks for deterministic seek/rewind replay.
    observe_landmarks_.clear();
    needs_fixed_steps_ = false;
    fixed_step_unbounded_ = false;
    fixed_step_start_ = 0.0;
    fixed_step_end_ = 0.0;
    bool has_fixed_span = false;
    std::vector<uint32_t> visited(n, kInvalidNode);
    for (uint32_t uid : topo_order_) {
        const Node& node = nodes_[uid];
        if (node.op != ScNodeOp::TriggerObserve) continue;
        // Exact O(1) analytic landmarks for direct CtxTiming compared against constant thresholds
        // (common pattern in real ArcCreate charts like taishou: Trigger.observe(Context.currentTiming).goAbove(T)).
        if (nodes_[node.arg[0]].op == ScNodeOp::CtxTiming &&
            !nodes_[node.arg[1]].varies && !nodes_[node.arg[2]].varies) {
            const double hi_thr = static_cast<double>(read_val(node.arg[1]));
            const double lo_thr = static_cast<double>(read_val(node.arg[2]));
            if (is_finite_double(hi_thr) && hi_thr > -1e8 && hi_thr < 1e8) {
                const int32_t cross = static_cast<int32_t>(std::ceil(hi_thr));
                if (cross > INT32_MIN) observe_landmarks_.push_back(cross - 1);
                observe_landmarks_.push_back(cross);
            }
            if (is_finite_double(lo_thr) && lo_thr > -1e8 && lo_thr < 1e8) {
                const int32_t cross = static_cast<int32_t>(std::floor(lo_thr));
                if (cross > INT32_MIN) observe_landmarks_.push_back(cross - 1);
                observe_landmarks_.push_back(cross);
            }
            continue;
        }
        // Walk transitive dependencies of observed target/above/below to collect keyframe timings.
        std::vector<uint32_t> stack{node.arg[0], node.arg[1], node.arg[2]};
        std::vector<int32_t> knots;
        bool linear = true;
        bool unbounded_time = false;
        for (const auto id : stack) {
            if (nodes_[id].varies && nodes_[id].op != ScNodeOp::Key) linear = false;
        }
        while (!stack.empty()) {
            const uint32_t cur = stack.back();
            stack.pop_back();
            if (cur >= n || visited[cur] == uid) continue;
            visited[cur] = uid;
            const Node& cn = nodes_[cur];
            if (cn.op == ScNodeOp::Key) {
                for (uint32_t k = 0; k < cn.slice_count; ++k) {
                    const int32_t kt = value_keys_[cn.slice_offset + k].timing;
                    knots.push_back(kt);
                    if (k + 1 < cn.slice_count &&
                        (value_keys_[cn.slice_offset + k].easing != ScEasing::Linear ||
                         value_keys_[cn.slice_offset + k + 1].timing == kt)) linear = false;
                    observe_landmarks_.push_back(kt);
                    if (kt > INT32_MIN) observe_landmarks_.push_back(kt - 1);
                }
            } else if (cn.varies &&
                       (cn.op == ScNodeOp::Sine || cn.op == ScNodeOp::Cos || cn.op == ScNodeOp::Noise ||
                        cn.op == ScNodeOp::Saw || cn.op == ScNodeOp::Random || cn.op == ScNodeOp::Fft ||
                        cn.op == ScNodeOp::CtxTiming || cn.op == ScNodeOp::TriggerLoop ||
                        cn.op == ScNodeOp::TriggerAccumulate || cn.op == ScNodeOp::TriggerStack ||
                        cn.op == ScNodeOp::TriggerSet)) {
                unbounded_time = true;
            }
            for (uint32_t dep_id : dependencies[cur]) stack.push_back(dep_id);
        }
        if (!linear) {
            // A time-only expression can be replayed at integer chart milliseconds.
            // Never fabricate samples of live score, FFT or random inputs.
            constexpr uint32_t replayable = SC_CTX_TRIGGER | SC_CTX_OBSERVE_TRIGGER | SC_CTX_TIMING;
            if ((node.required_context & ~replayable) == 0) {
                needs_fixed_steps_ = true;
                if (unbounded_time || knots.empty()) {
                    fixed_step_unbounded_ = true;
                } else {
                    const auto [mn, mx] = std::minmax_element(knots.begin(), knots.end());
                    const double lo = static_cast<double>(*mn);
                    const double hi = static_cast<double>(*mx);
                    if (!has_fixed_span) {
                        fixed_step_start_ = lo;
                        fixed_step_end_ = hi;
                        has_fixed_span = true;
                    } else {
                        fixed_step_start_ = std::min(fixed_step_start_, lo);
                        fixed_step_end_ = std::max(fixed_step_end_, hi);
                    }
                }
            }
            continue;
        }

        // The difference of two piecewise-linear channels is linear on each
        // merged interval. Locate the first crossing using the runtime's float
        // interpolation, including an equality at either threshold.
        std::sort(knots.begin(), knots.end());
        knots.erase(std::unique(knots.begin(), knots.end()), knots.end());
        auto at = [&](uint32_t id, int32_t t) {
            const auto& input = nodes_[id];
            if (!input.varies) return read_val(id);
            const auto* begin = value_keys_.data() + input.slice_offset;
            const auto* end = begin + input.slice_count;
            const auto* hi = std::upper_bound(begin, end, t,
                [](int32_t x, const ScValueKey& key) { return x < key.timing; });
            if (hi == begin) return begin->value;
            const auto& lo = hi[-1];
            if (hi == end || lo.timing == t) return lo.value;
            const float p = static_cast<float>((double(t) - lo.timing) / (double(hi->timing) - lo.timing));
            return eval_sc_easing(lo.easing, lo.value, hi->value, p);
        };
        for (size_t i = 1; i < knots.size(); ++i) {
            for (unsigned direction = 1; direction <= 2; ++direction) {
                auto reached = [&](int32_t t) {
                    const float delta = at(node.arg[0], t) - at(node.arg[direction], t);
                    return direction == 1 ? delta >= 0 : delta <= 0;
                };
                int32_t lo = knots[i - 1], hi = knots[i];
                if (reached(lo) || !reached(hi)) continue;
                while (int64_t(hi) - lo > 1) {
                    const int32_t mid = static_cast<int32_t>(lo + (int64_t(hi) - lo) / 2);
                    if (reached(mid)) hi = mid;
                    else lo = mid;
                }
                observe_landmarks_.push_back(lo);
                observe_landmarks_.push_back(hi);
            }
        }
    }
    std::sort(observe_landmarks_.begin(), observe_landmarks_.end());
    observe_landmarks_.erase(std::unique(observe_landmarks_.begin(), observe_landmarks_.end()),
                             observe_landmarks_.end());

    // Compute aggregate required_context across all controllers + context node (or all nodes if headless).
    required_context_ = SC_CTX_NONE;
    if (!controller_nodes_.empty() || context_node_id_ != kInvalidNode) {
        for (uint32_t cid : controller_nodes_) {
            required_context_ |= nodes_[cid].required_context;
        }
        if (context_node_id_ != kInvalidNode) {
            required_context_ |= nodes_[context_node_id_].required_context;
        }
    } else {
        for (const auto& nd : nodes_) {
            required_context_ |= nd.required_context;
        }
    }

    rebuild_active_eval_plan(SC_CTX_ALL);
    return true;
}

void ScGraph::rebuild_active_eval_plan(uint32_t available_context_mask) {
    available_context_ = available_context_mask;
    const size_t n = nodes_.size();

    // Determine which controllers are runnable under available_context_mask.
    std::vector<uint8_t> reachable(n, 0);
    std::vector<uint32_t> stack;

    auto mark_dep = [&](uint32_t id) {
        if (id < n && !reachable[id]) {
            reachable[id] = 1;
            stack.push_back(id);
        }
    };

    if (!controller_nodes_.empty() || context_node_id_ != kInvalidNode) {
        for (uint32_t cid : controller_nodes_) {
            Node& ctrl = nodes_[cid];
            const uint32_t missing = ctrl.required_context & ~available_context_mask;
            ctrl.runnable = (missing == 0u);
            if (!ctrl.runnable) continue;
            mark_dep(cid);
        }
        if (context_node_id_ != kInvalidNode) {
            Node& ctxn = nodes_[context_node_id_];
            const uint32_t missing = ctxn.required_context & ~available_context_mask;
            ctxn.runnable = (missing == 0u);
            if (ctxn.runnable) mark_dep(context_node_id_);
        }
    } else {
        // Headless channel-only graph (e.g. unit test without controllers): evaluate all runnable channels.
        for (uint32_t i = 0; i < n; ++i) {
            nodes_[i].runnable = ((nodes_[i].required_context & ~available_context_mask) == 0u);
            if (nodes_[i].runnable) mark_dep(i);
        }
    }

    // Propagate reachability backwards through referenced properties (skipping disabled controller modules).
    while (!stack.empty()) {
        const uint32_t u = stack.back();
        stack.pop_back();
        const Node& node = nodes_[u];
        if (node.op == ScNodeOp::Controller) {
            mark_dep(node.arg[0]);
            mark_dep(node.arg[1]);
            for (const auto& span : node.modules) {
                if (!span.present || !span.enabled) continue;
                for (uint32_t j = 0; j < span.prop_count; ++j) {
                    const ScProperty& pr = properties_[node.prop_offset + span.first_prop + j];
                    if (pr.kind == ScPropKind::Ref && pr.ref_val >= 0) {
                        mark_dep(static_cast<uint32_t>(pr.ref_val));
                    }
                }
            }
        } else {
            for (uint32_t j = 0; j < node.prop_count; ++j) {
                const ScProperty& pr = properties_[node.prop_offset + j];
                if (pr.kind == ScPropKind::Ref && pr.ref_val >= 0) {
                    mark_dep(static_cast<uint32_t>(pr.ref_val));
                }
            }
        }
    }

    active_eval_order_.clear();
    history_eval_order_.clear();

    // Mark nodes needed specifically for trigger history replay (triggers + trigger channels + their deps).
    std::vector<uint8_t> history_needed(n, 0);
    std::vector<uint32_t> hstack;
    for (uint32_t uid : topo_order_) {
        if (!reachable[uid]) continue;
        const Node& node = nodes_[uid];
        if (node.op == ScNodeOp::TriggerAccumulate || node.op == ScNodeOp::TriggerLoop ||
            node.op == ScNodeOp::TriggerStack || node.op == ScNodeOp::TriggerSet) {
            history_needed[uid] = 1;
            hstack.push_back(uid);
        }
    }
    while (!hstack.empty()) {
        const uint32_t u = hstack.back();
        hstack.pop_back();
        const Node& node = nodes_[u];
        for (uint32_t j = 0; j < node.prop_count; ++j) {
            const ScProperty& pr = properties_[node.prop_offset + j];
            if (pr.kind == ScPropKind::Ref && pr.ref_val >= 0) {
                const uint32_t dep = static_cast<uint32_t>(pr.ref_val);
                if (!history_needed[dep]) {
                    history_needed[dep] = 1;
                    hstack.push_back(dep);
                }
            }
        }
    }

    for (uint32_t uid : topo_order_) {
        const Node& node = nodes_[uid];
        if (!reachable[uid] || !node.varies) continue;
        if (!node.is_numeric && !node.is_string && !node.is_text) continue;
        if ((node.required_context & ~available_context_mask) != 0u) continue;
        active_eval_order_.push_back(uid);
        if (history_needed[uid]) {
            history_eval_order_.push_back(uid);
        }
    }
}

ScCapabilityReport ScGraph::evaluate_capabilities(uint32_t available_context_mask) const {
    ScCapabilityReport report{};
    report.required_context = required_context_;
    report.unavailable_context = required_context_ & ~available_context_mask;
    report.total_controllers = static_cast<uint32_t>(controller_nodes_.size());
    report.controllers.reserve(controller_nodes_.size());

    for (uint32_t cid : controller_nodes_) {
        const Node& ctrl = nodes_[cid];
        const uint32_t missing = ctrl.required_context & ~available_context_mask;
        ScControllerCapability entry{};
        entry.node_id = cid;
        entry.type = std::string(pool_string(ctrl.type_offset, ctrl.type_len));
        entry.required_context = ctrl.required_context;
        entry.missing_context = missing;
        entry.runnable = (missing == 0u);
        if (!entry.runnable) {
            entry.reason = "missing host context: " + describe_missing_context(missing);
            ++report.degraded_controllers;
            report.all_supported = false;
        } else {
            ++report.runnable_controllers;
        }
        report.controllers.push_back(std::move(entry));
    }

    if (report.unavailable_context != 0u) {
        report.all_supported = false;
    }
    return report;
}

ScCapabilityReport ScGraph::apply_available_context(uint32_t available_context_mask) {
    rebuild_active_eval_plan(available_context_mask);
    return evaluate_capabilities(available_context_mask);
}

void ScGraph::reset_triggers() noexcept {
    for (auto& st : trigger_chan_states_) {
        st.pending = ScDispatchEvent{};
        st.complete = true;
        st.current_value = 0.0f;
        st.stack_count = 0;
    }
    for (auto& obs : observe_states_) {
        obs = {};
        obs.last_diff_above = FLT_MAX;
        obs.last_diff_below = -FLT_MAX;
        obs.initialized = false;
    }
    history_sampled_ = false;
    last_history_timing_ = -1e18;
    judgement_cursor_ = 0;
    landmark_cursor_ = 0;
    history_score_ = 0.0;
    history_combo_ = 0.0;
}

void ScGraph::reset_random() noexcept {
    for (auto& st : random_states_) {
        random_init(st, st.seed);
    }
}

void ScGraph::dispatch_to_channel(ScTriggerChanState& tc_state, ScNodeOp tc_op,
                                  const ScDispatchEvent& ev) noexcept {
    switch (tc_op) {
        case ScNodeOp::TriggerAccumulate:
            if (!tc_state.complete) {
                const int32_t denom = std::max<int32_t>(1, tc_state.pending.duration);
                const float t = static_cast<float>(int64_t(ev.start_timing) - tc_state.pending.start_timing) /
                                static_cast<float>(denom);
                tc_state.current_value +=
                    eval_sc_easing(tc_state.pending.easing, 0.0f, tc_state.pending.value, std::clamp(t, 0.0f, 1.0f));
            }
            tc_state.complete = false;
            tc_state.pending = ev;
            break;

        case ScNodeOp::TriggerLoop:
            tc_state.complete = false;
            tc_state.pending = ev;
            break;

        case ScNodeOp::TriggerStack: {
            if (tc_state.stack_count >= kMaxScStackSlotsPerChannel) {
                // Fold oldest slot into current_value so zero allocations occur under heavy bursts.
                tc_state.current_value += stack_pool_[tc_state.stack_offset].value;
                for (uint32_t i = 1; i < tc_state.stack_count; ++i) {
                    stack_pool_[tc_state.stack_offset + i - 1] = stack_pool_[tc_state.stack_offset + i];
                }
                --tc_state.stack_count;
            }
            stack_pool_[tc_state.stack_offset + tc_state.stack_count] = ev;
            ++tc_state.stack_count;
            break;
        }

        case ScNodeOp::TriggerSet:
            tc_state.current_value = ev.value;
            break;

        default:
            break;
    }
}

void ScGraph::poll_trigger_into(uint32_t trig_id, ScTriggerChanState& tc_state, ScNodeOp tc_op,
                                const ScContext& ctx,
                                const ScJudgementEvent* frame_judgements,
                                size_t frame_judgement_count) noexcept {
    if (trig_id >= nodes_.size()) return;
    const Node& trig = nodes_[trig_id];
    const int32_t timing_i = static_cast<int32_t>(ctx.timing);

    if (trig.op == ScNodeOp::TriggerObserve) {
        if (trig.state_index >= observe_states_.size()) return;
        ScObserveState& obs = observe_states_[trig.state_index];
        if (obs.evaluated_step != evaluation_step_) {
            obs.evaluated_step = evaluation_step_;
            const float target = read_val(trig.arg[0]);
            const float above = target - read_val(trig.arg[1]);
            const float below = target - read_val(trig.arg[2]);
            obs.crossings = unsigned(obs.last_diff_above < 0 && above >= 0) +
                            unsigned(obs.last_diff_below > 0 && below <= 0);
            if (obs.crossings) {
                obs.event.value = read_val(trig.arg[3]);
                obs.event.start_timing = timing_i;
                obs.event.duration = trigger_duration(read_val(trig.arg[4]));
                obs.event.easing = trig.easing;
            }
            obs.last_diff_above = above;
            obs.last_diff_below = below;
            obs.initialized = true;
        }
        for (unsigned i = 0; i < obs.crossings; ++i) dispatch_to_channel(tc_state, tc_op, obs.event);
    } else if (trig.op == ScNodeOp::TriggerJudgement) {
        if (!frame_judgements || frame_judgement_count == 0) return;
        for (size_t i = 0; i < frame_judgement_count; ++i) {
            const ScJudgementEvent& jev = frame_judgements[i];
            if (ctx.legacy_judgement_group_bug_compat) {
                if (trig.target_timing_group > 0 && jev.timing_group != timing_i) continue;
            } else {
                if (trig.target_timing_group >= 0 && jev.timing_group != trig.target_timing_group) continue;
            }
            bool matched = false;
            switch (jev.kind) {
                case ScJudgementKind::Max:           matched = (trig.judgement_mask & (1u << 0)) != 0u; break;
                case ScJudgementKind::PerfectEarly:  matched = (trig.judgement_mask & (1u << 1)) != 0u; break;
                case ScJudgementKind::PerfectLate:   matched = (trig.judgement_mask & (1u << 2)) != 0u; break;
                case ScJudgementKind::GoodEarly:     matched = (trig.judgement_mask & (1u << 3)) != 0u; break;
                case ScJudgementKind::GoodLate:      matched = (trig.judgement_mask & (1u << 4)) != 0u; break;
                case ScJudgementKind::MissEarly:     matched = (trig.judgement_mask & (1u << 5)) != 0u; break;
                case ScJudgementKind::MissLate:      matched = (trig.judgement_mask & (1u << 6)) != 0u; break;
                case ScJudgementKind::PerfectMapped: matched = (trig.judgement_mask & ((1u << 0) | (1u << 1) | (1u << 2))) != 0u; break;
                case ScJudgementKind::GoodMapped:    matched = (trig.judgement_mask & ((1u << 3) | (1u << 4))) != 0u; break;
                case ScJudgementKind::MissMapped:    matched = (trig.judgement_mask & ((1u << 5) | (1u << 6))) != 0u; break;
            }
            if (matched) {
                ScDispatchEvent ev{};
                ev.value = read_val(trig.arg[0]);
                ev.start_timing = timing_i;
                ev.duration = trigger_duration(read_val(trig.arg[1]));
                ev.easing = trig.easing;
                dispatch_to_channel(tc_state, tc_op, ev);
            }
        }
    }
}

void ScGraph::eval_trigger_channel(Node& node, uint32_t node_id, const ScContext& ctx,
                                   const ScJudgementEvent* frame_judgements,
                                   size_t frame_judgement_count) noexcept {
    if (ctx.trigger_at) {
        const std::string_view type_sv = pool_string(node.type_offset, node.type_len);
        const double v = ctx.trigger_at(ctx.userdata, node_id, type_sv.data(), ctx.timing);
        node.value = is_finite_double(v) ? v : 0.0;
        node.number_valid = is_finite_double(v);
        return;
    }

    if (node.state_index >= trigger_chan_states_.size()) {
        node.value = 0.0;
        node.number_valid = false;
        return;
    }

    ScTriggerChanState& st = trigger_chan_states_[node.state_index];
    for (uint32_t k = 0; k < node.slice_count; ++k) {
        const uint32_t trig_id = ref_list_pool_[node.slice_offset + k];
        poll_trigger_into(trig_id, st, node.op, ctx, frame_judgements, frame_judgement_count);
    }

    const int32_t timing_i = static_cast<int32_t>(ctx.timing);
    float out_v = 0.0f;
    switch (node.op) {
        case ScNodeOp::TriggerAccumulate:
            if (!st.complete && int64_t(timing_i) - st.pending.start_timing >= st.pending.duration) {
                st.complete = true;
                st.current_value += st.pending.value;
            }
            if (st.complete) {
                out_v = st.current_value;
            } else {
                const float t = static_cast<float>(int64_t(timing_i) - st.pending.start_timing) /
                                static_cast<float>(std::max<int32_t>(1, st.pending.duration));
                out_v = st.current_value + eval_sc_easing(st.pending.easing, 0.0f, st.pending.value, t);
            }
            break;

        case ScNodeOp::TriggerLoop:
            if (!st.complete && int64_t(timing_i) - st.pending.start_timing >= st.pending.duration) {
                st.complete = true;
                st.current_value = st.pending.value;
            }
            if (st.complete) {
                out_v = st.current_value;
            } else {
                const float t = static_cast<float>(int64_t(timing_i) - st.pending.start_timing) /
                                static_cast<float>(std::max<int32_t>(1, st.pending.duration));
                out_v = eval_sc_easing(st.pending.easing, 0.0f, st.pending.value, t);
            }
            break;

        case ScNodeOp::TriggerStack: {
            float partial = 0.0f;
            for (int32_t i = static_cast<int32_t>(st.stack_count) - 1; i >= 0; --i) {
                const ScDispatchEvent& ev = stack_pool_[st.stack_offset + static_cast<uint32_t>(i)];
                if (int64_t(timing_i) - ev.start_timing >= ev.duration) {
                    st.current_value += ev.value;
                    // Swap-pop (O(1), unordered like ArcCreate's UnorderedList).
                    stack_pool_[st.stack_offset + static_cast<uint32_t>(i)] =
                        stack_pool_[st.stack_offset + st.stack_count - 1];
                    --st.stack_count;
                } else {
                    const float t = static_cast<float>(int64_t(timing_i) - ev.start_timing) /
                                    static_cast<float>(std::max<int32_t>(1, ev.duration));
                    partial += eval_sc_easing(ev.easing, 0.0f, ev.value, t);
                }
            }
            out_v = st.current_value + partial;
            break;
        }

        case ScNodeOp::TriggerSet:
            out_v = st.current_value;
            break;

        default:
            break;
    }

    node.value = static_cast<double>(out_v);
    node.number_valid = is_finite_float(out_v);
}

void ScGraph::evaluate_node(uint32_t node_id, const ScContext& ctx,
                            const ScJudgementEvent* frame_judgements,
                            size_t frame_judgement_count,
                            bool publish_text) noexcept {
    Node& node = nodes_[node_id];
    const float timing_f = static_cast<float>(ctx.timing);
    const int32_t timing_i = static_cast<int32_t>(ctx.timing);

    switch (node.op) {
        case ScNodeOp::Const:
            node.number_valid = true;
            return;

        case ScNodeOp::Key: {
            if (node.slice_count == 0) {
                node.value = 0.0;
                node.number_valid = true;
                return;
            }
            const ScValueKey* keys = value_keys_.data() + node.slice_offset;
            const uint32_t cnt = node.slice_count;
            if (cnt == 1 || ctx.timing <= static_cast<double>(keys[0].timing)) {
                node.value = static_cast<double>(keys[0].value);
                node.number_valid = true;
                return;
            }
            if (ctx.timing >= static_cast<double>(keys[cnt - 1].timing)) {
                node.value = static_cast<double>(keys[cnt - 1].value);
                node.number_valid = true;
                return;
            }
            // Upper-bound binary search: find last key with timing <= ctx.timing.
            uint32_t lo = 0, hi = cnt;
            while (lo < hi) {
                const uint32_t mid = lo + ((hi - lo) >> 1);
                if (static_cast<double>(keys[mid].timing) <= ctx.timing) lo = mid + 1;
                else hi = mid;
            }
            const uint32_t idx = (lo > 0) ? (lo - 1) : 0;
            const ScValueKey& k1 = keys[idx];
            const ScValueKey& k2 = keys[idx + 1];
            if (k1.timing == k2.timing) {
                node.value = static_cast<double>(k1.ordinal > k2.ordinal ? k1.value : k2.value);
            } else {
                const float p = static_cast<float>((ctx.timing - static_cast<double>(k1.timing)) /
                                                   (static_cast<double>(k2.timing) - k1.timing));
                node.value = static_cast<double>(eval_sc_easing(k1.easing, k1.value, k2.value, p));
            }
            node.number_valid = is_finite_double(node.value);
            return;
        }

        case ScNodeOp::Sum:
            node.value = static_cast<double>(read_val(node.arg[0]) + read_val(node.arg[1]));
            node.number_valid = is_finite_double(node.value);
            return;

        case ScNodeOp::Product:
            node.value = static_cast<double>(read_val(node.arg[0]) * read_val(node.arg[1]));
            node.number_valid = is_finite_double(node.value);
            return;

        case ScNodeOp::Negate:
            node.value = static_cast<double>(-read_val(node.arg[0]));
            node.number_valid = is_finite_double(node.value);
            return;

        case ScNodeOp::Inverse: {
            const float d = read_val(node.arg[0]);
            const float r = (d == 0.0f) ? 0.0f : (1.0f / d);
            const bool valid = (d != 0.0f) && is_finite_float(r);
            node.value = valid ? static_cast<double>(r) : 0.0;
            node.number_valid = valid;
            return;
        }

        case ScNodeOp::Min:
            node.value = static_cast<double>(std::min(read_val(node.arg[0]), read_val(node.arg[1])));
            node.number_valid = is_finite_double(node.value);
            return;

        case ScNodeOp::Max:
            node.value = static_cast<double>(std::max(read_val(node.arg[0]), read_val(node.arg[1])));
            node.number_valid = is_finite_double(node.value);
            return;

        case ScNodeOp::Clamp: {
            const float v = read_val(node.arg[0]);
            const float lo = read_val(node.arg[1]);
            const float hi = read_val(node.arg[2]);
            const float r = (v < lo) ? lo : ((v > hi) ? hi : v);
            node.value = static_cast<double>(r);
            node.number_valid = is_finite_float(r);
            return;
        }

        case ScNodeOp::Condition: {
            const float ctrl = read_val(node.arg[0]);
            const float thresh = read_val(node.arg[1]);
            float r = 0.0f;
            if (ctrl > thresh) r = read_val(node.arg[2]);
            else if (ctrl < thresh) r = read_val(node.arg[4]);
            else r = read_val(node.arg[3]);
            node.value = static_cast<double>(r);
            node.number_valid = is_finite_float(r);
            return;
        }

        case ScNodeOp::Exp: {
            const float r = std::pow(read_val(node.arg[0]), read_val(node.arg[1]));
            node.value = is_finite_float(r) ? static_cast<double>(r) : 0.0;
            node.number_valid = is_finite_float(r);
            return;
        }

        case ScNodeOp::Modulo: {
            const float a = read_val(node.arg[0]);
            const float b = read_val(node.arg[1]);
            const float r = (b == 0.0f) ? 0.0f : std::fmod(a, b);
            node.value = static_cast<double>(r);
            node.number_valid = (b != 0.0f) && is_finite_float(r);
            return;
        }

        case ScNodeOp::Sine: {
            const float period = read_val(node.arg[0]);
            const float offset = read_val(node.arg[1]);
            const float min_v = read_val(node.arg[2]);
            const float max_v = read_val(node.arg[3]);
            if (period == 0.0f) {
                node.value = static_cast<double>(min_v);
                node.number_valid = false;
                return;
            }
            const float omega = (2.0f * kPi) / period;
            const float r = min_v + ((max_v - min_v) * std::sin(omega * (timing_f + offset)));
            node.value = static_cast<double>(r);
            node.number_valid = is_finite_float(r);
            return;
        }

        case ScNodeOp::Cos: {
            const float period = read_val(node.arg[0]);
            const float offset = read_val(node.arg[1]);
            const float min_v = read_val(node.arg[2]);
            const float max_v = read_val(node.arg[3]);
            if (period == 0.0f) {
                node.value = static_cast<double>(min_v);
                node.number_valid = false;
                return;
            }
            const float omega = (2.0f * kPi) / period;
            const float r = min_v + ((max_v - min_v) * std::cos(omega * (timing_f + offset)));
            node.value = static_cast<double>(r);
            node.number_valid = is_finite_float(r);
            return;
        }

        case ScNodeOp::Saw: {
            const float period = read_val(node.arg[0]);
            const float offset = read_val(node.arg[1]);
            const float min_v = read_val(node.arg[2]);
            const float max_v = read_val(node.arg[3]);
            if (period == 0.0f) {
                node.value = static_cast<double>(min_v);
                node.number_valid = false;
                return;
            }
            const float looped = std::fmod(timing_f + offset, period);
            const float r = eval_sc_easing(node.easing, min_v, max_v, looped / period);
            node.value = static_cast<double>(r);
            node.number_valid = is_finite_float(r);
            return;
        }

        case ScNodeOp::Noise: {
            const float oct_f = read_val(node.arg[0]);
            const float freq = read_val(node.arg[1]);
            const float min_v = read_val(node.arg[2]);
            const float max_v = read_val(node.arg[3]);
            const float offset = read_val(node.arg[4]);
            const int32_t oct = static_cast<int32_t>(std::clamp(is_finite_float(oct_f) ? oct_f : 1.0f, 1.0f, 32.0f));
            const float at = ((timing_f + offset) / 1000.0f) * freq;
            float n = (oct == 1) ? perlin_noise_1d(at) : perlin_fbm_1d(at, oct);
            n = (n * 0.5f) + 0.5f;
            const float r = min_v + ((max_v - min_v) * n);
            node.value = static_cast<double>(r);
            node.number_valid = is_finite_float(r);
            return;
        }

        case ScNodeOp::Random: {
            const float min_v = read_val(node.arg[0]);
            const float max_v = read_val(node.arg[1]);
            if (ctx.random_at) {
                const double r = ctx.random_at(ctx.userdata, node_id, node.int_param[0],
                                               static_cast<double>(min_v), static_cast<double>(max_v),
                                               ctx.timing);
                node.value = is_finite_double(r) ? r : 0.0;
                node.number_valid = is_finite_double(r);
                return;
            }
            ScRandomState& rst = random_states_[node.state_index];
            const float u = static_cast<float>(random_next_double(rst));
            const float r = min_v + ((max_v - min_v) * u);
            node.value = static_cast<double>(r);
            node.number_valid = is_finite_float(r);
            return;
        }

        case ScNodeOp::Fft: {
            if (!ctx.fft_at) {
                node.value = static_cast<double>(node.float_param[0]);
                node.number_valid = false;
                return;
            }
            const double r = ctx.fft_at(ctx.userdata, node.int_param[0], node.int_param[1],
                                        static_cast<double>(node.float_param[0]),
                                        static_cast<double>(node.float_param[1]),
                                        static_cast<double>(node.float_param[2]),
                                        static_cast<double>(node.float_param[3]),
                                        ctx.timing);
            node.value = is_finite_double(r) ? r : static_cast<double>(node.float_param[0]);
            node.number_valid = is_finite_double(r);
            return;
        }

        case ScNodeOp::CtxTiming:
            node.value = ctx.timing;
            node.number_valid = is_finite_double(node.value);
            return;
        case ScNodeOp::CtxScore:
            node.value = ctx.score;
            node.number_valid = is_finite_double(node.value);
            return;
        case ScNodeOp::CtxCombo:
            node.value = ctx.combo;
            node.number_valid = is_finite_double(node.value);
            return;
        case ScNodeOp::CtxDropRate:
            node.value = ctx.drop_rate;
            node.number_valid = is_finite_double(node.value);
            return;
        case ScNodeOp::CtxGlobalOffset:
            node.value = ctx.global_offset;
            node.number_valid = is_finite_double(node.value);
            return;
        case ScNodeOp::CtxScreenWidth:
            node.value = ctx.screen_width;
            node.number_valid = is_finite_double(node.value);
            return;
        case ScNodeOp::CtxScreenHeight:
            node.value = ctx.screen_height;
            node.number_valid = is_finite_double(node.value);
            return;
        case ScNodeOp::CtxIs16By9:
            node.value = ctx.is_16_by_9;
            node.number_valid = is_finite_double(node.value);
            return;
        case ScNodeOp::CtxIsMirrorOn:
            node.value = ctx.is_mirror_on;
            node.number_valid = is_finite_double(node.value);
            return;
        case ScNodeOp::CtxBpm:
            node.value = ctx.bpm_at ? ctx.bpm_at(ctx.userdata, node.int_param[0], ctx.timing) : ctx.bpm;
            node.number_valid = is_finite_double(node.value);
            return;
        case ScNodeOp::CtxDivisor:
            node.value = ctx.divisor_at ? ctx.divisor_at(ctx.userdata, node.int_param[0], ctx.timing) : ctx.divisor;
            node.number_valid = is_finite_double(node.value);
            return;
        case ScNodeOp::CtxFloor:
            node.value = ctx.floor_at ? ctx.floor_at(ctx.userdata, node.int_param[0], ctx.timing) : ctx.floor;
            node.number_valid = is_finite_double(node.value);
            return;

        case ScNodeOp::TriggerAccumulate:
        case ScNodeOp::TriggerLoop:
        case ScNodeOp::TriggerStack:
        case ScNodeOp::TriggerSet:
            eval_trigger_channel(node, node_id, ctx, frame_judgements, frame_judgement_count);
            return;

        case ScNodeOp::StringKey: {
            if (!publish_text) return;
            char* dst = text_arena_.data() + node.text_buf_offset;
            if (node.slice_count == 0) {
                if (!node.prev_text_initialized || node.text_len != 0) {
                    dst[0] = '\0';
                    node.text_len = 0;
                    node.prev_text_initialized = true;
                    ++node.revision;
                }
                return;
            }
            const ScStringKey* keys = string_keys_.data() + node.slice_offset;
            const uint32_t cnt = node.slice_count;
            uint32_t chosen = 0;
            if (cnt == 1 || ctx.timing <= static_cast<double>(keys[0].timing)) {
                chosen = 0;
            } else if (ctx.timing >= static_cast<double>(keys[cnt - 1].timing)) {
                chosen = cnt - 1;
            } else {
                uint32_t lo = 0, hi = cnt;
                while (lo < hi) {
                    const uint32_t mid = lo + ((hi - lo) >> 1);
                    if (static_cast<double>(keys[mid].timing) <= ctx.timing) lo = mid + 1;
                    else hi = mid;
                }
                chosen = (lo > 0) ? (lo - 1) : 0;
            }
            if (!node.prev_text_initialized || node.prev_key_idx != chosen) {
                const std::string_view sv = pool_string(keys[chosen].str_offset, keys[chosen].str_len);
                const uint32_t len = std::min<uint32_t>(static_cast<uint32_t>(sv.size()), node.text_capacity);
                if (len > 0) std::memcpy(dst, sv.data(), len);
                dst[len] = '\0';
                node.text_len = len;
                node.prev_key_idx = chosen;
                node.prev_text_initialized = true;
                ++node.revision;
            }
            return;
        }

        case ScNodeOp::TextConst: {
            if (!publish_text || node.prev_text_initialized) return;
            const auto& pr = properties_[node.prop_offset];
            const std::string_view sv = pool_string(pr.str_offset, pr.str_len);
            char* dst = text_arena_.data() + node.text_buf_offset;
            const uint32_t len = std::min<uint32_t>(static_cast<uint32_t>(sv.size()), node.text_capacity);
            if (len > 0) std::memcpy(dst, sv.data(), len);
            dst[len] = '\0';
            node.text_len = len;
            node.prev_text_initialized = true;
            ++node.revision;
            return;
        }

        case ScNodeOp::TextKey: {
            if (!publish_text) return;
            char* dst = text_arena_.data() + node.text_buf_offset;
            if (node.slice_count == 0) {
                if (!node.prev_text_initialized || node.text_len != 0) {
                    dst[0] = '\0';
                    node.text_len = 0;
                    node.prev_text_initialized = true;
                    ++node.revision;
                }
                return;
            }
            const ScTextKey* keys = text_keys_.data() + node.slice_offset;
            const uint32_t cnt = node.slice_count;

            auto copy_whole_key = [&](uint32_t kidx) {
                if (node.prev_text_initialized && node.prev_key_idx == kidx && node.prev_blend == INT32_MIN) {
                    return;
                }
                const std::string_view sv = pool_string(keys[kidx].str_offset, keys[kidx].str_len);
                const uint32_t len = std::min<uint32_t>(static_cast<uint32_t>(sv.size()), node.text_capacity);
                if (len > 0) std::memcpy(dst, sv.data(), len);
                dst[len] = '\0';
                node.text_len = len;
                node.prev_key_idx = kidx;
                node.prev_blend = INT32_MIN;
                node.prev_text_initialized = true;
                ++node.revision;
            };

            if (cnt == 1 || ctx.timing <= static_cast<double>(keys[0].timing)) {
                copy_whole_key(0);
                return;
            }
            if (ctx.timing >= static_cast<double>(keys[cnt - 1].timing)) {
                copy_whole_key(cnt - 1);
                return;
            }
            uint32_t lo = 0, hi = cnt;
            while (lo < hi) {
                const uint32_t mid = lo + ((hi - lo) >> 1);
                if (static_cast<double>(keys[mid].timing) <= ctx.timing) lo = mid + 1;
                else hi = mid;
            }
            const uint32_t idx = (lo > 0) ? (lo - 1) : 0;
            const ScTextKey& k1 = keys[idx];
            const ScTextKey& k2 = keys[idx + 1];
            if (k1.timing == k2.timing) {
                copy_whole_key(k1.ordinal > k2.ordinal ? idx : (idx + 1));
                return;
            }

            const float p = static_cast<float>((ctx.timing - static_cast<double>(k1.timing)) /
                                               (static_cast<double>(k2.timing) - k1.timing));
            const int32_t tr_from = static_cast<int32_t>(k2.transition_from);
            const int32_t k1_factor = static_cast<int32_t>(k1.utf16_units) - tr_from;
            const int32_t k2_factor = static_cast<int32_t>(k2.utf16_units) - tr_from;
            const int32_t blend = round_to_int_unity(
                eval_sc_easing(k1.easing, static_cast<float>(k1_factor),
                               static_cast<float>(-k2_factor), p));

            if (node.prev_text_initialized && node.prev_key_idx == idx && node.prev_blend == blend) {
                return;
            }

            const std::string_view s1 = pool_string(k1.str_offset, k1.str_len);
            const std::string_view s2 = pool_string(k2.str_offset, k2.str_len);
            const uint32_t* map1 = utf16_to_utf8_pool_.data() + k1.utf16_map_offset;
            const uint32_t* map2 = utf16_to_utf8_pool_.data() + k2.utf16_map_offset;

            const uint32_t prefix_units = std::min(k2.transition_from, std::min(k1.utf16_units, k2.utf16_units));
            uint32_t out_len = 0;
            if (blend > 0) {
                const uint32_t total_units = std::min(k1.utf16_units, prefix_units + static_cast<uint32_t>(blend));
                const uint32_t byte_end = std::min(map1[total_units], node.text_capacity);
                if (byte_end > 0) std::memcpy(dst, s1.data(), byte_end);
                out_len = byte_end;
            } else {
                const uint32_t pfx_bytes = std::min(map1[prefix_units], node.text_capacity);
                if (pfx_bytes > 0) std::memcpy(dst, s1.data(), pfx_bytes);
                out_len = pfx_bytes;
                const uint32_t take_units = std::min(k2.utf16_units - prefix_units, static_cast<uint32_t>(-blend));
                const uint32_t s2_start = map2[prefix_units];
                const uint32_t s2_end = map2[prefix_units + take_units];
                const uint32_t tail_bytes = std::min(s2_end - s2_start, node.text_capacity - out_len);
                if (tail_bytes > 0) std::memcpy(dst + out_len, s2.data() + s2_start, tail_bytes);
                out_len += tail_bytes;
            }
            dst[out_len] = '\0';
            node.text_len = out_len;
            node.prev_key_idx = idx;
            node.prev_blend = blend;
            node.prev_text_initialized = true;
            ++node.revision;
            return;
        }

        case ScNodeOp::TextValue: {
            if (!publish_text) return;
            const float val = read_val(node.arg[0]);
            if (node.prev_text_initialized && val == node.prev_value_text_input) {
                return;
            }
            char* dst = text_arena_.data() + node.text_buf_offset;
            const uint32_t new_len = format_value_to_text(val, node.int_param[1], dst, node.text_capacity);
            dst[new_len] = '\0';
            node.text_len = new_len;
            node.prev_value_text_input = val;
            node.prev_text_initialized = true;
            ++node.revision;
            return;
        }

        case ScNodeOp::TextConcat: {
            if (!publish_text) return;
            char* dst = text_arena_.data() + node.text_buf_offset;
            uint32_t pos = 0;
            bool changed = !node.prev_text_initialized;
            for (uint32_t k = 0; k < node.slice_count; ++k) {
                const Node& child = nodes_[ref_list_pool_[node.slice_offset + k]];
                const uint32_t clen = std::min(child.text_len, node.text_capacity - pos);
                if (clen > 0) {
                    const char* src = text_arena_.data() + child.text_buf_offset;
                    if (!changed && (pos + clen > node.text_len || std::memcmp(dst + pos, src, clen) != 0)) {
                        changed = true;
                    }
                    std::memcpy(dst + pos, src, clen);
                }
                pos += clen;
            }
            if (pos != node.text_len) changed = true;
            dst[pos] = '\0';
            node.text_len = pos;
            node.prev_text_initialized = true;
            if (changed) ++node.revision;
            return;
        }

        default:
            (void)timing_i;
            return;
    }
}

bool ScGraph::sample_with_history(const ScContext& ctx) noexcept {
    const double target_timing = ctx.timing;
    const ScJudgementEvent* events = ctx.judgements;
    const size_t event_count = ctx.judgement_history_available ? ctx.judgement_count : 0;
    if (event_count > 0 && !events) return false;

    if (!history_sampled_ || target_timing < last_history_timing_ ||
        event_count < judgement_cursor_ ||
        (judgement_cursor_ < event_count &&
         static_cast<double>(events[judgement_cursor_].timing_ms) < last_history_timing_)) {
        reset_triggers();
    }

    constexpr double kNoTime = 1e18;
    constexpr double kFixedStepMinTiming = -10000.0; // Sentinel keyframes at -999999/-1000000 visit as O(1) landmarks.
    constexpr size_t kMaxSteps = 600000u;
    size_t steps = 0;
    ScContext frame = ctx;

    const double raw_start = observe_landmarks_.empty() ? 0.0 : std::min(0.0, double(observe_landmarks_.front()));
    const double fixed_floor = std::max(kFixedStepMinTiming, raw_start);
    const double bounded_start = std::max(kFixedStepMinTiming, fixed_step_start_);
    if (needs_fixed_steps_) {
        const double step_from = history_sampled_
            ? std::max(kFixedStepMinTiming, last_history_timing_)
            : (fixed_step_unbounded_ ? fixed_floor : std::min(fixed_floor, bounded_start));
        const double step_to = fixed_step_unbounded_ ? target_timing : std::min(target_timing, fixed_step_end_);
        if (step_to > step_from && (step_to - step_from) >= kMaxSteps - 1) return false;
    }
    while (steps++ < kMaxSteps) {
        ++evaluation_step_;
        const double event_time = (judgement_cursor_ < event_count)
                                      ? static_cast<double>(events[judgement_cursor_].timing_ms)
                                      : kNoTime;
        while (landmark_cursor_ < observe_landmarks_.size() &&
               static_cast<double>(observe_landmarks_[landmark_cursor_]) <= last_history_timing_) {
            ++landmark_cursor_;
        }
        const double lm_time = (landmark_cursor_ < observe_landmarks_.size())
                                   ? static_cast<double>(observe_landmarks_[landmark_cursor_])
                                   : kNoTime;

        double at = target_timing;
        if (needs_fixed_steps_) {
            const double next_step = history_sampled_
                ? std::max(fixed_step_unbounded_ ? fixed_floor : bounded_start,
                           std::floor(last_history_timing_) + 1.0)
                : (fixed_step_unbounded_ ? fixed_floor : bounded_start);
            if (fixed_step_unbounded_ || next_step <= fixed_step_end_) {
                at = std::min(at, next_step);
            }
        }
        if (event_time < at) at = event_time;
        if (lm_time < at) at = lm_time;
        if (at == lm_time && landmark_cursor_ < observe_landmarks_.size()) {
            ++landmark_cursor_;
        }

        const ScJudgementEvent* batch_ptr = nullptr;
        size_t batch_cnt = 0;
        if (at == event_time && judgement_cursor_ < event_count) {
            const size_t first = judgement_cursor_++;
            while (judgement_cursor_ < event_count &&
                   static_cast<double>(events[judgement_cursor_].timing_ms) == at) {
                ++judgement_cursor_;
            }
            batch_ptr = events + first;
            batch_cnt = judgement_cursor_ - first;
            history_score_ = static_cast<double>(events[judgement_cursor_ - 1].score);
            history_combo_ = static_cast<double>(events[judgement_cursor_ - 1].combo);
        }

        if (at < target_timing) {
            frame.timing = at;
            if (ctx.judgement_history_available) {
                frame.score = history_score_;
                frame.combo = history_combo_;
            }
            for (uint32_t uid : history_eval_order_) {
                auto& node = nodes_[uid];
                const auto before = node.value;
                evaluate_node(uid, frame, batch_ptr, batch_cnt, false);
                if (node.is_numeric && before != node.value) ++node.revision;
            }
            history_sampled_ = true;
            last_history_timing_ = at;
            continue;
        }

        if (!ctx.judgement_history_available) {
            batch_ptr = ctx.judgements;
            batch_cnt = ctx.judgement_count;
        }
        if (batch_cnt > 0) {
            frame = ctx;
            if (ctx.judgement_history_available) {
                frame.score = history_score_;
                frame.combo = history_combo_;
            }
        }
        const ScContext& final_ctx = (batch_cnt > 0) ? frame : ctx;
        for (uint32_t uid : active_eval_order_) {
            const double prev_val = nodes_[uid].value;
            const bool prev_valid = nodes_[uid].number_valid;
            evaluate_node(uid, final_ctx, batch_ptr, batch_cnt, true);
            if (nodes_[uid].is_numeric) {
                if (!is_finite_double(nodes_[uid].value)) {
                    nodes_[uid].value = 0.0;
                    nodes_[uid].number_valid = false;
                }
                if (!prev_valid || nodes_[uid].revision == 0 || nodes_[uid].value != prev_val) {
                    ++nodes_[uid].revision;
                }
            }
        }
        history_sampled_ = true;
        last_history_timing_ = target_timing;
        return true;
    }

    return false;
}

bool ScGraph::sample(const ScContext& ctx) noexcept {
    if (!is_finite_double(ctx.timing) || ctx.timing < INT32_MIN || ctx.timing > INT32_MAX) return false;

    if (ctx.discontinuity) reset_triggers();
    const bool use_history = (ctx.judgement_history_available || !observe_states_.empty()) &&
                             !ctx.trigger_at && !history_eval_order_.empty();
    if (use_history) {
        return sample_with_history(ctx);
    }

    history_sampled_ = false;
    ++evaluation_step_;
    for (uint32_t uid : active_eval_order_) {
        const double prev_val = nodes_[uid].value;
        const bool prev_valid = nodes_[uid].number_valid;
        evaluate_node(uid, ctx, ctx.judgements, ctx.judgement_count, true);
        if (nodes_[uid].is_numeric) {
            if (!is_finite_double(nodes_[uid].value)) {
                nodes_[uid].value = 0.0;
                nodes_[uid].number_valid = false;
            }
            if (!prev_valid || nodes_[uid].revision == 0 || nodes_[uid].value != prev_val) {
                ++nodes_[uid].revision;
            }
        }
    }
    return true;
}

bool ScGraph::draws_disjoint(const ScDrawChannels* draws, size_t count) const noexcept {
    if (count <= 1) return true;
    if (!draws) return false;

    constexpr size_t kMaxLandmarks = 1024u;
    constexpr size_t kMaxActiveIntervals = 512u;
    constexpr double kActiveThreshold = 0.5;
    constexpr double kScaleEps = 1e-6;
    constexpr double kRootPad = 1e-9;

    if (count * 2u > kMaxActiveIntervals) return false;

    auto is_analytic_channel = [&](int32_t nid) noexcept -> bool {
        if (nid < 0) return true;
        if (static_cast<size_t>(nid) >= nodes_.size()) return false;
        const Node& nd = nodes_[static_cast<size_t>(nid)];
        if (!nd.is_numeric) return false;
        if (!nd.varies) return true;
        if (nd.op != ScNodeOp::Key) return false;
        if (nd.slice_count <= 1) return true;
        const ScValueKey* keys = value_keys_.data() + nd.slice_offset;
        for (uint32_t k = 0; k + 1 < nd.slice_count; ++k) {
            const ScValueKey& k1 = keys[k];
            const ScValueKey& k2 = keys[k + 1];
            if (k1.timing == k2.timing) continue;
            if (k1.value == k2.value) continue;
            if (k1.easing != ScEasing::Linear &&
                k1.easing != ScEasing::InConst &&
                k1.easing != ScEasing::OutConst &&
                k1.easing != ScEasing::InOutConst) {
                return false;
            }
        }
        return true;
    };

    double landmarks[kMaxLandmarks];
    size_t landmark_count = 0;
    auto push_landmark = [&](double t) noexcept -> bool {
        if (!is_finite_double(t) || landmark_count >= kMaxLandmarks) return false;
        landmarks[landmark_count++] = t;
        return true;
    };

    auto collect_landmarks = [&](int32_t nid) noexcept -> bool {
        if (!is_analytic_channel(nid)) return false;
        if (nid < 0) return true;
        const Node& nd = nodes_[static_cast<size_t>(nid)];
        if (nd.op == ScNodeOp::Key && nd.varies && nd.slice_count > 0) {
            const ScValueKey* keys = value_keys_.data() + nd.slice_offset;
            for (uint32_t k = 0; k < nd.slice_count; ++k) {
                if (!push_landmark(static_cast<double>(keys[k].timing))) return false;
                if (k + 1 < nd.slice_count &&
                    keys[k].timing != keys[k + 1].timing &&
                    keys[k].easing == ScEasing::InOutConst &&
                    keys[k].value != keys[k + 1].value) {
                    const double mid = 0.5 * (static_cast<double>(keys[k].timing) +
                                              static_cast<double>(keys[k + 1].timing));
                    if (!push_landmark(mid)) return false;
                }
            }
        }
        return true;
    };

    for (size_t i = 0; i < count; ++i) {
        if (!collect_landmarks(draws[i].active) ||
            !collect_landmarks(draws[i].parent_active) ||
            !collect_landmarks(draws[i].scale_x)) {
            return false;
        }
    }

    auto eval_at_point = [&](int32_t nid, double t, double def) noexcept -> double {
        if (nid < 0) return def;
        const Node& nd = nodes_[static_cast<size_t>(nid)];
        if (!nd.varies) return nd.value;
        if (nd.slice_count == 0) return 0.0;
        const ScValueKey* keys = value_keys_.data() + nd.slice_offset;
        const uint32_t cnt = nd.slice_count;
        if (cnt == 1 || t <= static_cast<double>(keys[0].timing)) {
            return static_cast<double>(keys[0].value);
        }
        if (t >= static_cast<double>(keys[cnt - 1].timing)) {
            return static_cast<double>(keys[cnt - 1].value);
        }
        uint32_t lo = 0, hi = cnt;
        while (lo < hi) {
            const uint32_t mid = lo + ((hi - lo) >> 1);
            if (static_cast<double>(keys[mid].timing) <= t) lo = mid + 1;
            else hi = mid;
        }
        const uint32_t idx = (lo > 0) ? (lo - 1) : 0;
        const ScValueKey& k1 = keys[idx];
        const ScValueKey& k2 = keys[idx + 1];
        if (k1.timing == k2.timing) {
            return static_cast<double>(k1.ordinal > k2.ordinal ? k1.value : k2.value);
        }
        const float p = static_cast<float>((t - static_cast<double>(k1.timing)) /
                                           (static_cast<double>(k2.timing) - k1.timing));
        return static_cast<double>(eval_sc_easing(k1.easing, k1.value, k2.value, p));
    };

    auto check_point = [&](double t) noexcept -> bool {
        size_t visible = 0;
        for (size_t i = 0; i < count; ++i) {
            const double a = eval_at_point(draws[i].active, t, 1.0);
            const double pa = eval_at_point(draws[i].parent_active, t, 1.0);
            const double sx = eval_at_point(draws[i].scale_x, t, 1.0);
            if (a >= kActiveThreshold && pa >= kActiveThreshold && std::fabs(sx) > kScaleEps) {
                if (++visible > 1) return false;
            }
        }
        return true;
    };

    if (landmark_count == 0) {
        return check_point(0.0);
    }

    std::sort(landmarks, landmarks + landmark_count);
    size_t uniq = 0;
    for (size_t i = 0; i < landmark_count; ++i) {
        if (uniq == 0 || landmarks[i] != landmarks[uniq - 1]) {
            landmarks[uniq++] = landmarks[i];
        }
    }

    // Open ray (-inf, landmarks[0]) and open ray (landmarks[uniq - 1], +inf) are purely constant.
    if (!check_point(landmarks[0] - 1.0)) return false;
    if (!check_point(landmarks[uniq - 1] + 1.0)) return false;
    for (size_t k = 0; k < uniq; ++k) {
        if (!check_point(landmarks[k])) return false;
    }

    // Exact analytic open-interval overlap check on every (landmarks[k], landmarks[k + 1]).
    struct SubInterval {
        double lo = 0.0;
        double hi = 1.0;
        bool lo_closed = false;
        bool hi_closed = false;

        bool empty() const noexcept {
            if (lo > hi) return true;
            if (lo == hi) return !(lo_closed && hi_closed);
            return false;
        }
    };

    auto intersect = [](const SubInterval& a, const SubInterval& b) noexcept -> SubInterval {
        SubInterval out{};
        if (a.lo > b.lo) {
            out.lo = a.lo;
            out.lo_closed = a.lo_closed;
        } else if (b.lo > a.lo) {
            out.lo = b.lo;
            out.lo_closed = b.lo_closed;
        } else {
            out.lo = a.lo;
            out.lo_closed = a.lo_closed && b.lo_closed;
        }
        if (a.hi < b.hi) {
            out.hi = a.hi;
            out.hi_closed = a.hi_closed;
        } else if (b.hi < a.hi) {
            out.hi = b.hi;
            out.hi_closed = b.hi_closed;
        } else {
            out.hi = a.hi;
            out.hi_closed = a.hi_closed && b.hi_closed;
        }
        return out;
    };

    auto solve_ge = [&](double v0, double v1, double thresh) noexcept -> SubInterval {
        const SubInterval full{0.0, 1.0, false, false};
        const SubInterval none{1.0, 0.0, false, false};
        const double dv = v1 - v0;
        if (dv == 0.0) return (v0 >= thresh) ? full : none;
        const double r = (thresh - v0) / dv;
        if (dv > 0.0) {
            const double lo = (r > 0.0 && r < 1.0) ? std::max(0.0, r - kRootPad) : r;
            return intersect(full, SubInterval{lo, 1.0, true, false});
        }
        const double hi = (r > 0.0 && r < 1.0) ? std::min(1.0, r + kRootPad) : r;
        return intersect(full, SubInterval{0.0, hi, false, true});
    };

    auto solve_gt = [&](double v0, double v1, double thresh) noexcept -> SubInterval {
        const SubInterval full{0.0, 1.0, false, false};
        const SubInterval none{1.0, 0.0, false, false};
        const double dv = v1 - v0;
        if (dv == 0.0) return (v0 > thresh) ? full : none;
        const double r = (thresh - v0) / dv;
        if (dv > 0.0) {
            const double lo = (r > 0.0 && r < 1.0) ? std::max(0.0, r - kRootPad) : r;
            return intersect(full, SubInterval{lo, 1.0, false, false});
        }
        const double hi = (r > 0.0 && r < 1.0) ? std::min(1.0, r + kRootPad) : r;
        return intersect(full, SubInterval{0.0, hi, false, false});
    };

    auto segment_linear = [&](int32_t nid, double t_l, double t_r, double def,
                              double& v0, double& v1) noexcept -> bool {
        if (nid < 0) {
            v0 = v1 = def;
            return true;
        }
        const Node& nd = nodes_[static_cast<size_t>(nid)];
        if (!nd.varies) {
            v0 = v1 = nd.value;
            return true;
        }
        if (nd.slice_count == 0) {
            v0 = v1 = 0.0;
            return true;
        }
        const ScValueKey* keys = value_keys_.data() + nd.slice_offset;
        const uint32_t cnt = nd.slice_count;
        if (cnt == 1 || t_r <= static_cast<double>(keys[0].timing)) {
            v0 = v1 = static_cast<double>(keys[0].value);
            return true;
        }
        if (t_l >= static_cast<double>(keys[cnt - 1].timing)) {
            v0 = v1 = static_cast<double>(keys[cnt - 1].value);
            return true;
        }
        uint32_t lo = 0, hi = cnt;
        while (lo < hi) {
            const uint32_t mid = lo + ((hi - lo) >> 1);
            if (static_cast<double>(keys[mid].timing) <= t_l) lo = mid + 1;
            else hi = mid;
        }
        const uint32_t idx = (lo > 0) ? (lo - 1) : 0;
        if (idx + 1 >= cnt) {
            v0 = v1 = static_cast<double>(keys[cnt - 1].value);
            return true;
        }
        const ScValueKey& k1 = keys[idx];
        const ScValueKey& k2 = keys[idx + 1];
        if (k1.value == k2.value) {
            v0 = v1 = static_cast<double>(k1.value);
            return true;
        }
        const double k1_t = static_cast<double>(k1.timing);
        const double k2_t = static_cast<double>(k2.timing);
        const double span = k2_t - k1_t;
        if (span <= 0.0) {
            v0 = v1 = static_cast<double>(k1.ordinal > k2.ordinal ? k1.value : k2.value);
            return true;
        }
        switch (k1.easing) {
            case ScEasing::InConst:
                v0 = v1 = static_cast<double>(k1.value);
                return true;
            case ScEasing::OutConst:
                v0 = v1 = static_cast<double>(k2.value);
                return true;
            case ScEasing::InOutConst: {
                const double p_mid = (0.5 * (t_l + t_r) - k1_t) / span;
                v0 = v1 = static_cast<double>(p_mid >= 0.5 ? k2.value : k1.value);
                return true;
            }
            case ScEasing::Linear: {
                const double dv = static_cast<double>(k2.value) - static_cast<double>(k1.value);
                v0 = static_cast<double>(k1.value) + dv * ((t_l - k1_t) / span);
                v1 = static_cast<double>(k1.value) + dv * ((t_r - k1_t) / span);
                return true;
            }
            default:
                return false;
        }
    };

    SubInterval active_ivs[kMaxActiveIntervals];
    for (size_t k = 0; k + 1 < uniq; ++k) {
        const double t_l = landmarks[k];
        const double t_r = landmarks[k + 1];
        size_t iv_count = 0;

        for (size_t i = 0; i < count; ++i) {
            double a0 = 1.0, a1 = 1.0, pa0 = 1.0, pa1 = 1.0, sx0 = 1.0, sx1 = 1.0;
            if (!segment_linear(draws[i].active, t_l, t_r, 1.0, a0, a1) ||
                !segment_linear(draws[i].parent_active, t_l, t_r, 1.0, pa0, pa1) ||
                !segment_linear(draws[i].scale_x, t_l, t_r, 1.0, sx0, sx1)) {
                return false;
            }
            const SubInterval ap = intersect(
                solve_ge(a0, a1, kActiveThreshold),
                solve_ge(pa0, pa1, kActiveThreshold));
            if (ap.empty()) continue;

            const SubInterval pos_sx = intersect(ap, solve_gt(sx0, sx1, kScaleEps));
            if (!pos_sx.empty()) {
                if (iv_count >= kMaxActiveIntervals) return false;
                active_ivs[iv_count++] = pos_sx;
            }
            const SubInterval neg_sx = intersect(ap, solve_gt(-sx0, -sx1, kScaleEps));
            if (!neg_sx.empty()) {
                if (iv_count >= kMaxActiveIntervals) return false;
                active_ivs[iv_count++] = neg_sx;
            }
        }

        if (iv_count <= 1) continue;
        std::sort(active_ivs, active_ivs + iv_count,
                  [](const SubInterval& a, const SubInterval& b) noexcept {
                      if (a.lo != b.lo) return a.lo < b.lo;
                      return a.lo_closed && !b.lo_closed;
                  });
        double cur_hi = active_ivs[0].hi;
        bool cur_hi_closed = active_ivs[0].hi_closed;
        for (size_t j = 1; j < iv_count; ++j) {
            if (active_ivs[j].lo < cur_hi ||
                (active_ivs[j].lo == cur_hi && cur_hi_closed && active_ivs[j].lo_closed)) {
                return false;
            }
            if (active_ivs[j].hi > cur_hi ||
                (active_ivs[j].hi == cur_hi && active_ivs[j].hi_closed)) {
                cur_hi = active_ivs[j].hi;
                cur_hi_closed = active_ivs[j].hi_closed;
            }
        }
    }

    return true;
}

std::string ScGraph::to_json() const {
    std::string out;
    out.reserve(nodes_.size() * 64u + 16u);
    out.push_back('[');
    for (size_t i = 0; i < nodes_.size(); ++i) {
        if (i > 0) out.push_back(',');
        const Node& node = nodes_[i];
        out += "{\"Type\":";
        append_escaped_wire_string(out, pool_string(node.type_offset, node.type_len));
        out += ",\"Properties\":[";
        for (uint32_t j = 0; j < node.prop_count; ++j) {
            if (j > 0) out.push_back(',');
            const ScProperty& p = properties_[node.prop_offset + j];
            switch (p.kind) {
                case ScPropKind::Null:
                case ScPropKind::Invalid:
                    out += "null";
                    break;
                case ScPropKind::Bool:
                    out += p.bool_val ? "true" : "false";
                    break;
                case ScPropKind::Ref:
                    out += std::to_string(p.ref_val);
                    break;
                case ScPropKind::Number: {
                    int32_t iv = 0;
                    if (as_exact_i32(p.num_val, &iv)) {
                        out += std::to_string(iv);
                    } else {
                        char buf[64]{};
                        std::snprintf(buf, sizeof(buf), "%.9g", p.num_val);
                        out += buf;
                    }
                    break;
                }
                case ScPropKind::String:
                    append_escaped_wire_string(out, pool_string(p.str_offset, p.str_len));
                    break;
            }
        }
        out += "]}";
    }
    out.push_back(']');
    return out;
}

uint32_t ScGraph::node_required_context(uint32_t node_id) const noexcept {
    return node_id < nodes_.size() ? nodes_[node_id].required_context : SC_CTX_NONE;
}

ScNodeOp ScGraph::node_op(uint32_t node_id) const noexcept {
    return node_id < nodes_.size() ? nodes_[node_id].op : ScNodeOp::Unknown;
}

std::string_view ScGraph::node_type(uint32_t node_id) const noexcept {
    if (node_id >= nodes_.size()) return {};
    return pool_string(nodes_[node_id].type_offset, nodes_[node_id].type_len);
}

bool ScGraph::node_is_controller(uint32_t node_id) const noexcept {
    return node_id < nodes_.size() && nodes_[node_id].is_controller;
}

bool ScGraph::node_is_runnable(uint32_t node_id) const noexcept {
    return node_id < nodes_.size() && nodes_[node_id].runnable;
}

bool ScGraph::node_is_clone(uint32_t node_id) const noexcept {
    return node_id < nodes_.size() && nodes_[node_id].is_clone;
}

ScPostEffectKind ScGraph::node_post_effect(uint32_t node_id) const noexcept {
    return node_id < nodes_.size() ? nodes_[node_id].post_effect : ScPostEffectKind::None;
}

size_t ScGraph::property_count(uint32_t node_id) const noexcept {
    return node_id < nodes_.size() ? nodes_[node_id].prop_count : 0u;
}

ScPropKind ScGraph::property_kind(uint32_t node_id, size_t prop_idx) const noexcept {
    if (node_id >= nodes_.size() || prop_idx >= nodes_[node_id].prop_count) return ScPropKind::Invalid;
    return properties_[nodes_[node_id].prop_offset + prop_idx].kind;
}

bool ScGraph::property_ref(uint32_t node_id, size_t prop_idx, int32_t* out) const noexcept {
    if (!out || node_id >= nodes_.size() || prop_idx >= nodes_[node_id].prop_count) return false;
    const ScProperty& p = properties_[nodes_[node_id].prop_offset + prop_idx];
    if (p.kind != ScPropKind::Ref) return false;
    *out = p.ref_val;
    return true;
}

bool ScGraph::property_bool(uint32_t node_id, size_t prop_idx, bool* out) const noexcept {
    if (!out || node_id >= nodes_.size() || prop_idx >= nodes_[node_id].prop_count) return false;
    const ScProperty& p = properties_[nodes_[node_id].prop_offset + prop_idx];
    if (p.kind != ScPropKind::Bool) return false;
    *out = p.bool_val;
    return true;
}

bool ScGraph::property_number(uint32_t node_id, size_t prop_idx, double* out) const noexcept {
    if (!out || node_id >= nodes_.size() || prop_idx >= nodes_[node_id].prop_count) return false;
    const ScProperty& p = properties_[nodes_[node_id].prop_offset + prop_idx];
    if (p.kind != ScPropKind::Number) return false;
    *out = p.num_val;
    return true;
}

std::string_view ScGraph::property_string(uint32_t node_id, size_t prop_idx) const noexcept {
    if (node_id >= nodes_.size() || prop_idx >= nodes_[node_id].prop_count) return {};
    const ScProperty& p = properties_[nodes_[node_id].prop_offset + prop_idx];
    if (p.kind != ScPropKind::String) return {};
    return pool_string(p.str_offset, p.str_len);
}

bool ScGraph::module_span(uint32_t node_id, ScModuleId mod, ScModuleSpan* out) const noexcept {
    if (!out || node_id >= nodes_.size() || mod >= ScModuleId::Count) return false;
    const auto& span = nodes_[node_id].modules[static_cast<size_t>(mod)];
    if (!span.present) return false;
    *out = span;
    return true;
}

bool ScGraph::channel_varies(uint32_t node_id) const noexcept {
    return node_id < nodes_.size() && nodes_[node_id].varies;
}

bool ScGraph::channel_is_folded_constant(uint32_t node_id) const noexcept {
    return node_id < nodes_.size() && nodes_[node_id].folded_constant;
}

bool ScGraph::number_value(uint32_t node_id, double* out) const noexcept {
    if (!out || node_id >= nodes_.size()) return false;
    const Node& nd = nodes_[node_id];
    if (!nd.is_numeric || !nd.number_valid) return false;
    *out = nd.value;
    return true;
}

float ScGraph::number_value_or(uint32_t node_id, float fallback) const noexcept {
    if (node_id >= nodes_.size()) return fallback;
    const Node& nd = nodes_[node_id];
    if (!nd.is_numeric || !nd.number_valid) return fallback;
    return static_cast<float>(nd.value);
}

std::string_view ScGraph::text_value(uint32_t node_id) const noexcept {
    if (node_id >= nodes_.size()) return {};
    const Node& nd = nodes_[node_id];
    if (!nd.is_string && !nd.is_text) return {};
    if (nd.text_buf_offset + nd.text_len > text_arena_.size()) return {};
    return std::string_view(text_arena_.data() + nd.text_buf_offset, nd.text_len);
}

size_t ScGraph::text_capacity(uint32_t node_id) const noexcept {
    if (node_id >= nodes_.size()) return 0u;
    const Node& nd = nodes_[node_id];
    return (nd.is_string || nd.is_text) ? nd.text_capacity : 0u;
}

uint64_t ScGraph::text_revision(uint32_t node_id) const noexcept {
    return node_id < nodes_.size() ? nodes_[node_id].revision : 0u;
}

uint64_t ScGraph::node_revision(uint32_t node_id) const noexcept {
    return node_id < nodes_.size() ? nodes_[node_id].revision : 0u;
}

} // namespace ark_scenecontrol
