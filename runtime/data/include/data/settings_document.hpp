#pragma once

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <map>
#include <string>
#include <string_view>

#include "ark/core/json.hpp"

namespace ark::runtime::data {

// Both the live writer and the portable archive use the same device policy.
inline bool device_private_setting(std::string_view key) noexcept {
    for (std::string_view prefix : {"ark.diagnostics|", "ark.updater|"}) {
        if (key.size() >= prefix.size() &&
            std::equal(prefix.begin(), prefix.end(), key.begin(), [](char a, unsigned char b) {
                return a == std::tolower(b);
            })) return true;
    }
    return false;
}

struct LegacySettings {
    core::json::JsonVal payload;
    std::string portable_bytes;
    bool has_private = false;
    bool unknown = false;
};

// Retain original line endings and opaque records on legacy-to-legacy copies.
// When a versioned local policy needs to be merged, decode with the same
// key and last-value semantics as the live reader.
inline LegacySettings decode_legacy_settings(std::string_view bytes) {
    using namespace core::json;
    LegacySettings out{};
    std::map<std::string, std::map<std::string, JsonVal>> domains;
    while (!bytes.empty()) {
        const size_t end = bytes.find('\n');
        const auto raw = bytes.substr(0, end == bytes.npos ? bytes.size() : end + 1);
        bytes.remove_prefix(raw.size());
        auto line = raw;
        while (line.ends_with('\n') || line.ends_with('\r')) line.remove_suffix(1);
        const size_t eq = line.find('=');
        auto key = line.substr(0, eq);
        const size_t colon = key.find(':');
        const auto kind = key.substr(0, colon);
        if (colon != key.npos) key.remove_prefix(colon + 1);
        if (device_private_setting(key)) out.has_private = true;
        else out.portable_bytes.append(raw);
        if (line.empty()) continue;
        if (eq == line.npos || colon == line.npos || key.empty() ||
            (kind != "MI" && kind != "MF" && kind != "MS" && kind != "I" && kind != "F" && kind != "S")) {
            out.unknown = true;
            continue;
        }
        const std::string value(line.substr(eq + 1));
        std::string domain = kind.starts_with('M') ? "mod_" : "";
        domain += kind.back() == 'I' ? "options" : kind.back() == 'F' ? "floats" : "texts";
        if (kind.back() == 'S') {
            domains[domain][std::string(key)] = JsonVal{value};
        } else {
            const double number = kind.back() == 'I' ? static_cast<double>(std::atoi(value.c_str()))
                                                     : std::atof(value.c_str());
            if (std::isfinite(number)) domains[domain][std::string(key)] = JsonVal{number};
        }
    }
    JsonObject root;
    for (auto& [name, items] : domains) {
        root.emplace_back(name, JsonVal{JsonObject(items.begin(), items.end())});
    }
    out.payload = JsonVal{std::move(root)};
    return out;
}

} // namespace ark::runtime::data
