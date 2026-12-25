#include "ark/core/binding_profile.hpp"

#include <algorithm>
#include <atomic>
#include <charconv>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <limits>
#include <mutex>
#include <unordered_set>

#include "ark/core/fs_utf8.hpp"
#include "ark/core/json.hpp"
#include "ark/core/signature_resolver.hpp"

namespace ark::core {

namespace {

constexpr uint64_t kMaxExactJsonInteger = 9007199254740991;

int hex_nibble(char c) noexcept {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

bool parse_hex_or_dec_u64(const json::JsonVal& v, uint64_t& out) {
    if (v.has_exact_i64 && v.is_num()) {
        if (v.exact_i64 < 0) return false;
        out = static_cast<uint64_t>(v.exact_i64);
        return true;
    }
    if (const auto* d = std::get_if<double>(&v.v)) {
        if (!std::isfinite(*d) || *d < 0.0 || *d > kMaxExactJsonInteger || std::trunc(*d) != *d) {
            return false;
        }
        out = static_cast<uint64_t>(*d);
        return true;
    }
    if (const auto* s = std::get_if<std::string>(&v.v)) {
        std::string_view digits = *s;
        const bool hex = digits.starts_with("0x") || digits.starts_with("0X");
        if (hex) digits.remove_prefix(2);
        if (digits.empty()) return false;
        const auto end = digits.data() + digits.size();
        const auto result = std::from_chars(digits.data(), end, out, hex ? 16 : 10);
        return result.ec == std::errc{} && result.ptr == end;
    }
    return false;
}

bool parse_bytes_16(std::string_view text, std::array<uint8_t, 16>& out) {
    size_t count = 0;
    size_t i = 0;
    while (i < text.size()) {
        while (i < text.size() && (std::isspace(static_cast<unsigned char>(text[i])) || text[i] == ',')) {
            ++i;
        }
        if (i >= text.size()) break;
        if (i + 1 >= text.size()) return false;
        const int hi = hex_nibble(text[i]);
        const int lo = hex_nibble(text[i + 1]);
        if (hi < 0 || lo < 0) return false;
        if (count >= out.size()) return false;
        out[count++] = static_cast<uint8_t>((hi << 4) | lo);
        i += 2;
    }
    return count == out.size();
}

std::string format_bytes_16(const std::array<uint8_t, 16>& bs) {
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out;
    out.reserve(16 * 3 - 1);
    for (size_t i = 0; i < bs.size(); ++i) {
        if (i > 0) out.push_back(' ');
        out.push_back(kHex[(bs[i] >> 4) & 0xFu]);
        out.push_back(kHex[bs[i] & 0xFu]);
    }
    return out;
}

constexpr char ascii_lower(char c) noexcept {
    return c >= 'A' && c <= 'Z' ? static_cast<char>(c + ('a' - 'A')) : c;
}

bool equal_ascii_case_insensitive(std::string_view a, std::string_view b) noexcept {
    return std::equal(a.begin(), a.end(), b.begin(), b.end(), [](char x, char y) {
        return ascii_lower(x) == ascii_lower(y);
    });
}

bool is_build_id(std::string_view value) noexcept {
    return !value.empty() && value.size() % 2 == 0 &&
           std::all_of(value.begin(), value.end(), [](char c) { return hex_nibble(c) >= 0; });
}

bool unique_keys(const json::JsonObject& object) {
    std::unordered_set<std::string_view> keys;
    for (const auto& [key, value] : object) {
        if (!keys.insert(key).second) return false;
        if (const auto* child = std::get_if<json::JsonObject>(&value.v); child && !unique_keys(*child)) {
            return false;
        }
    }
    return true;
}

std::optional<std::string> read_file_text(const std::filesystem::path& path) {
    constexpr std::streamoff kMaxSize = 4 * 1024 * 1024;
    std::ifstream stream(path, std::ios::binary | std::ios::ate);
    if (!stream) return std::nullopt;
    const std::streamoff size = stream.tellg();
    if (size <= 0 || size > kMaxSize) return std::nullopt;
    std::string data(static_cast<size_t>(size), '\0');
    stream.seekg(0);
    if (!stream.read(data.data(), size) || stream.peek() != std::char_traits<char>::eof()) {
        return std::nullopt;
    }
    return data;
}

bool write_profile_draft(const std::filesystem::path& path, const BindingProfile& draft) {
    namespace fs = std::filesystem;
    static std::mutex mutex;
    const std::lock_guard lock(mutex);
    std::error_code ec;
    fs::create_directories(path.parent_path(), ec);
    if (ec) return false;
    if (fs::is_regular_file(path, ec)) return true;
    if (ec && ec != std::errc::no_such_file_or_directory) return false;

    auto temp = path;
    temp += ".tmp";
    // Remove an interrupted write before creating the new staging file.
    fs::remove(temp, ec);
    if (ec) return false;
    std::ofstream stream(temp, std::ios::binary | std::ios::trunc);
    stream << draft.to_json(true) << '\n';
    stream.close();
    if (stream) {
        fs::rename(temp, path, ec);
        if (!ec) return true;
    }
    fs::remove(temp, ec);
    return false;
}

std::optional<BindingRelocationHint> read_relocation_hint(const json::JsonVal& value) {
    const auto* pattern = value.find("pattern");
    if (!pattern || !pattern->is_str()) return std::nullopt;
    BindingRelocationHint hint;
    hint.pattern = std::get<std::string>(pattern->v);
    if (hint.pattern.empty() || hint.pattern.size() > 384) return std::nullopt;
    if (const auto* rtti = value.find("rtti")) {
        const auto* name = rtti->find("name");
        const auto* slot = rtti->find("slot");
        uint64_t parsed_slot = 0;
        if (!name || !name->is_str() || !slot || !parse_hex_or_dec_u64(*slot, parsed_slot) || parsed_slot > 4095) {
            return std::nullopt;
        }
        hint.rtti_name = std::get<std::string>(name->v);
        if (hint.rtti_name.empty() || hint.rtti_name.size() > 200) return std::nullopt;
        hint.rtti_slot = static_cast<size_t>(parsed_slot);
    }
    if (const auto* anchor = value.find("rodata_anchor")) {
        if (!anchor->is_str()) return std::nullopt;
        hint.rodata_anchor = std::get<std::string>(anchor->v);
        if (hint.rodata_anchor.empty() || hint.rodata_anchor.size() > 256 ||
            hint.rodata_anchor.find('\0') != std::string::npos) return std::nullopt;
    }
    return hint;
}

bool is_valid_https_origin(std::string_view origin) noexcept {
    if (!origin.starts_with("https://") || origin.size() <= 8u || origin.size() > 256u) return false;
    const std::string_view authority = origin.substr(8u);
    const size_t colon = authority.find(':');
    const std::string_view host = (colon == std::string_view::npos) ? authority : authority.substr(0, colon);
    if (host.empty() || host.front() == '.' || host.back() == '.' || host.find("..") != std::string_view::npos) {
        return false;
    }
    for (unsigned char ch : host) {
        const bool ok = (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
                        (ch >= '0' && ch <= '9') || ch == '.' || ch == '-';
        if (!ok) return false;
    }
    if (colon != std::string_view::npos) {
        const std::string_view port = authority.substr(colon + 1u);
        if (port.empty() || port.size() > 5u) return false;
        unsigned port_num = 0;
        const auto res = std::from_chars(port.data(), port.data() + port.size(), port_num);
        if (res.ec != std::errc{} || res.ptr != port.data() + port.size() || port_num == 0 || port_num > 65535u) {
            return false;
        }
    }
    return true;
}

bool is_valid_api_path_prefix(std::string_view prefix) noexcept {
    if (prefix.size() < 2u || prefix.size() > 128u || prefix.front() != '/' || prefix.back() == '/') return false;
    size_t pos = 1u;
    while (pos < prefix.size()) {
        const size_t next = prefix.find('/', pos);
        const std::string_view seg = (next == std::string_view::npos)
                                         ? prefix.substr(pos)
                                         : prefix.substr(pos, next - pos);
        if (seg.empty()) return false;
        for (unsigned char ch : seg) {
            const bool ok = (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
                            (ch >= '0' && ch <= '9') || ch == '_' || ch == '-';
            if (!ok) return false;
        }
        if (next == std::string_view::npos) break;
        pos = next + 1u;
    }
    return true;
}

bool is_valid_edition_tag(std::string_view tag) noexcept {
    if (tag.empty() || tag.size() > 64u) return false;
    const unsigned char first = static_cast<unsigned char>(tag.front());
    if (!((first >= 'a' && first <= 'z') || (first >= '0' && first <= '9'))) return false;
    for (unsigned char ch : tag) {
        const bool ok = (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') ||
                        ch == '.' || ch == '_' || ch == '-';
        if (!ok) return false;
    }
    return true;
}

bool read_network_environment(const json::JsonVal& value,
                              BindingNetworkEnvironment& out,
                              std::string* out_error) {
    if (!value.is_obj()) {
        if (out_error) *out_error = "Field 'network_environment' must be an object";
        return false;
    }
    for (const auto& [k, v] : std::get<json::JsonObject>(value.v)) {
        if (k == "official_api_origin") {
            if (!v.is_str() || !is_valid_https_origin(std::get<std::string>(v.v))) {
                if (out_error) *out_error = "Invalid network_environment.official_api_origin";
                return false;
            }
            out.official_api_origin = std::get<std::string>(v.v);
        } else if (k == "official_auth_origin") {
            if (!v.is_str() || !is_valid_https_origin(std::get<std::string>(v.v))) {
                if (out_error) *out_error = "Invalid network_environment.official_auth_origin";
                return false;
            }
            out.official_auth_origin = std::get<std::string>(v.v);
        } else if (k == "official_api_path_prefix") {
            if (!v.is_str() || !is_valid_api_path_prefix(std::get<std::string>(v.v))) {
                if (out_error) *out_error = "Invalid network_environment.official_api_path_prefix";
                return false;
            }
            out.official_api_path_prefix = std::get<std::string>(v.v);
        } else if (k == "edition_tags") {
            if (!v.is_arr()) {
                if (out_error) *out_error = "Field 'network_environment.edition_tags' must be an array";
                return false;
            }
            const auto& arr = std::get<json::JsonArray>(v.v);
            if (arr.size() > 32u) {
                if (out_error) *out_error = "Too many entries in network_environment.edition_tags";
                return false;
            }
            out.edition_tags.clear();
            out.edition_tags.reserve(arr.size());
            for (const auto& item : arr) {
                if (!item.is_str() || !is_valid_edition_tag(std::get<std::string>(item.v))) {
                    if (out_error) *out_error = "Invalid tag in network_environment.edition_tags";
                    return false;
                }
                out.edition_tags.push_back(std::get<std::string>(item.v));
            }
        } else {
            if (out_error) *out_error = "Unexpected field in network_environment: '" + k + "'";
            return false;
        }
    }
    return true;
}

} // namespace

bool BindingNetworkEnvironment::has_edition_tag(std::string_view tag) const noexcept {
    return std::any_of(edition_tags.begin(), edition_tags.end(),
                       [tag](const std::string& entry) { return entry == tag; });
}

bool BindingProfile::matches_target(std::string_view target_platform,
                                    std::string_view target_arch,
                                    std::string_view target_build_id) const noexcept {
    return !platform.empty() && !arch.empty() && is_build_id(build_id) &&
           equal_ascii_case_insensitive(platform, target_platform) &&
           equal_ascii_case_insensitive(arch, target_arch) &&
           equal_ascii_case_insensitive(build_id, target_build_id);
}

const BindingSymbolEntry* BindingProfile::find_symbol(std::string_view name) const {
    auto it = symbols.find(std::string(name));
    return (it != symbols.end()) ? &it->second : nullptr;
}

const BindingCodePatchEntry* BindingProfile::find_code_patch(std::string_view key) const {
    auto it = code_patches.find(std::string(key));
    return (it != code_patches.end()) ? &it->second : nullptr;
}

size_t BindingProfile::vtable_slot(std::string_view key, size_t fallback) const {
    auto it = vtable_slots.find(std::string(key));
    return (it != vtable_slots.end()) ? it->second : fallback;
}

size_t BindingProfile::struct_offset(std::string_view key, size_t fallback) const {
    auto it = struct_offsets.find(std::string(key));
    return (it != struct_offsets.end()) ? it->second : fallback;
}

uintptr_t BindingProfile::data_rva(std::string_view key, uintptr_t fallback) const {
    auto it = data_rvas.find(std::string(key));
    return (it != data_rvas.end()) ? it->second : fallback;
}

std::string_view BindingProfile::rtti_name(std::string_view logical_key,
                                           std::string_view fallback) const {
    auto it = rtti_aliases.find(std::string(logical_key));
    return (it != rtti_aliases.end() && !it->second.empty()) ? std::string_view(it->second) : fallback;
}

std::string_view BindingProfile::platform_symbol(std::string_view logical_key,
                                                 std::string_view fallback) const {
    auto it = platform_symbols.find(std::string(logical_key));
    return (it != platform_symbols.end() && !it->second.empty()) ? std::string_view(it->second) : fallback;
}

std::optional<BindingProfile> BindingProfile::parse_json(std::string_view json_text,
                                                         std::string* out_error) {
    if (out_error) out_error->clear();
    auto reject = [&](std::string message) -> std::optional<BindingProfile> {
        if (out_error) *out_error = std::move(message);
        return std::nullopt;
    };
    json::JsonVal root;
    std::string err;
    json::MiniJsonParser parser(json_text);
    if (!parser.parse(root, &err) || !root.is_obj()) {
        return reject(err.empty() ? "Binding profile root must be a JSON object" : err);
    }

    if (!unique_keys(std::get<json::JsonObject>(root.v))) {
        return reject("Duplicate binding profile key");
    }
    if (root.find("review_required")) {
        return reject("Binding profile draft requires review");
    }
    BindingProfile p;
    const auto* schema = root.find("schema_version");
    if (!schema || !schema->is_num() || (std::get<double>(schema->v) != 2 && std::get<double>(schema->v) != 3)) {
        return reject("Unsupported binding profile schema_version (expected 2 or 3)");
    }
    p.schema_version = static_cast<uint32_t>(std::get<double>(schema->v));

    auto read_str = [&](const char* key, std::string& dst) {
        const auto* value = root.find(key);
        if (!value) return true;
        if (!value->is_str()) return false;
        dst = std::get<std::string>(value->v);
        return true;
    };
    if (!read_str("platform", p.platform) || p.platform.empty() ||
        !read_str("arch", p.arch) || p.arch.empty() ||
        !read_str("build_id", p.build_id) || !is_build_id(p.build_id) ||
        !read_str("profile_id", p.profile_id) || !read_str("game_version", p.game_version)) {
        return reject("Invalid binding profile target or metadata");
    }
    if (p.profile_id.empty()) {
        p.profile_id = p.platform + "-" + p.build_id.substr(0, 8);
    }
    if (const auto* net_env = root.find("network_environment")) {
        BindingNetworkEnvironment parsed_env;
        if (!read_network_environment(*net_env, parsed_env, out_error)) {
            return std::nullopt;
        }
        if (!parsed_env.empty()) {
            p.network_environment = std::move(parsed_env);
        }
    }

    const auto* symbols = root.find("symbols");
    if (!symbols || !symbols->is_obj()) return reject("Field 'symbols' must be an object");
    for (const auto& [name, entry] : std::get<json::JsonObject>(symbols->v)) {
        if (name.empty() || !entry.is_obj()) return reject("Invalid binding symbol '" + name + "'");
        BindingSymbolEntry symbol;
        if (const auto* disabled = entry.find("disabled")) {
            if (!disabled->is_bool()) return reject("Invalid disabled flag for symbol '" + name + "'");
            symbol.disabled = std::get<bool>(disabled->v);
        }
        const auto* rva = entry.find("rva");
        uint64_t parsed_rva = 0;
        if ((!rva && !symbol.disabled) ||
            (rva && (!parse_hex_or_dec_u64(*rva, parsed_rva) ||
                     parsed_rva > std::numeric_limits<uintptr_t>::max()))) {
            return reject("Invalid RVA for symbol '" + name + "'");
        }
        symbol.rva = static_cast<uintptr_t>(parsed_rva);
        const auto* bytes = entry.find("bytes");
        if ((!bytes && !symbol.disabled) ||
            (bytes && (!bytes->is_str() || !parse_bytes_16(std::get<std::string>(bytes->v), symbol.expected_bytes)))) {
            return reject("Invalid 16-byte hex sequence for symbol '" + name + "'");
        }
        if (const auto* relocation = entry.find("relocation")) {
            symbol.relocation = read_relocation_hint(*relocation);
            if (!symbol.relocation) return reject("Invalid relocation hint for symbol '" + name + "'");
        }
        p.symbols.emplace(name, symbol);
    }

    auto read_size_map = [&](const char* key, std::unordered_map<std::string, size_t>& dst) -> bool {
        const auto* obj = root.find(key);
        if (!obj) return true;
        if (!obj->is_obj()) {
            if (out_error) *out_error = std::string("Field '") + key + "' must be an object";
            return false;
        }
        for (const auto& [k, v] : std::get<json::JsonObject>(obj->v)) {
            uint64_t parsed = 0;
            if (!parse_hex_or_dec_u64(v, parsed) || parsed > std::numeric_limits<size_t>::max()) {
                if (out_error) *out_error = std::string("Invalid numeric value for ") + key + "." + k;
                return false;
            }
            dst[k] = static_cast<size_t>(parsed);
        }
        return true;
    };

    auto read_str_map = [&](const char* key, std::unordered_map<std::string, std::string>& dst) -> bool {
        const auto* obj = root.find(key);
        if (!obj) return true;
        if (!obj->is_obj()) {
            if (out_error) *out_error = std::string("Field '") + key + "' must be an object";
            return false;
        }
        for (const auto& [k, v] : std::get<json::JsonObject>(obj->v)) {
            if (!v.is_str()) {
                if (out_error) *out_error = std::string("Invalid string value for ") + key + "." + k;
                return false;
            }
            dst[k] = std::get<std::string>(v.v);
        }
        return true;
    };

    auto read_uptr_map = [&](const char* key, std::unordered_map<std::string, uintptr_t>& dst) -> bool {
        const auto* obj = root.find(key);
        if (!obj) return true;
        if (!obj->is_obj()) {
            if (out_error) *out_error = std::string("Field '") + key + "' must be an object";
            return false;
        }
        for (const auto& [k, v] : std::get<json::JsonObject>(obj->v)) {
            uint64_t parsed = 0;
            if (!parse_hex_or_dec_u64(v, parsed) || parsed > std::numeric_limits<uintptr_t>::max()) {
                if (out_error) *out_error = std::string("Invalid numeric value for ") + key + "." + k;
                return false;
            }
            dst[k] = static_cast<uintptr_t>(parsed);
        }
        return true;
    };

    if (!read_size_map("vtable_slots", p.vtable_slots)) return std::nullopt;
    if (!read_size_map("struct_offsets", p.struct_offsets)) return std::nullopt;
    if (!read_uptr_map("data_rvas", p.data_rvas)) return std::nullopt;
    if (!read_str_map("rtti_aliases", p.rtti_aliases)) return std::nullopt;
    if (!read_str_map("platform_symbols", p.platform_symbols)) return std::nullopt;
    if (p.schema_version == 3) {
        for (const auto* name : {"class_vtable_lengths", "field_type_signatures", "aot_bridge_requirements"}) {
            if (!root.find(name)) return reject(std::string("Missing Schema v3 field '") + name + "'");
        }
        if (!read_size_map("class_vtable_lengths", p.class_vtable_lengths) ||
            !read_str_map("field_type_signatures", p.field_type_signatures) ||
            !read_str_map("aot_bridge_requirements", p.aot_bridge_requirements)) return std::nullopt;
        for (const auto& [key, count] : p.class_vtable_lengths) {
            if (key.empty() || count == 0) return reject("Invalid class vtable length: " + key);
        }
        for (const auto& [key, type] : p.field_type_signatures) {
            if (key.empty() || type.empty()) return reject("Invalid field type signature: " + key);
        }
        for (const auto& [key, kind] : p.aot_bridge_requirements) {
            if (key.empty() || (kind != "inline" && kind != "gate" && kind != "movz_w" && kind != "ldr64")) {
                return reject("Invalid AOT bridge requirement: " + key);
            }
        }
    }

    if (const auto* patches = root.find("code_patches")) {
        if (!patches->is_obj()) return reject("Field 'code_patches' must be an object");
        for (const auto& [name, entry] : std::get<json::JsonObject>(patches->v)) {
            if (name.empty() || !entry.is_obj()) {
                return reject("Invalid code_patches entry '" + name + "'");
            }
            BindingCodePatchEntry patch;
            if (const auto* disabled = entry.find("disabled")) {
                if (!disabled->is_bool()) {
                    return reject("Invalid disabled flag for code_patch '" + name + "'");
                }
                patch.disabled = std::get<bool>(disabled->v);
            }
            if (const auto* safe_mode_required = entry.find("safe_mode_required")) {
                if (!safe_mode_required->is_bool()) {
                    return reject("Invalid safe_mode_required flag for code_patch '" + name + "'");
                }
                patch.safe_mode_required = std::get<bool>(safe_mode_required->v);
            }
            if (const auto* sites_val = entry.find("sites")) {
                if (!sites_val->is_arr()) {
                    return reject("Field 'sites' must be an array for code_patch '" + name + "'");
                }
                const auto& arr = std::get<json::JsonArray>(sites_val->v);
                patch.sites.reserve(arr.size());
                for (const auto& item : arr) {
                    if (!item.is_obj()) {
                        return reject("Invalid site object in code_patch '" + name + "'");
                    }
                    BindingCodePatchSite site;
                    const auto* sym = item.find("symbol");
                    if (!sym || !sym->is_str() || std::get<std::string>(sym->v).empty()) {
                        return reject("Missing symbol name in code_patch '" + name + "'");
                    }
                    site.symbol = std::get<std::string>(sym->v);
                    if (const auto* off_val = item.find("word_offset")) {
                        uint64_t parsed_off = 0;
                        if (!parse_hex_or_dec_u64(*off_val, parsed_off) ||
                            parsed_off > 4096u || (parsed_off % 4u) != 0u) {
                            return reject("Invalid 4-byte-aligned word_offset in code_patch '" + name + "'");
                        }
                        site.word_offset = static_cast<size_t>(parsed_off);
                    }
                    const auto* exp_val = item.find("expected_word");
                    const auto* rep_val = item.find("replacement_word");
                    uint64_t exp_u64 = 0;
                    uint64_t rep_u64 = 0;
                    if (!exp_val || !parse_hex_or_dec_u64(*exp_val, exp_u64) ||
                        exp_u64 > std::numeric_limits<uint32_t>::max()) {
                        return reject("Invalid expected_word in code_patch '" + name + "'");
                    }
                    if (!rep_val || !parse_hex_or_dec_u64(*rep_val, rep_u64) ||
                        rep_u64 > std::numeric_limits<uint32_t>::max()) {
                        return reject("Invalid replacement_word in code_patch '" + name + "'");
                    }
                    site.expected_word = static_cast<uint32_t>(exp_u64);
                    site.replacement_word = static_cast<uint32_t>(rep_u64);
                    patch.sites.push_back(std::move(site));
                }
            }
            if (!patch.disabled && patch.sites.empty()) {
                return reject("Enabled code_patch '" + name + "' must declare at least one site");
            }
            p.code_patches.emplace(name, std::move(patch));
        }
    }

    return p;
}

std::string BindingProfile::to_json(bool review_required) const {
    json::JsonObject root;
    root.emplace_back("schema_version", json::JsonVal{static_cast<double>(schema_version)});
    root.emplace_back("profile_id", json::JsonVal{profile_id});
    root.emplace_back("platform", json::JsonVal{platform});
    root.emplace_back("arch", json::JsonVal{arch});
    root.emplace_back("build_id", json::JsonVal{build_id});
    if (review_required) root.emplace_back("review_required", json::JsonVal{true});
    if (!game_version.empty()) {
        root.emplace_back("game_version", json::JsonVal{game_version});
    }
    if (network_environment && !network_environment->empty()) {
        json::JsonObject net_obj;
        if (!network_environment->official_api_origin.empty()) {
            net_obj.emplace_back("official_api_origin", json::JsonVal{network_environment->official_api_origin});
        }
        if (!network_environment->official_auth_origin.empty()) {
            net_obj.emplace_back("official_auth_origin", json::JsonVal{network_environment->official_auth_origin});
        }
        if (!network_environment->official_api_path_prefix.empty()) {
            net_obj.emplace_back("official_api_path_prefix", json::JsonVal{network_environment->official_api_path_prefix});
        }
        if (!network_environment->edition_tags.empty()) {
            json::JsonArray tags;
            tags.reserve(network_environment->edition_tags.size());
            for (const auto& tag : network_environment->edition_tags) {
                tags.emplace_back(json::JsonVal{tag});
            }
            net_obj.emplace_back("edition_tags", json::JsonVal{std::move(tags)});
        }
        root.emplace_back("network_environment", json::JsonVal{std::move(net_obj)});
    }

    auto emit_str_map = [&](const char* key, const std::unordered_map<std::string, std::string>& m) {
        std::vector<std::string> keys;
        keys.reserve(m.size());
        for (const auto& [k, _] : m) keys.push_back(k);
        std::sort(keys.begin(), keys.end());
        json::JsonObject obj;
        for (const auto& k : keys) obj.emplace_back(k, json::JsonVal{m.at(k)});
        root.emplace_back(key, json::JsonVal{std::move(obj)});
    };
    auto emit_size_map = [&](const char* key, const std::unordered_map<std::string, size_t>& m) {
        std::vector<std::string> keys;
        keys.reserve(m.size());
        for (const auto& [k, _] : m) keys.push_back(k);
        std::sort(keys.begin(), keys.end());
        json::JsonObject obj;
        for (const auto& k : keys) {
            const size_t value = m.at(k);
            obj.emplace_back(k, value <= kMaxExactJsonInteger ? json::JsonVal{static_cast<double>(value)}
                                                             : json::JsonVal{std::to_string(value)});
        }
        root.emplace_back(key, json::JsonVal{std::move(obj)});
    };

    auto emit_uptr_map = [&](const char* key, const std::unordered_map<std::string, uintptr_t>& m) {
        std::vector<std::string> keys;
        keys.reserve(m.size());
        for (const auto& [k, _] : m) keys.push_back(k);
        std::sort(keys.begin(), keys.end());
        json::JsonObject obj;
        for (const auto& k : keys) {
            char rva_buf[32]{};
            std::snprintf(rva_buf, sizeof(rva_buf), "0x%llx", static_cast<unsigned long long>(m.at(k)));
            obj.emplace_back(k, json::JsonVal{std::string(rva_buf)});
        }
        root.emplace_back(key, json::JsonVal{std::move(obj)});
    };

    emit_str_map("rtti_aliases", rtti_aliases);
    emit_str_map("platform_symbols", platform_symbols);
    emit_size_map("vtable_slots", vtable_slots);
    emit_size_map("struct_offsets", struct_offsets);
    emit_uptr_map("data_rvas", data_rvas);
    if (schema_version == 3) {
        emit_size_map("class_vtable_lengths", class_vtable_lengths);
        emit_str_map("field_type_signatures", field_type_signatures);
        emit_str_map("aot_bridge_requirements", aot_bridge_requirements);
    }

    std::vector<std::string> sym_keys;
    sym_keys.reserve(symbols.size());
    for (const auto& [k, _] : symbols) sym_keys.push_back(k);
    std::sort(sym_keys.begin(), sym_keys.end());
    json::JsonObject sym_obj;
    for (const auto& k : sym_keys) {
        const auto& s = symbols.at(k);
        json::JsonObject entry;
        char rva_buf[32]{};
        std::snprintf(rva_buf, sizeof(rva_buf), "0x%llx", static_cast<unsigned long long>(s.rva));
        entry.emplace_back("rva", json::JsonVal{std::string(rva_buf)});
        if (s.disabled) {
            entry.emplace_back("disabled", json::JsonVal{true});
        } else {
            entry.emplace_back("bytes", json::JsonVal{format_bytes_16(s.expected_bytes)});
        }
        if (s.relocation) {
            const auto& hint = *s.relocation;
            json::JsonObject relocation{{"pattern", json::JsonVal{hint.pattern}}};
            if (!hint.rtti_name.empty()) {
                json::JsonObject rtti{{"name", json::JsonVal{hint.rtti_name}},
                                      {"slot", json::JsonVal{static_cast<double>(hint.rtti_slot)}}};
                relocation.emplace_back("rtti", json::JsonVal{std::move(rtti)});
            }
            if (!hint.rodata_anchor.empty()) {
                relocation.emplace_back("rodata_anchor", json::JsonVal{hint.rodata_anchor});
            }
            entry.emplace_back("relocation", json::JsonVal{std::move(relocation)});
        }
        sym_obj.emplace_back(k, json::JsonVal{std::move(entry)});
    }
    root.emplace_back("symbols", json::JsonVal{std::move(sym_obj)});

    if (!code_patches.empty()) {
        std::vector<std::string> patch_keys;
        patch_keys.reserve(code_patches.size());
        for (const auto& [k, _] : code_patches) patch_keys.push_back(k);
        std::sort(patch_keys.begin(), patch_keys.end());
        json::JsonObject patches_obj;
        for (const auto& k : patch_keys) {
            const auto& patch = code_patches.at(k);
            json::JsonObject entry;
            if (patch.disabled) {
                entry.emplace_back("disabled", json::JsonVal{true});
            }
            if (patch.safe_mode_required) {
                entry.emplace_back("safe_mode_required", json::JsonVal{true});
            }
            json::JsonArray sites_arr;
            sites_arr.reserve(patch.sites.size());
            for (const auto& site : patch.sites) {
                json::JsonObject s_obj;
                s_obj.emplace_back("symbol", json::JsonVal{site.symbol});
                s_obj.emplace_back("word_offset", json::JsonVal{static_cast<double>(site.word_offset)});
                char exp_buf[16]{};
                char rep_buf[16]{};
                std::snprintf(exp_buf, sizeof(exp_buf), "0x%08x", site.expected_word);
                std::snprintf(rep_buf, sizeof(rep_buf), "0x%08x", site.replacement_word);
                s_obj.emplace_back("expected_word", json::JsonVal{std::string(exp_buf)});
                s_obj.emplace_back("replacement_word", json::JsonVal{std::string(rep_buf)});
                sites_arr.emplace_back(std::move(s_obj));
            }
            entry.emplace_back("sites", json::JsonVal{std::move(sites_arr)});
            patches_obj.emplace_back(k, json::JsonVal{std::move(entry)});
        }
        root.emplace_back("code_patches", json::JsonVal{std::move(patches_obj)});
    }

    return json::serialize(json::JsonVal{std::move(root)});
}

namespace {

struct ProfileSourceStack {
    std::mutex mutex;
    std::atomic<const IProfileSource*> current{nullptr};
    BindingProfileLoader::ScopedSourceGuard* head = nullptr;
};

ProfileSourceStack& profile_source_stack() noexcept {
    static ProfileSourceStack stack;
    return stack;
}

const IProfileSource* resolve_profile_source(const IProfileSource* explicit_source) noexcept {
    return explicit_source ? explicit_source : BindingProfileLoader::default_source();
}

} // namespace

BindingProfileLoader::ScopedSourceGuard::ScopedSourceGuard(const IProfileSource* source) noexcept {
    bind(source);
}

BindingProfileLoader::ScopedSourceGuard::~ScopedSourceGuard() {
    reset();
}

BindingProfileLoader::ScopedSourceGuard::ScopedSourceGuard(ScopedSourceGuard&& other) noexcept {
    auto& stack = profile_source_stack();
    std::lock_guard lock(stack.mutex);
    if (!other.linked_) return;
    source_ = other.source_;
    prev_ = other.prev_;
    next_ = other.next_;
    linked_ = true;
    if (prev_) prev_->next_ = this;
    else stack.head = this;
    if (next_) next_->prev_ = this;
    other.source_ = nullptr;
    other.prev_ = nullptr;
    other.next_ = nullptr;
    other.linked_ = false;
}

BindingProfileLoader::ScopedSourceGuard& BindingProfileLoader::ScopedSourceGuard::operator=(
    ScopedSourceGuard&& other) noexcept {
    if (this == &other) return *this;
    reset();
    auto& stack = profile_source_stack();
    std::lock_guard lock(stack.mutex);
    if (!other.linked_) return *this;
    source_ = other.source_;
    prev_ = other.prev_;
    next_ = other.next_;
    linked_ = true;
    if (prev_) prev_->next_ = this;
    else stack.head = this;
    if (next_) next_->prev_ = this;
    other.source_ = nullptr;
    other.prev_ = nullptr;
    other.next_ = nullptr;
    other.linked_ = false;
    return *this;
}

void BindingProfileLoader::ScopedSourceGuard::bind(const IProfileSource* source) noexcept {
    reset();
    auto& stack = profile_source_stack();
    std::lock_guard lock(stack.mutex);
    source_ = source;
    prev_ = nullptr;
    next_ = stack.head;
    if (stack.head) stack.head->prev_ = this;
    stack.head = this;
    linked_ = true;
    stack.current.store(source_, std::memory_order_release);
}

void BindingProfileLoader::ScopedSourceGuard::reset() noexcept {
    auto& stack = profile_source_stack();
    std::lock_guard lock(stack.mutex);
    if (!linked_) return;
    if (prev_) prev_->next_ = next_;
    else stack.head = next_;
    if (next_) next_->prev_ = prev_;
    source_ = nullptr;
    prev_ = nullptr;
    next_ = nullptr;
    linked_ = false;
    stack.current.store(stack.head ? stack.head->source_ : nullptr, std::memory_order_release);
}

const IProfileSource* BindingProfileLoader::default_source() noexcept {
    return profile_source_stack().current.load(std::memory_order_acquire);
}

const std::vector<BindingProfile>& BindingProfileLoader::load_embedded_profiles(
    const IProfileSource* source) {
    static const std::vector<BindingProfile> kEmptyProfiles;
    const IProfileSource* resolved = resolve_profile_source(source);
    return resolved ? resolved->embedded_profiles() : kEmptyProfiles;
}

const BindingProfile* BindingProfileLoader::baseline_profile(const IProfileSource* source) {
    const IProfileSource* resolved = resolve_profile_source(source);
    return resolved ? resolved->baseline_profile() : nullptr;
}

ProfileLoadResult BindingProfileLoader::load_for_image(const IBinaryImage& image,
                                                       std::string_view platform,
                                                       std::string_view arch,
                                                       std::string_view profiles_dir,
                                                       ILogger* logger,
                                                       const RttiResolver* rtti,
                                                       const IProfileSource* source,
                                                       std::string_view bundled_profiles_dir,
                                                       const BundledProfileReader& bundled_profile_reader) {
    const std::string build_id = image.build_id();
    auto result = load_for_target(platform, arch, build_id, profiles_dir, logger, source,
                                  bundled_profiles_dir, bundled_profile_reader);
    if (result.exact_build_match) return result;

    const auto* baseline = baseline_profile(source);
    if (baseline && build_id.size() >= 16 && build_id.size() <= 128 && is_build_id(build_id) &&
        baseline->matches_target(platform, arch, baseline->build_id)) {
        auto relocated = std::make_shared<BindingProfile>(*result.profile);
        std::unordered_map<uintptr_t, uintptr_t> old_rva_by_match;
        std::unordered_set<uintptr_t> colliding_matches;
        size_t ambiguous = 0;
        for (const auto& [name, symbol] : baseline->symbols) {
            if (!symbol.relocation) continue;
            const auto match = relocate_arm64_binding(image, symbol, rtti);
            BindingSymbolEntry entry;
            entry.disabled = !match.rva.has_value();
            if (match.rva) {
                entry.rva = *match.rva;
                entry.expected_bytes = symbol.expected_bytes;
                entry.relocation = symbol.relocation;
                const auto [it, inserted] = old_rva_by_match.emplace(entry.rva, symbol.rva);
                if (!inserted && it->second != symbol.rva) colliding_matches.insert(entry.rva);
            } else if (match.evidence == BindingEvidence::Ambiguous) {
                ++ambiguous;
            }
            relocated->symbols.emplace(name, std::move(entry));
        }
        size_t verified = 0;
        size_t corroborated = 0;
        for (auto& [_, symbol] : relocated->symbols) {
            if (!symbol.disabled && colliding_matches.contains(symbol.rva)) {
                symbol = BindingSymbolEntry{};
                symbol.disabled = true;
            }
            if (!symbol.disabled) {
                ++verified;
                if (!symbol.relocation->rtti_name.empty() || !symbol.relocation->rodata_anchor.empty()) {
                    ++corroborated;
                }
            }
        }
        if (!relocated->symbols.empty()) {
            result.diagnostic += ". Relocation verified " + std::to_string(verified) + "/" +
                                 std::to_string(relocated->symbols.size()) + " symbols (" +
                                 std::to_string(corroborated) + " corroborated, " +
                                 std::to_string(ambiguous) + " ambiguous, " +
                                 std::to_string(colliding_matches.size()) + " RVA collisions)";
            if (verified > 0) {
                relocated->profile_id = std::string(platform) + "-" + build_id + "-relocated";
                relocated->source = "relocated";
            }
            result.profile = relocated;
        }
        if (!profiles_dir.empty()) {
            BindingProfile draft = *relocated;
            BindingSymbolEntry disabled_symbol;
            disabled_symbol.disabled = true;
            BindingCodePatchEntry disabled_patch;
            disabled_patch.disabled = true;
            std::transform(draft.build_id.begin(), draft.build_id.end(), draft.build_id.begin(), ascii_lower);
            draft.profile_id = baseline->platform + "-" + draft.build_id;
            for (const auto& [name, _] : baseline->symbols) {
                draft.symbols.try_emplace(name, disabled_symbol);
            }
            for (const auto& [name, _] : baseline->code_patches) {
                draft.code_patches.try_emplace(name, disabled_patch);
            }
            const auto path = path_from_utf8(profiles_dir) / path_from_utf8(draft.profile_id + ".profile.draft.json");
            const bool available = write_profile_draft(path, draft);
            result.diagnostic += available ? ". Draft requires review: " : ". Could not write profile draft: ";
            result.diagnostic += path_to_generic_utf8(path);
        }
    }
    if (logger) {
        logger->log(result.profile->source == "relocated" ? ARK_LOG_INFO : ARK_LOG_WARN,
                    "BindingProfile", result.diagnostic);
    }
    return result;
}

ProfileLoadResult BindingProfileLoader::load_for_target(std::string_view platform,
                                                        std::string_view arch,
                                                        std::string_view build_id,
                                                        std::string_view profiles_dir,
                                                        ILogger* logger,
                                                        const IProfileSource* source,
                                                        std::string_view bundled_profiles_dir,
                                                        const BundledProfileReader& bundled_profile_reader) {
    namespace fs = std::filesystem;
    ProfileLoadResult res{};
    const auto& embedded = load_embedded_profiles(source);
    const auto match = std::find_if(embedded.begin(), embedded.end(), [&](const auto& profile) {
        return profile.matches_target(platform, arch, build_id);
    });

    auto try_parse_profile_blob = [&](std::string_view label,
                                      std::string_view json_text,
                                      std::string_view source_tag,
                                      bool merge_embedded) -> bool {
        std::string error = "File is empty, unreadable, or exceeds 4 MiB";
        auto parsed = !json_text.empty() ? BindingProfile::parse_json(json_text, &error) : std::nullopt;
        if (!parsed) {
            if (logger) {
                logger->log(ARK_LOG_WARN, "BindingProfile",
                            "Skipping invalid " + std::string(source_tag) + " profile " +
                                std::string(label) + ": " + error);
            }
            return false;
        }
        if (!parsed->matches_target(platform, arch, build_id)) return false;

        if (merge_embedded && match != embedded.end()) {
            for (const auto& [name, symbol] : match->symbols) {
                parsed->symbols.try_emplace(name, symbol);
            }
            for (const auto& [name, patch] : match->code_patches) {
                parsed->code_patches.try_emplace(name, patch);
            }
            for (const auto& [name, slot] : match->vtable_slots) {
                parsed->vtable_slots.try_emplace(name, slot);
            }
            for (const auto& [name, offset] : match->struct_offsets) {
                parsed->struct_offsets.try_emplace(name, offset);
            }
            for (const auto& [name, rva] : match->data_rvas) {
                parsed->data_rvas.try_emplace(name, rva);
            }
            for (const auto& [name, alias] : match->rtti_aliases) {
                parsed->rtti_aliases.try_emplace(name, alias);
            }
            for (const auto& [name, symbol] : match->platform_symbols) {
                parsed->platform_symbols.try_emplace(name, symbol);
            }
            if (match->network_environment) {
                if (!parsed->network_environment) {
                    parsed->network_environment = match->network_environment;
                } else {
                    if (parsed->network_environment->official_api_origin.empty()) {
                        parsed->network_environment->official_api_origin =
                            match->network_environment->official_api_origin;
                    }
                    if (parsed->network_environment->official_auth_origin.empty()) {
                        parsed->network_environment->official_auth_origin =
                            match->network_environment->official_auth_origin;
                    }
                    if (parsed->network_environment->official_api_path_prefix.empty()) {
                        parsed->network_environment->official_api_path_prefix =
                            match->network_environment->official_api_path_prefix;
                    }
                    if (parsed->network_environment->edition_tags.empty()) {
                        parsed->network_environment->edition_tags =
                            match->network_environment->edition_tags;
                    }
                }
            }
        }
        parsed->source = std::string(source_tag);
        res.profile = std::make_shared<const BindingProfile>(std::move(*parsed));
        res.exact_build_match = true;
        res.loaded_from_external = true;
        res.loaded_path = std::string(label);
        res.diagnostic = "Loaded " + std::string(source_tag) + " binding profile '" + res.profile->profile_id +
                         "' from " + res.loaded_path;
        if (logger) logger->log(ARK_LOG_INFO, "BindingProfile", res.diagnostic);
        return true;
    };

    auto scan_profile_dir = [&](std::string_view dir_sv,
                                std::string_view source_tag,
                                bool merge_embedded) -> bool {
        if (dir_sv.empty() || platform.empty() || arch.empty() || !is_build_id(build_id)) {
            return false;
        }
        std::error_code ec;
        const fs::path dir = path_from_utf8(dir_sv);
        std::vector<fs::path> candidates;
        for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
            std::error_code status_error;
            if (it->is_regular_file(status_error) &&
                path_to_generic_utf8(it->path().filename()).ends_with(".profile.json")) {
                candidates.push_back(it->path());
            }
        }
        std::sort(candidates.begin(), candidates.end());
        for (const auto& candidate : candidates) {
            const auto contents = read_file_text(candidate);
            if (try_parse_profile_blob(path_to_generic_utf8(candidate),
                                       contents ? std::string_view(*contents) : std::string_view{},
                                       source_tag,
                                       merge_embedded)) {
                return true;
            }
        }
        return false;
    };

    // 1. User/signed external override profiles in profiles_dir (highest priority)
    if (scan_profile_dir(profiles_dir, "external", true)) {
        return res;
    }

    // 2. Match embedded default profiles bundled at build time
    if (match != embedded.end()) {
        res.profile = std::make_shared<const BindingProfile>(*match);
        res.exact_build_match = true;
        res.diagnostic = "Loaded embedded binding profile '" + res.profile->profile_id +
                         "' (" + std::to_string(res.profile->symbols.size()) + " symbols)";
        if (logger) logger->log(ARK_LOG_INFO, "BindingProfile", res.diagnostic);
        return res;
    }

    // 3. Patch-time bundled auto-adapted profiles (iOS Frameworks/ark_profiles, Android assets/ark_profiles)
    if (scan_profile_dir(bundled_profiles_dir, "bundled", false)) {
        return res;
    }
    if (bundled_profile_reader && !platform.empty() && !arch.empty() && is_build_id(build_id)) {
        auto blobs = bundled_profile_reader();
        std::sort(blobs.begin(), blobs.end(),
                  [](const auto& a, const auto& b) { return a.first < b.first; });
        for (const auto& [label, json_text] : blobs) {
            if (try_parse_profile_blob(label, json_text, "bundled", false)) {
                return res;
            }
        }
    }

    // 4. No matching profile. Only independently relocated symbols can be added.
    auto fallback = std::make_shared<BindingProfile>();
    fallback->profile_id = "unmatched";
    fallback->platform = std::string(platform);
    fallback->arch = std::string(arch);
    fallback->build_id = std::string(build_id);
    fallback->source = "unmatched";
    res.profile = std::move(fallback);
    res.exact_build_match = false;
    res.diagnostic = "No binding profile matched platform='" + std::string(platform) +
                     "' arch='" + std::string(arch) + "' build_id='" + std::string(build_id) + "'";
    return res;
}

bool BindingProfileLoader::has_verified_profile(const BindingProfile* profile,
                                                std::string_view build_id,
                                                const IProfileSource* source) noexcept {
    if (build_id.empty()) return false;
    auto eq_ci = [](std::string_view a, std::string_view b) noexcept {
        if (a.size() != b.size()) return false;
        for (size_t i = 0; i < a.size(); ++i) {
            const unsigned char ca = static_cast<unsigned char>(a[i]);
            const unsigned char cb = static_cast<unsigned char>(b[i]);
            const unsigned char la = (ca >= 'A' && ca <= 'Z') ? static_cast<unsigned char>(ca + 32) : ca;
            const unsigned char lb = (cb >= 'A' && cb <= 'Z') ? static_cast<unsigned char>(cb + 32) : cb;
            if (la != lb) return false;
        }
        return true;
    };
    // A supplied profile must stand on its own, even on the baseline build.
    if (profile) {
        const bool verified_source = profile->source == "embedded" ||
            profile->source == "external" || profile->source == "bundled";
        return verified_source && eq_ci(profile->build_id, build_id);
    }
    try {
        const auto* base = baseline_profile(source);
        return base && eq_ci(base->build_id, build_id);
    } catch (...) {
        return false;
    }
}

} // namespace ark::core
