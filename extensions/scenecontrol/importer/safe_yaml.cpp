#include "safe_yaml.hpp"

#include <algorithm>
#include <cctype>
#include <unordered_set>

namespace ark_scenecontrol_ext {

namespace {

bool is_ws(char c) noexcept {
    return c == ' ' || c == '\t';
}

std::string_view trim_ws(std::string_view sv) noexcept {
    while (!sv.empty() && is_ws(sv.front())) sv.remove_prefix(1);
    while (!sv.empty() && is_ws(sv.back())) sv.remove_suffix(1);
    return sv;
}

bool is_sequence_line(std::string_view s) noexcept {
    return s == "-" || (s.size() >= 2 && s[0] == '-' && is_ws(s[1]));
}

bool is_block_scalar_indicator(std::string_view v) noexcept {
    return v == "|" || v == "|-" || v == "|+" || v == ">" || v == ">-" || v == ">+";
}

bool equals_ci(std::string_view a, std::string_view b) noexcept {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(a[i])) !=
            std::tolower(static_cast<unsigned char>(b[i]))) {
            return false;
        }
    }
    return true;
}

bool looks_numeric_scalar(std::string_view v) noexcept {
    if (v.empty()) return false;
    size_t i = 0;
    if (v[i] == '+' || v[i] == '-') ++i;
    bool has_digit = false;
    for (; i < v.size(); ++i) {
        const char c = v[i];
        if (c >= '0' && c <= '9') {
            has_digit = true;
        } else if (c == '.' || c == 'e' || c == 'E' || c == '+' || c == '-') {
            continue;
        } else {
            return false;
        }
    }
    return has_digit;
}

int hex_val(char c) noexcept {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

void append_utf8_cp(std::string& dst, uint32_t cp) {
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
    }
}

std::string_view strip_yaml_comment(std::string_view text) noexcept {
    char quote = 0;
    bool escape = false;
    for (size_t i = 0; i < text.size(); ++i) {
        const char c = text[i];
        if (quote != 0) {
            if (escape) {
                escape = false;
                continue;
            }
            if (c == '\\' && quote == '"') {
                escape = true;
                continue;
            }
            if (c == quote) {
                if (quote == '\'' && i + 1 < text.size() && text[i + 1] == '\'') {
                    ++i;
                    continue;
                }
                quote = 0;
            }
        } else if (c == '\'' || c == '"') {
            quote = c;
        } else if (c == '#' && (i == 0 || is_ws(text[i - 1]))) {
            return text.substr(0, i);
        }
    }
    return text;
}

ptrdiff_t find_key_colon(std::string_view text) noexcept {
    char quote = 0;
    bool escape = false;
    int depth = 0;
    for (size_t i = 0; i < text.size(); ++i) {
        const char c = text[i];
        if (quote != 0) {
            if (escape) {
                escape = false;
                continue;
            }
            if (c == '\\' && quote == '"') {
                escape = true;
                continue;
            }
            if (c == quote) {
                if (quote == '\'' && i + 1 < text.size() && text[i + 1] == '\'') {
                    ++i;
                    continue;
                }
                quote = 0;
            }
            continue;
        }
        if (c == '\'' || c == '"') {
            quote = c;
        } else if (c == '[' || c == '{') {
            ++depth;
        } else if (c == ']' || c == '}') {
            --depth;
        } else if (c == ':' && depth == 0 && (i + 1 == text.size() || is_ws(text[i + 1]))) {
            return static_cast<ptrdiff_t>(i);
        }
    }
    return -1;
}

struct YamlLine {
    size_t indent = 0;
    size_t line_no = 0;
    std::string text;
};

class SafeYamlParser {
public:
    explicit SafeYamlParser(const SafeYamlLimits& limits) : limits_(limits) {}

    std::optional<YamlValue> parse(std::string_view source, std::string* out_error) {
        if (source.size() > limits_.max_bytes) {
            set_error("YAML exceeds size limit");
            if (out_error) *out_error = error_;
            return std::nullopt;
        }
        if (source.size() >= 3 &&
            static_cast<unsigned char>(source[0]) == 0xEF &&
            static_cast<unsigned char>(source[1]) == 0xBB &&
            static_cast<unsigned char>(source[2]) == 0xBF) {
            source.remove_prefix(3);
        }

        size_t pos = 0;
        size_t raw_line_count = 0;
        bool doc_ended = false;
        while (pos <= source.size()) {
            size_t end = pos;
            while (end < source.size() && source[end] != '\n' && source[end] != '\r') ++end;
            std::string_view raw = source.substr(pos, end - pos);
            if (end < source.size()) {
                if (source[end] == '\r' && end + 1 < source.size() && source[end + 1] == '\n') {
                    pos = end + 2;
                } else {
                    pos = end + 1;
                }
            } else {
                pos = source.size() + 1;
            }

            ++raw_line_count;
            if (raw_line_count > limits_.max_lines) {
                set_error("YAML line count exceeds limit");
                if (out_error) *out_error = error_;
                return std::nullopt;
            }

            size_t indent = 0;
            while (indent < raw.size() && raw[indent] == ' ') ++indent;
            if (indent < raw.size() && raw[indent] == '\t') {
                set_error("YAML tab indentation is forbidden (line " + std::to_string(raw_line_count) + ")");
                if (out_error) *out_error = error_;
                return std::nullopt;
            }

            std::string_view stripped = trim_ws(strip_yaml_comment(raw.substr(indent)));
            if (stripped.empty()) continue;
            if (stripped == "---") {
                if (!lines_.empty() || doc_ended) {
                    set_error("Multiple YAML documents are not supported");
                    if (out_error) *out_error = error_;
                    return std::nullopt;
                }
                continue;
            }
            if (stripped == "...") {
                doc_ended = true;
                continue;
            }
            if (doc_ended) {
                set_error("Trailing content after YAML document end marker");
                if (out_error) *out_error = error_;
                return std::nullopt;
            }
            lines_.push_back(YamlLine{indent, raw_line_count, std::string(stripped)});
        }

        if (lines_.empty()) {
            set_error("YAML document is empty");
            if (out_error) *out_error = error_;
            return std::nullopt;
        }

        auto root = parse_block(lines_[0].indent, 0);
        if (root && at_ != lines_.size()) {
            fail("inconsistent indentation");
            root.reset();
        }
        if (!root && out_error) {
            *out_error = error_.empty() ? "Invalid YAML document" : error_;
        }
        return root;
    }

private:
    SafeYamlLimits limits_;
    std::vector<YamlLine> lines_;
    size_t at_ = 0;
    size_t nodes_ = 0;
    std::string error_;

    void set_error(std::string msg) {
        if (error_.empty()) error_ = std::move(msg);
    }

    std::nullopt_t fail(std::string_view msg) {
        if (error_.empty()) {
            if (at_ < lines_.size()) {
                error_ = "SafeYAML " + std::string(msg) + " (line " + std::to_string(lines_[at_].line_no) + ")";
            } else {
                error_ = "SafeYAML " + std::string(msg);
            }
        }
        return std::nullopt;
    }

    bool consume_node(size_t depth) {
        if (depth > limits_.max_depth || ++nodes_ > limits_.max_nodes) {
            fail("nesting depth or node count limit exceeded");
            return false;
        }
        return true;
    }

    std::optional<YamlValue> parse_block(size_t indent, size_t depth) {
        if (!consume_node(depth)) return std::nullopt;
        if (at_ >= lines_.size()) return YamlValue{nullptr};
        return is_sequence_line(lines_[at_].text) ? parse_list(indent, depth)
                                                  : parse_map(indent, depth);
    }

    std::optional<YamlValue> parse_list(size_t indent, size_t depth) {
        YamlArray arr;
        while (at_ < lines_.size()) {
            const YamlLine& line = lines_[at_];
            if (line.indent != indent || !is_sequence_line(line.text)) break;
            const std::string rest =
                (line.text.size() == 1) ? std::string() : std::string(trim_ws(std::string_view(line.text).substr(2)));
            ++at_;

            std::optional<YamlValue> item;
            if (rest.empty()) {
                if (at_ < lines_.size() && lines_[at_].indent > indent) {
                    item = parse_block(lines_[at_].indent, depth + 1);
                } else {
                    item = YamlValue{nullptr};
                }
            } else if (find_key_colon(rest) >= 0) {
                YamlMap obj;
                std::unordered_set<std::string> seen;
                const size_t obj_indent = indent + 2;
                if (!parse_pair(obj, seen, rest, obj_indent, depth + 1)) return std::nullopt;
                while (at_ < lines_.size() && lines_[at_].indent > indent) {
                    const YamlLine& next = lines_[at_];
                    if (next.indent != obj_indent || is_sequence_line(next.text)) {
                        return fail("invalid sequence object indentation");
                    }
                    ++at_;
                    if (!parse_pair(obj, seen, next.text, next.indent, depth + 1)) return std::nullopt;
                }
                item = YamlValue{std::move(obj)};
            } else {
                item = parse_scalar(rest, depth + 1);
            }
            if (!item) return std::nullopt;
            arr.push_back(std::move(*item));
        }
        return YamlValue{std::move(arr)};
    }

    std::optional<YamlValue> parse_map(size_t indent, size_t depth) {
        YamlMap obj;
        std::unordered_set<std::string> seen;
        while (at_ < lines_.size()) {
            const YamlLine& line = lines_[at_];
            if (line.indent != indent || is_sequence_line(line.text)) break;
            ++at_;
            if (!parse_pair(obj, seen, line.text, indent, depth + 1)) return std::nullopt;
        }
        return YamlValue{std::move(obj)};
    }

    bool parse_pair(YamlMap& obj,
                    std::unordered_set<std::string>& seen,
                    std::string_view text,
                    size_t indent,
                    size_t depth) {
        if (!consume_node(depth)) return false;
        const ptrdiff_t colon = find_key_colon(text);
        if (colon < 1) {
            fail("missing key/value separator ':'");
            return false;
        }
        const auto key = parse_key(trim_ws(text.substr(0, static_cast<size_t>(colon))));
        if (!key) return false;
        if (!seen.insert(*key).second) {
            fail("duplicate mapping key '" + *key + "'");
            return false;
        }

        const std::string_view val = trim_ws(text.substr(static_cast<size_t>(colon) + 1));
        std::optional<YamlValue> parsed;
        if (is_block_scalar_indicator(val)) {
            const char sep = (val[0] == '|') ? '\n' : ' ';
            std::string joined;
            bool first = true;
            while (at_ < lines_.size() && lines_[at_].indent > indent) {
                if (!consume_node(depth + 1)) return false;
                if (!first) joined.push_back(sep);
                first = false;
                joined += lines_[at_].text;
                ++at_;
            }
            parsed = YamlValue{std::move(joined)};
        } else if (val.empty()) {
            if (at_ < lines_.size() &&
                (lines_[at_].indent > indent ||
                 (lines_[at_].indent == indent && is_sequence_line(lines_[at_].text)))) {
                parsed = parse_block(lines_[at_].indent, depth + 1);
            } else {
                parsed = YamlValue{nullptr};
            }
        } else {
            parsed = parse_scalar(val, depth + 1);
        }
        if (!parsed) return false;
        obj.emplace_back(*key, std::move(*parsed));
        return true;
    }

    std::optional<std::string> parse_key(std::string_view text) {
        std::string key;
        if (!text.empty() && (text.front() == '"' || text.front() == '\'')) {
            auto q = parse_quoted(text);
            if (!q) return std::nullopt;
            key = std::move(*q);
        } else {
            if (!text.empty() && (text.front() == '&' || text.front() == '*' || text.front() == '!')) {
                fail("tags, anchors, and aliases are forbidden");
                return std::nullopt;
            }
            key.assign(text);
        }
        if (key.empty() || key.size() > limits_.max_key_length || key == "<<" ||
            key.find('[') != std::string::npos || key.find('{') != std::string::npos) {
            fail("invalid mapping key");
            return std::nullopt;
        }
        return key;
    }

    std::optional<YamlValue> parse_scalar(std::string_view value, size_t depth) {
        if (!consume_node(depth)) return std::nullopt;
        if (value.empty() || value == "~" || equals_ci(value, "null")) {
            return YamlValue{nullptr};
        }
        const char first = value.front();
        if (first == '&' || first == '*' || first == '!' || value.starts_with("<<:")) {
            return fail("tags, anchors, aliases, and merge keys are forbidden");
        }
        if (first == '[' || first == '{') {
            size_t p = 0;
            auto out = parse_flow(value, p, depth);
            if (!out) return std::nullopt;
            while (p < value.size() && is_ws(value[p])) ++p;
            if (p != value.size()) return fail("trailing characters after flow collection");
            return out;
        }
        if (first == '\'' || first == '"') {
            auto q = parse_quoted(value);
            if (!q) return std::nullopt;
            return YamlValue{std::move(*q)};
        }
        if (value == "true") return YamlValue{true};
        if (value == "false") return YamlValue{false};
        if (value.size() > limits_.max_numeric_length && looks_numeric_scalar(value)) {
            return fail("numeric scalar exceeds length limit");
        }
        return YamlValue{std::string(value)};
    }

    std::optional<std::string> parse_quoted(std::string_view text) {
        if (text.size() < 2 || text.front() != text.back()) {
            fail("unterminated quoted string");
            return std::nullopt;
        }
        const char quote = text.front();
        if (quote == '\'') {
            std::string out;
            out.reserve(text.size() - 2);
            for (size_t i = 1; i + 1 < text.size(); ++i) {
                if (text[i] == '\'') {
                    if (i + 2 < text.size() && text[i + 1] == '\'') {
                        out.push_back('\'');
                        ++i;
                    } else {
                        fail("invalid single-quoted string escape");
                        return std::nullopt;
                    }
                } else {
                    out.push_back(text[i]);
                }
            }
            return out;
        }

        const size_t end = text.size() - 1;
        std::string out;
        out.reserve(end - 1);
        for (size_t i = 1; i < end; ++i) {
            const char c = text[i];
            if (c == '"') {
                fail("unescaped quote inside double-quoted string");
                return std::nullopt;
            }
            if (c != '\\') {
                out.push_back(c);
                continue;
            }
            if (++i >= end) {
                fail("truncated escape sequence");
                return std::nullopt;
            }
            const char esc = text[i];
            switch (esc) {
                case '"': case '\'': case '/': case '\\': out.push_back(esc); break;
                case 'b': out.push_back('\b'); break;
                case 'f': out.push_back('\f'); break;
                case 'n': out.push_back('\n'); break;
                case 'r': out.push_back('\r'); break;
                case 't': out.push_back('\t'); break;
                case 'v': out.push_back('\v'); break;
                case 'u':
                case 'U': {
                    const size_t digits = (esc == 'u') ? 4u : 8u;
                    if (i + digits >= end) {
                        fail("truncated unicode escape");
                        return std::nullopt;
                    }
                    uint32_t cp = 0;
                    for (size_t d = 0; d < digits; ++d) {
                        const int h = hex_val(text[++i]);
                        if (h < 0) {
                            fail("invalid hex digit in unicode escape");
                            return std::nullopt;
                        }
                        cp = (cp << 4) | static_cast<uint32_t>(h);
                    }
                    if (esc == 'u' && cp >= 0xD800u && cp <= 0xDBFFu) {
                        if (i + 6 >= end || text[i + 1] != '\\' || text[i + 2] != 'u') {
                            fail("unpaired UTF-16 high surrogate");
                            return std::nullopt;
                        }
                        i += 2;
                        uint32_t low = 0;
                        for (size_t d = 0; d < 4u; ++d) {
                            const int h = hex_val(text[++i]);
                            if (h < 0) {
                                fail("invalid UTF-16 low surrogate hex digit");
                                return std::nullopt;
                            }
                            low = (low << 4) | static_cast<uint32_t>(h);
                        }
                        if (low < 0xDC00u || low > 0xDFFFu) {
                            fail("invalid UTF-16 low surrogate");
                            return std::nullopt;
                        }
                        cp = 0x10000u + (((cp - 0xD800u) << 10) | (low - 0xDC00u));
                    } else if (cp > 0x10FFFFu || (cp >= 0xD800u && cp <= 0xDFFFu)) {
                        fail("invalid unicode codepoint");
                        return std::nullopt;
                    }
                    append_utf8_cp(out, cp);
                    break;
                }
                default:
                    fail("unsupported string escape sequence");
                    return std::nullopt;
            }
        }
        return out;
    }

    static void skip_flow_ws(std::string_view t, size_t& p) noexcept {
        while (p < t.size() && is_ws(t[p])) ++p;
    }

    std::optional<YamlValue> parse_flow(std::string_view t, size_t& p, size_t depth) {
        if (!consume_node(depth)) return std::nullopt;
        skip_flow_ws(t, p);
        if (p >= t.size()) return fail("missing flow value");

        const char c = t[p];
        if (c == '[') {
            ++p;
            YamlArray arr;
            skip_flow_ws(t, p);
            while (p < t.size() && t[p] != ']') {
                auto item = parse_flow(t, p, depth + 1);
                if (!item) return std::nullopt;
                arr.push_back(std::move(*item));
                skip_flow_ws(t, p);
                if (p < t.size() && t[p] == ',') {
                    ++p;
                    skip_flow_ws(t, p);
                } else {
                    break;
                }
            }
            if (p >= t.size() || t[p++] != ']') return fail("unterminated flow sequence");
            return YamlValue{std::move(arr)};
        }

        if (c == '{') {
            ++p;
            YamlMap obj;
            std::unordered_set<std::string> seen;
            skip_flow_ws(t, p);
            while (p < t.size() && t[p] != '}') {
                const size_t start = p;
                char quote = 0;
                bool escape = false;
                while (p < t.size()) {
                    const char z = t[p];
                    if (quote != 0) {
                        if (escape) { escape = false; }
                        else if (z == '\\' && quote == '"') { escape = true; }
                        else if (z == quote) { quote = 0; }
                    } else if (z == '\'' || z == '"') {
                        quote = z;
                    } else if (z == ':') {
                        break;
                    }
                    ++p;
                }
                if (p >= t.size()) return fail("missing ':' in flow mapping");
                auto key = parse_key(trim_ws(t.substr(start, p - start)));
                if (!key) return std::nullopt;
                ++p;
                if (!seen.insert(*key).second) return fail("duplicate key in flow mapping");
                auto val = parse_flow(t, p, depth + 1);
                if (!val) return std::nullopt;
                obj.emplace_back(std::move(*key), std::move(*val));
                skip_flow_ws(t, p);
                if (p < t.size() && t[p] == ',') {
                    ++p;
                    skip_flow_ws(t, p);
                } else {
                    break;
                }
            }
            if (p >= t.size() || t[p++] != '}') return fail("unterminated flow mapping");
            return YamlValue{std::move(obj)};
        }

        const size_t start = p;
        if (c == '\'' || c == '"') {
            const char quote = c;
            ++p;
            bool closed = false;
            while (p < t.size()) {
                const char z = t[p++];
                if (z == '\\' && quote == '"' && p < t.size()) {
                    ++p;
                    continue;
                }
                if (z == quote) {
                    if (quote == '\'' && p < t.size() && t[p] == '\'') {
                        ++p;
                        continue;
                    }
                    closed = true;
                    break;
                }
            }
            if (!closed) return fail("unterminated flow quoted string");
        } else {
            while (p < t.size() && t[p] != ',' && t[p] != ']' && t[p] != '}') ++p;
        }
        if (p == start) return fail("empty flow scalar");
        return parse_scalar(trim_ws(t.substr(start, p - start)), depth + 1);
    }
};

} // namespace

std::optional<YamlValue> parse_safe_yaml(std::string_view source,
                                         std::string* out_error,
                                         const SafeYamlLimits& limits) {
    SafeYamlParser parser(limits);
    return parser.parse(source, out_error);
}

} // namespace ark_scenecontrol_ext
