#pragma once

/**
 * Minimal, strict, zero-dependency RFC 8259 UTF-8 JSON value + parser/serializer
 * for standalone first-party extensions (`ark.partners`).
 *
 * Compiles strictly against the C++20 standard library ONLY (ADR-005 compliant).
 */

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace ark_partners_ext {

struct JsonValue {
    using Array = std::vector<JsonValue>;
    using Object = std::map<std::string, JsonValue, std::less<>>;

    enum class Kind : uint8_t {
        Null = 0,
        Bool,
        Int,
        Double,
        String,
        Array,
        Object,
    };

    Kind kind = Kind::Null;
    bool bool_val = false;
    int64_t int_val = 0;
    double double_val = 0.0;
    std::string str_val;
    Array arr_val;
    Object obj_val;

    static JsonValue null() { return JsonValue{}; }
    static JsonValue boolean(bool v) {
        JsonValue j;
        j.kind = Kind::Bool;
        j.bool_val = v;
        return j;
    }
    static JsonValue integer(int64_t v) {
        JsonValue j;
        j.kind = Kind::Int;
        j.int_val = v;
        j.double_val = static_cast<double>(v);
        return j;
    }
    static JsonValue number(double v) {
        JsonValue j;
        j.kind = Kind::Double;
        j.double_val = std::isfinite(v) ? v : 0.0;
        j.int_val = static_cast<int64_t>(j.double_val);
        return j;
    }
    static JsonValue string(std::string v) {
        JsonValue j;
        j.kind = Kind::String;
        j.str_val = std::move(v);
        return j;
    }
    static JsonValue array(Array v = {}) {
        JsonValue j;
        j.kind = Kind::Array;
        j.arr_val = std::move(v);
        return j;
    }
    static JsonValue object(Object v = {}) {
        JsonValue j;
        j.kind = Kind::Object;
        j.obj_val = std::move(v);
        return j;
    }

    [[nodiscard]] bool is_null() const noexcept { return kind == Kind::Null; }
    [[nodiscard]] bool is_bool() const noexcept { return kind == Kind::Bool; }
    [[nodiscard]] bool is_number() const noexcept { return kind == Kind::Int || kind == Kind::Double; }
    [[nodiscard]] bool is_string() const noexcept { return kind == Kind::String; }
    [[nodiscard]] bool is_array() const noexcept { return kind == Kind::Array; }
    [[nodiscard]] bool is_object() const noexcept { return kind == Kind::Object; }

    [[nodiscard]] double as_double(double def = 0.0) const noexcept {
        if (kind == Kind::Double) return std::isfinite(double_val) ? double_val : def;
        if (kind == Kind::Int) return static_cast<double>(int_val);
        return def;
    }
    [[nodiscard]] float as_float(float def = 0.0f) const noexcept {
        return static_cast<float>(as_double(def));
    }
    [[nodiscard]] int64_t as_i64(int64_t def = 0) const noexcept {
        if (kind == Kind::Int) return int_val;
        if (kind == Kind::Double && std::isfinite(double_val)) return static_cast<int64_t>(double_val);
        return def;
    }
    [[nodiscard]] int32_t as_i32(int32_t def = 0) const noexcept {
        return static_cast<int32_t>(as_i64(def));
    }
    [[nodiscard]] bool as_bool(bool def = false) const noexcept {
        return kind == Kind::Bool ? bool_val : def;
    }
    [[nodiscard]] std::string as_string(std::string_view def = {}) const {
        return kind == Kind::String ? str_val : std::string(def);
    }

    [[nodiscard]] const JsonValue* find(std::string_view key) const noexcept {
        if (kind != Kind::Object) return nullptr;
        auto it = obj_val.find(key);
        return it == obj_val.end() ? nullptr : &it->second;
    }
};

inline void json_append_escaped(std::string& out, std::string_view s) {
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

inline void json_serialize_impl(const JsonValue& v, std::string& out) {
    switch (v.kind) {
        case JsonValue::Kind::Null:
            out += "null";
            break;
        case JsonValue::Kind::Bool:
            out += v.bool_val ? "true" : "false";
            break;
        case JsonValue::Kind::Int:
            out += std::to_string(v.int_val);
            break;
        case JsonValue::Kind::Double: {
            if (!std::isfinite(v.double_val)) {
                out += "0";
            } else {
                char buf[64]{};
                std::snprintf(buf, sizeof(buf), "%.6g", v.double_val);
                out += buf;
            }
            break;
        }
        case JsonValue::Kind::String:
            json_append_escaped(out, v.str_val);
            break;
        case JsonValue::Kind::Array:
            out.push_back('[');
            for (size_t i = 0; i < v.arr_val.size(); ++i) {
                if (i > 0) out.push_back(',');
                json_serialize_impl(v.arr_val[i], out);
            }
            out.push_back(']');
            break;
        case JsonValue::Kind::Object: {
            out.push_back('{');
            bool first = true;
            for (const auto& [k, val] : v.obj_val) {
                if (!first) out.push_back(',');
                first = false;
                json_append_escaped(out, k);
                out.push_back(':');
                json_serialize_impl(val, out);
            }
            out.push_back('}');
            break;
        }
    }
}

inline std::string json_serialize(const JsonValue& v) {
    std::string out;
    out.reserve(256);
    json_serialize_impl(v, out);
    return out;
}

class JsonParser {
public:
    explicit JsonParser(std::string_view input) : s_(input) {}

    bool parse(JsonValue& out, std::string* err = nullptr) {
        skip_ws();
        if (!parse_value(out, 0, err)) return false;
        skip_ws();
        if (pos_ != s_.size()) {
            if (err) *err = "trailing characters after JSON value";
            return false;
        }
        return true;
    }

private:
    static constexpr int kMaxDepth = 64;
    static constexpr size_t kMaxValues = 200000;

    void skip_ws() noexcept {
        while (pos_ < s_.size()) {
            const char c = s_[pos_];
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n') ++pos_;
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

    bool parse_hex4(uint32_t& out) noexcept {
        if (pos_ + 4 > s_.size()) return false;
        uint32_t val = 0;
        for (int i = 0; i < 4; ++i) {
            const char c = s_[pos_++];
            val <<= 4;
            if (c >= '0' && c <= '9') val |= static_cast<uint32_t>(c - '0');
            else if (c >= 'a' && c <= 'f') val |= static_cast<uint32_t>(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') val |= static_cast<uint32_t>(c - 'A' + 10);
            else return false;
        }
        out = val;
        return true;
    }

    bool parse_string(std::string& out, std::string* err) {
        if (pos_ >= s_.size() || s_[pos_] != '"') {
            if (err) *err = "expected '\"'";
            return false;
        }
        ++pos_;
        out.clear();
        while (pos_ < s_.size()) {
            const char c = s_[pos_++];
            if (c == '"') return true;
            if (static_cast<unsigned char>(c) < 0x20u) {
                if (err) *err = "unescaped control character in JSON string";
                return false;
            }
            if (c == '\\') {
                if (pos_ >= s_.size()) {
                    if (err) *err = "unterminated escape sequence";
                    return false;
                }
                const char esc = s_[pos_++];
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
                        uint32_t u1 = 0;
                        if (!parse_hex4(u1)) {
                            if (err) *err = "invalid \\uXXXX escape";
                            return false;
                        }
                        if (u1 >= 0xD800u && u1 <= 0xDBFFu) {
                            if (pos_ + 2 <= s_.size() && s_[pos_] == '\\' && s_[pos_ + 1] == 'u') {
                                pos_ += 2;
                                uint32_t u2 = 0;
                                if (!parse_hex4(u2) || u2 < 0xDC00u || u2 > 0xDFFFu) {
                                    if (err) *err = "invalid UTF-16 surrogate pair";
                                    return false;
                                }
                                u1 = 0x10000u + (((u1 - 0xD800u) << 10) | (u2 - 0xDC00u));
                            } else {
                                if (err) *err = "unpaired high surrogate";
                                return false;
                            }
                        }
                        if (!append_utf8(out, u1)) return false;
                        break;
                    }
                    default:
                        if (err) *err = "invalid escape character";
                        return false;
                }
            } else {
                out.push_back(c);
            }
        }
        if (err) *err = "unterminated JSON string";
        return false;
    }

    bool parse_number(JsonValue& out, std::string* err) {
        const size_t start = pos_;
        if (pos_ < s_.size() && s_[pos_] == '-') ++pos_;
        if (pos_ >= s_.size() || s_[pos_] < '0' || s_[pos_] > '9') {
            if (err) *err = "invalid number";
            return false;
        }
        if (s_[pos_] == '0') {
            ++pos_;
        } else {
            while (pos_ < s_.size() && s_[pos_] >= '0' && s_[pos_] <= '9') ++pos_;
        }
        bool is_float = false;
        if (pos_ < s_.size() && s_[pos_] == '.') {
            is_float = true;
            ++pos_;
            if (pos_ >= s_.size() || s_[pos_] < '0' || s_[pos_] > '9') {
                if (err) *err = "invalid fractional number";
                return false;
            }
            while (pos_ < s_.size() && s_[pos_] >= '0' && s_[pos_] <= '9') ++pos_;
        }
        if (pos_ < s_.size() && (s_[pos_] == 'e' || s_[pos_] == 'E')) {
            is_float = true;
            ++pos_;
            if (pos_ < s_.size() && (s_[pos_] == '+' || s_[pos_] == '-')) ++pos_;
            if (pos_ >= s_.size() || s_[pos_] < '0' || s_[pos_] > '9') {
                if (err) *err = "invalid exponent";
                return false;
            }
            while (pos_ < s_.size() && s_[pos_] >= '0' && s_[pos_] <= '9') ++pos_;
        }
        const std::string token(s_.substr(start, pos_ - start));
        if (!is_float) {
            char* endp = nullptr;
            const long long iv = std::strtoll(token.c_str(), &endp, 10);
            if (endp && *endp == '\0') {
                out = JsonValue::integer(static_cast<int64_t>(iv));
                return true;
            }
        }
        char* endp = nullptr;
        const double dv = std::strtod(token.c_str(), &endp);
        if (!endp || *endp != '\0' || !std::isfinite(dv)) {
            if (err) *err = "number out of range";
            return false;
        }
        out = JsonValue::number(dv);
        return true;
    }

    bool parse_value(JsonValue& out, int depth, std::string* err) {
        if (depth > kMaxDepth) {
            if (err) *err = "JSON nesting depth exceeded";
            return false;
        }
        if (++value_count_ > kMaxValues) {
            if (err) *err = "JSON value count limit exceeded";
            return false;
        }
        skip_ws();
        if (pos_ >= s_.size()) {
            if (err) *err = "unexpected end of JSON";
            return false;
        }
        const char c = s_[pos_];
        if (c == '"') {
            std::string str;
            if (!parse_string(str, err)) return false;
            out = JsonValue::string(std::move(str));
            return true;
        }
        if (c == '{') {
            ++pos_;
            JsonValue obj = JsonValue::object();
            skip_ws();
            if (pos_ < s_.size() && s_[pos_] == '}') {
                ++pos_;
                out = std::move(obj);
                return true;
            }
            while (pos_ < s_.size()) {
                skip_ws();
                std::string key;
                if (!parse_string(key, err)) return false;
                skip_ws();
                if (pos_ >= s_.size() || s_[pos_] != ':') {
                    if (err) *err = "expected ':' in object";
                    return false;
                }
                ++pos_;
                JsonValue val;
                if (!parse_value(val, depth + 1, err)) return false;
                obj.obj_val[std::move(key)] = std::move(val);
                skip_ws();
                if (pos_ < s_.size() && s_[pos_] == ',') {
                    ++pos_;
                    continue;
                }
                if (pos_ < s_.size() && s_[pos_] == '}') {
                    ++pos_;
                    out = std::move(obj);
                    return true;
                }
                if (err) *err = "expected ',' or '}' in object";
                return false;
            }
            if (err) *err = "unterminated JSON object";
            return false;
        }
        if (c == '[') {
            ++pos_;
            JsonValue arr = JsonValue::array();
            skip_ws();
            if (pos_ < s_.size() && s_[pos_] == ']') {
                ++pos_;
                out = std::move(arr);
                return true;
            }
            while (pos_ < s_.size()) {
                JsonValue elem;
                if (!parse_value(elem, depth + 1, err)) return false;
                arr.arr_val.push_back(std::move(elem));
                skip_ws();
                if (pos_ < s_.size() && s_[pos_] == ',') {
                    ++pos_;
                    continue;
                }
                if (pos_ < s_.size() && s_[pos_] == ']') {
                    ++pos_;
                    out = std::move(arr);
                    return true;
                }
                if (err) *err = "expected ',' or ']' in array";
                return false;
            }
            if (err) *err = "unterminated JSON array";
            return false;
        }
        if (s_.substr(pos_, 4) == "true") {
            pos_ += 4;
            out = JsonValue::boolean(true);
            return true;
        }
        if (s_.substr(pos_, 5) == "false") {
            pos_ += 5;
            out = JsonValue::boolean(false);
            return true;
        }
        if (s_.substr(pos_, 4) == "null") {
            pos_ += 4;
            out = JsonValue::null();
            return true;
        }
        if (c == '-' || (c >= '0' && c <= '9')) {
            return parse_number(out, err);
        }
        if (err) *err = "unexpected token in JSON";
        return false;
    }

    std::string_view s_;
    size_t pos_ = 0;
    size_t value_count_ = 0;
};

inline bool json_parse(std::string_view input, JsonValue& out, std::string* err = nullptr) {
    JsonParser parser(input);
    return parser.parse(out, err);
}

} // namespace ark_partners_ext
