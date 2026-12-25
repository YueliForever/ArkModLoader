#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace ark_scenecontrol_ext {

struct YamlValue;
using YamlArray = std::vector<YamlValue>;
using YamlMap = std::vector<std::pair<std::string, YamlValue>>;

/**
 * Bounded, read-only, data-only YAML subset parser for ArcCreate `index.yml` and
 * project settings files (pure C++20, zero kernel/core dependencies).
 *
 * Security hardening:
 *  - Rejects anchors (`&`), aliases (`*`), tags (`!`), and merge keys (`<<`) to stop
 *    Billion Laughs / alias-expansion bombs.
 *  - Rejects tab indentation, multiple documents, duplicate mapping keys, and excessive
 *    input size, line count, node count, or nesting depth.
 */
struct YamlValue {
    std::variant<std::nullptr_t, bool, std::string, YamlArray, YamlMap> v{nullptr};

    [[nodiscard]] bool is_null() const noexcept { return std::holds_alternative<std::nullptr_t>(v); }
    [[nodiscard]] bool is_bool() const noexcept { return std::holds_alternative<bool>(v); }
    [[nodiscard]] bool is_str() const noexcept { return std::holds_alternative<std::string>(v); }
    [[nodiscard]] bool is_arr() const noexcept { return std::holds_alternative<YamlArray>(v); }
    [[nodiscard]] bool is_map() const noexcept { return std::holds_alternative<YamlMap>(v); }

    [[nodiscard]] std::string as_str(std::string_view fallback = {}) const {
        if (const auto* s = std::get_if<std::string>(&v)) return *s;
        if (const auto* b = std::get_if<bool>(&v)) return *b ? "true" : "false";
        return std::string(fallback);
    }

    [[nodiscard]] bool as_bool(bool fallback = false) const noexcept {
        if (const auto* b = std::get_if<bool>(&v)) return *b;
        return fallback;
    }

    [[nodiscard]] const YamlArray* as_arr() const noexcept { return std::get_if<YamlArray>(&v); }
    [[nodiscard]] const YamlMap* as_map() const noexcept { return std::get_if<YamlMap>(&v); }

    [[nodiscard]] const YamlValue* find(std::string_view key) const noexcept {
        const auto* m = std::get_if<YamlMap>(&v);
        if (!m) return nullptr;
        for (const auto& [k, val] : *m) {
            if (k == key) return &val;
        }
        return nullptr;
    }
};

struct SafeYamlLimits {
    size_t max_bytes = 4u * 1024u * 1024u;
    size_t max_lines = 65536u;
    size_t max_nodes = 65536u;
    size_t max_depth = 32u;
    size_t max_key_length = 256u;
    size_t max_numeric_length = 128u;
};

[[nodiscard]] std::optional<YamlValue> parse_safe_yaml(std::string_view source,
                                                       std::string* out_error = nullptr,
                                                       const SafeYamlLimits& limits = {});

} // namespace ark_scenecontrol_ext
