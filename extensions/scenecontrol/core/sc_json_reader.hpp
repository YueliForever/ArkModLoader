#pragma once

#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <string>
#include <string_view>
#include <unordered_map>
#include <variant>
#include <vector>

namespace ark_scenecontrol_ext {

inline constexpr int kMaxLegacyJsonDepth = 32;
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
            if (err) *err = "Trailing tokens in JSON";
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
                    if (err) *err = "Unsupported string escape in JSON";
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
            if (err) *err = "Invalid number in JSON";
            return false;
        }
        while (pos_ < s_.size() && std::isdigit(static_cast<unsigned char>(s_[pos_]))) ++pos_;
        if (pos_ < s_.size() && s_[pos_] == '.') {
            ++pos_;
            if (pos_ >= s_.size() || !std::isdigit(static_cast<unsigned char>(s_[pos_]))) {
                if (err) *err = "Invalid decimal in JSON";
                return false;
            }
            while (pos_ < s_.size() && std::isdigit(static_cast<unsigned char>(s_[pos_]))) ++pos_;
        }
        if (pos_ < s_.size() && (s_[pos_] == 'e' || s_[pos_] == 'E')) {
            ++pos_;
            if (pos_ < s_.size() && (s_[pos_] == '+' || s_[pos_] == '-')) ++pos_;
            if (pos_ >= s_.size() || !std::isdigit(static_cast<unsigned char>(s_[pos_]))) {
                if (err) *err = "Invalid exponent in JSON";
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
            if (err) *err = "Non-finite number in JSON";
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

} // namespace ark_scenecontrol_ext
