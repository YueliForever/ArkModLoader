#include "arccreate_package.hpp"

#include "arccreate_aff.hpp"
#include "arccreate_provenance.hpp"
#include "safe_yaml.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <unordered_map>
#include <unordered_set>

namespace ark_scenecontrol_ext {

namespace {

namespace fs = std::filesystem;

fs::path path_from_utf8(std::string_view s) {
    return fs::path(std::u8string_view(reinterpret_cast<const char8_t*>(s.data()), s.size()));
}

std::string path_to_generic_utf8(const fs::path& p) {
    const auto u8 = p.generic_u8string();
    return std::string(reinterpret_cast<const char*>(u8.data()), u8.size());
}

std::string to_lower_ascii(std::string_view sv) {
    std::string out(sv);
    for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

std::string to_upper_ascii(std::string_view sv) {
    std::string out(sv);
    for (char& c : out) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    return out;
}

std::string_view trim_sv(std::string_view sv) noexcept {
    while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.front()))) sv.remove_prefix(1);
    while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.back()))) sv.remove_suffix(1);
    return sv;
}

int hex_nibble(char c) noexcept {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

std::string path_basename(std::string_view posix_path) {
    const size_t slash = posix_path.rfind('/');
    return std::string(slash == std::string_view::npos ? posix_path : posix_path.substr(slash + 1));
}

std::string path_extension_lower(std::string_view posix_path) {
    const std::string base = path_basename(posix_path);
    const size_t dot = base.rfind('.');
    if (dot == std::string::npos || dot == 0) return {};
    return to_lower_ascii(std::string_view(base).substr(dot));
}

bool is_safe_wav_basename(std::string_view base) noexcept {
    if (base.size() < 5 || base.size() > 128 || !base.ends_with(".wav")) return false;
    for (size_t i = 0; i + 4 < base.size(); ++i) {
        const char c = base[i];
        const bool alnum = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9');
        if (!alnum && (i == 0 || (c != '_' && c != '.' && c != '-'))) return false;
    }
    return true;
}

uint32_t fnv1a_32(std::string_view sv) noexcept {
    uint32_t h = 2166136261u;
    for (unsigned char c : sv) {
        h ^= c;
        h *= 16777619u;
    }
    return h;
}

std::string sanitize_song_id(std::string_view identifier) {
    std::string out = "arccreate_";
    out.reserve(out.size() + std::min<size_t>(identifier.size(), 64u));
    for (char c : identifier) {
        if (out.size() >= 80u) break;
        const unsigned char uc = static_cast<unsigned char>(c);
        if (std::isalnum(uc)) {
            out.push_back(static_cast<char>(std::tolower(uc)));
        } else if (c == '_' || c == '-' || c == '.') {
            if (out.back() != '_') out.push_back('_');
        }
    }
    while (!out.empty() && out.back() == '_') out.pop_back();
    if (out.size() <= 10u) {
        char hex[16]{};
        std::snprintf(hex, sizeof(hex), "%08x", fnv1a_32(identifier));
        out = "arccreate_" + std::string(hex);
    }
    return out;
}

bool parse_hex_argb(std::string_view raw, uint32_t& out_argb) noexcept {
    raw = trim_sv(raw);
    if (!raw.empty() && raw.front() == '#') raw.remove_prefix(1);
    if (raw.size() != 6u && raw.size() != 8u) return false;
    uint32_t v = 0;
    for (char c : raw) {
        const int h = hex_nibble(c);
        if (h < 0) return false;
        v = (v << 4) | static_cast<uint32_t>(h);
    }
    if (raw.size() == 6u) {
        out_argb = 0xFF000000u | v;
    } else {
        const uint32_t rgb = (v >> 8) & 0xFFFFFFu;
        const uint32_t a = v & 0xFFu;
        out_argb = (a << 24) | rgb;
    }
    return true;
}

bool parse_double_strict(std::string_view text, double& out) noexcept {
    text = trim_sv(text);
    if (text.empty() || text.size() > 128u) return false;
    std::string tmp(text);
    char* end = nullptr;
    const double v = std::strtod(tmp.c_str(), &end);
    if (!end || *end != '\0' || !std::isfinite(v)) return false;
    out = v;
    return true;
}

std::string yaml_text(const YamlValue* obj, std::string_view key, std::string_view fallback = {}) {
    if (!obj || !obj->is_map()) return std::string(fallback);
    const YamlValue* val = obj->find(key);
    if (!val || val->is_null()) return std::string(fallback);
    return val->as_str(fallback);
}

std::optional<std::string> normalize_rel_path(std::string_view raw, std::string& error) {
    std::string p(raw);
    for (char& c : p) if (c == '\\') c = '/';
    if (!ArcCreatePackageImporter::is_safe_package_path(p)) {
        error = "Unsafe relative path in ArcCreate metadata: " + std::string(raw);
        return std::nullopt;
    }
    return p;
}

std::optional<std::string> normalize_dir_prefix(const YamlValue* dir_val, std::string& error) {
    if (!dir_val || dir_val->is_null()) return std::string();
    const std::string raw = dir_val->as_str();
    if (raw.empty()) return std::string();
    auto norm = normalize_rel_path(raw, error);
    if (!norm) return std::nullopt;
    while (!norm->empty() && norm->back() == '/') norm->pop_back();
    if (!norm->empty()) norm->push_back('/');
    return norm;
}

int resolve_difficulty_slot(const YamlValue& chart,
                            std::string_view chart_path,
                            const std::unordered_set<int>& used,
                            std::vector<std::string>& warnings) {
    const std::string base = path_basename(chart_path);
    if (base.size() == 5u && base.ends_with(".aff") && base[0] >= '0' && base[0] <= '4') {
        return base[0] - '0';
    }
    const std::string name = to_upper_ascii(trim_sv(yaml_text(&chart, "difficulty")));
    static constexpr const char* kFull[5] = {"PAST", "PRESENT", "FUTURE", "BEYOND", "ETERNAL"};
    static constexpr const char* kShort[5] = {"PST", "PRS", "FTR", "BYD", "ETR"};
    for (int i = 0; i < 5; ++i) {
        for (std::string_view tok : {std::string_view(kFull[i]), std::string_view(kShort[i])}) {
            if (name == tok || (name.size() > tok.size() && name.starts_with(tok) && name[tok.size()] == ' ')) {
                return i;
            }
        }
    }
    if (name.starts_with("INSCRIBED")) return 3;
    static constexpr int kFallbackOrder[5] = {2, 3, 4, 0, 1};
    for (int slot : kFallbackOrder) {
        if (!used.contains(slot)) {
            warnings.push_back("Custom ArcCreate difficulty '" + name + "' mapped to slot " +
                               std::to_string(slot));
            return slot;
        }
    }
    return -1;
}

bool parse_trailing_rating(std::string_view authored, int32_t& out_rating, bool& out_plus) noexcept {
    authored = trim_sv(authored);
    if (authored.empty()) return false;
    bool plus = false;
    if (authored.back() == '+') {
        plus = true;
        authored.remove_suffix(1);
    }
    if (authored.empty() || !std::isdigit(static_cast<unsigned char>(authored.back()))) return false;
    size_t start = authored.size();
    while (start > 0 && std::isdigit(static_cast<unsigned char>(authored[start - 1]))) --start;
    const size_t digits = authored.size() - start;
    if (digits == 0 || digits > 3) return false;
    if (start > 0 && !std::isspace(static_cast<unsigned char>(authored[start - 1]))) return false;
    int32_t val = 0;
    for (size_t i = start; i < authored.size(); ++i) val = val * 10 + (authored[i] - '0');
    out_rating = val;
    out_plus = plus;
    return true;
}

bool has_valid_audio_header(const uint8_t* head, size_t len, std::string& out_ext) noexcept {
    if (len >= 4u && std::memcmp(head, "OggS", 4) == 0) {
        out_ext = ".ogg";
        return true;
    }
    if (len >= 12u && std::memcmp(head, "RIFF", 4) == 0 && std::memcmp(head + 8, "WAVE", 4) == 0) {
        out_ext = ".wav";
        return true;
    }
    return false;
}

bool has_valid_image_header(const uint8_t* head, size_t len, std::string_view ext) noexcept {
    if (ext == ".png") {
        static constexpr uint8_t kPng[8] = {0x89u, 'P', 'N', 'G', 0x0Du, 0x0Au, 0x1Au, 0x0Au};
        return len >= 8u && std::memcmp(head, kPng, 8) == 0;
    }
    if (ext == ".jpg" || ext == ".jpeg") {
        return len >= 3u && head[0] == 0xFFu && head[1] == 0xD8u && head[2] == 0xFFu;
    }
    return false;
}

/* Detects actual container from magic (ignores possibly misleading .png/.jpg suffix). Returns ".png", ".jpg" or "". */
std::string detect_image_ext(const uint8_t* head, size_t len) {
    if (has_valid_image_header(head, len, ".png")) return ".png";
    if (has_valid_image_header(head, len, ".jpg")) return ".jpg";
    return {};
}

std::string normalize_difficulty_color(std::string_view raw) {
    const size_t hash = raw.find('#');
    if (hash == std::string_view::npos) return {};
    std::string_view hex = raw.substr(hash + 1u);
    if (hex.size() < 6u) return {};
    size_t n = (hex.size() >= 8u) ? 8u : 6u;
    std::string out = "#";
    out.reserve(n + 1u);
    for (size_t i = 0; i < n; ++i) {
        const int h = hex_nibble(hex[i]);
        if (h < 0) return {};
        out.push_back("0123456789ABCDEF"[h]);
    }
    return out;
}

std::string extract_difficulty_label(std::string_view raw_difficulty) {
    std::string_view s = trim_sv(raw_difficulty);
    if (s.empty()) return {};
    const size_t sp = s.find_first_of(" \t");
    std::string_view first = (sp == std::string_view::npos) ? s : s.substr(0, sp);
    std::string up = to_upper_ascii(first);
    static constexpr std::string_view kStock[] = {
        "PAST", "PST", "PRESENT", "PRS", "FUTURE", "FTR",
        "BEYOND", "BYD", "ETERNAL", "ETR", "INSCRIBED",
    };
    for (std::string_view stock : kStock) {
        if (up == stock) return {};
    }
    if (first.size() > 24u) first = first.substr(0, 24u);
    return std::string(first);
}

size_t read_file_head(const fs::path& p, uint8_t* out, size_t cap) {
    std::ifstream ifs(p, std::ios::binary);
    if (!ifs.is_open()) return 0;
    ifs.read(reinterpret_cast<char*>(out), static_cast<std::streamsize>(cap));
    const std::streamsize got = ifs.gcount();
    return got > 0 ? static_cast<size_t>(got) : 0u;
}

bool read_file_bounded(const fs::path& p, size_t max_bytes, std::string& out, std::string& error) {
    std::error_code ec;
    const auto st = fs::symlink_status(p, ec);
    if (ec || fs::is_symlink(st) || !fs::is_regular_file(st)) {
        error = "File missing or is a symlink";
        return false;
    }
    const uint64_t sz = fs::file_size(p, ec);
    if (ec || sz > max_bytes) {
        error = "File exceeds allowed byte limit";
        return false;
    }
    std::ifstream ifs(p, std::ios::binary);
    if (!ifs.is_open()) {
        error = "Failed to open file";
        return false;
    }
    out.resize(static_cast<size_t>(sz));
    if (sz > 0) {
        ifs.read(out.data(), static_cast<std::streamsize>(sz));
        if (!ifs) {
            error = "Failed to read file";
            return false;
        }
    }
    return true;
}

bool write_string_file(const fs::path& dst, std::string_view data, std::string& error) {
    std::error_code ec;
    fs::create_directories(dst.parent_path(), ec);
    if (ec) {
        error = "Failed to create output directory";
        return false;
    }
    std::ofstream ofs(dst, std::ios::binary | std::ios::trunc);
    if (!ofs.is_open()) {
        error = "Failed to open output file";
        return false;
    }
    if (!data.empty()) ofs.write(data.data(), static_cast<std::streamsize>(data.size()));
    ofs.flush();
    if (!ofs.good()) {
        error = "Failed to write output file";
        return false;
    }
    return true;
}

bool copy_file_checked(const fs::path& src, const fs::path& dst, std::string& error) {
    std::error_code ec;
    fs::create_directories(dst.parent_path(), ec);
    if (ec) {
        error = "Failed to create destination directory";
        return false;
    }
    const auto st = fs::symlink_status(dst, ec);
    if (!ec && fs::is_symlink(st)) {
        error = "Refusing to overwrite symlink destination";
        return false;
    }
    fs::copy_file(src, dst, fs::copy_options::overwrite_existing, ec);
    if (ec) {
        error = "Failed to copy staged asset: " + ec.message();
        return false;
    }
    return true;
}

void append_json_escaped(std::string& out, std::string_view s) {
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

void append_json_number(std::string& out, double d) {
    if (!std::isfinite(d)) {
        out += "0";
        return;
    }
    if (std::trunc(d) == d && d >= -9007199254740992.0 && d <= 9007199254740992.0) {
        out += std::to_string(static_cast<int64_t>(d));
        return;
    }
    char buf[64]{};
    std::snprintf(buf, sizeof(buf), "%.12g", d == 0.0 ? 0.0 : d);
    for (char* p = buf; *p; ++p) if (*p == ',') *p = '.';
    out += buf;
}

uint16_t read_le16(const uint8_t* p) noexcept {
    return static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8);
}

uint32_t read_le32(const uint8_t* p) noexcept {
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
}

uint64_t read_le64(const uint8_t* p) noexcept {
    return static_cast<uint64_t>(read_le32(p)) | (static_cast<uint64_t>(read_le32(p + 4)) << 32);
}

struct ScopedTempDir {
    fs::path path;
    ~ScopedTempDir() {
        if (!path.empty()) {
            std::error_code ec;
            fs::remove_all(path, ec);
        }
    }
};

uint64_t next_stage_id() noexcept {
    static std::atomic<uint64_t> seq{1};
    return seq.fetch_add(1, std::memory_order_relaxed);
}

} // namespace

bool ArcCreatePackageImporter::is_safe_package_path(std::string_view rel_path) noexcept {
    if (rel_path.empty() || rel_path.size() > 1024u || rel_path.front() == '/') return false;
    for (char c : rel_path) {
        if (c == '\\' || c == ':' || c == '\0' || c == '\r' || c == '\n' || c == '\t') return false;
    }
    size_t pos = 0;
    size_t depth = 0;
    while (pos < rel_path.size()) {
        const size_t slash = rel_path.find('/', pos);
        const std::string_view seg = (slash == std::string_view::npos)
                                         ? rel_path.substr(pos)
                                         : rel_path.substr(pos, slash - pos);
        if (seg.empty()) {
            if (slash == rel_path.size() - 1u) break;
            return false;
        }
        if (seg == "." || seg == ".." || seg.size() > 180u || seg.back() == ' ') return false;
        if (++depth > 12u) return false;
        if (slash == std::string_view::npos) break;
        pos = slash + 1;
    }
    return depth > 0;
}

bool ArcCreatePackageImporter::is_blocked_executable_filename(std::string_view path) noexcept {
    const std::string lower = to_lower_ascii(path);
    static constexpr std::string_view kBlocked[] = {
        ".so", ".dex", ".apk", ".jar", ".elf", ".sh", ".exe", ".dll",
        ".oat", ".odex", ".vdex", ".bat", ".cmd", ".dylib", ".wasm",
    };
    for (std::string_view ext : kBlocked) {
        if (lower.size() >= ext.size() &&
            lower.compare(lower.size() - ext.size(), ext.size(), ext) == 0) {
            return true;
        }
    }
    return false;
}

bool ArcCreatePackageImporter::has_blocked_binary_magic(const uint8_t* data, size_t len) noexcept {
    if (!data || len < 2) return false;
    if (data[0] == 'M' && data[1] == 'Z') return true;
    if (len < 4) return false;
    if (data[0] == 0x7Fu && data[1] == 'E' && data[2] == 'L' && data[3] == 'F') return true;
    if (data[0] == 'd' && data[1] == 'e' && data[2] == 'x' && data[3] == '\n') return true;
    if (data[0] == 0x00u && data[1] == 'a' && data[2] == 's' && data[3] == 'm') return true;
    if (data[0] == 'v' && data[1] == 'd' && data[2] == 'e' && data[3] == 'x') return true;
    const uint32_t word = (uint32_t(data[0]) << 24) | (uint32_t(data[1]) << 16) |
                          (uint32_t(data[2]) << 8) | uint32_t(data[3]);
    return word == 0xFEEDFACEu || word == 0xFEEDFACFu || word == 0xCEFAEDFEu || word == 0xCFFAEDFEu ||
           word == 0xCAFEBABEu || word == 0xBEBAFECAu || word == 0xCAFEBABFu || word == 0xBFBAFECAu;
}

bool ArcCreatePackageImporter::has_valid_mp4_header(const uint8_t* data, size_t len) noexcept {
    if (!data || len < 12u) return false;
    return std::memcmp(data + 4, "ftyp", 4) == 0;
}

bool ArcCreatePackageImporter::has_valid_webm_header(const uint8_t* data, size_t len) noexcept {
    if (!data || len < 4u) return false;
    return data[0] == 0x1Au && data[1] == 0x45u && data[2] == 0xDFu && data[3] == 0xA3u;
}

bool ArcCreatePackageImporter::is_arcpkg(const std::string& zip_path) {
    if (zip_path.empty()) return false;
    std::error_code ec;
    const fs::path src = path_from_utf8(zip_path);
    const auto st = fs::symlink_status(src, ec);
    if (ec || fs::is_symlink(st) || !fs::is_regular_file(st)) return false;
    const uint64_t fsz = fs::file_size(src, ec);
    if (ec || fsz < 22u || fsz > 2ull * 1024ull * 1024ull * 1024ull) return false;

    std::ifstream ifs(src, std::ios::binary);
    if (!ifs.is_open()) return false;

    // Locate End-of-Central-Directory record in the final <= 65557 bytes
    const size_t tail_len = static_cast<size_t>(std::min<uint64_t>(fsz, 65557ull));
    const uint64_t tail_ofs = fsz - tail_len;
    std::vector<uint8_t> tail(tail_len);
    ifs.seekg(static_cast<std::streamoff>(tail_ofs), std::ios::beg);
    ifs.read(reinterpret_cast<char*>(tail.data()), static_cast<std::streamsize>(tail_len));
    if (!ifs) return false;

    size_t eocd_pos = std::string::npos;
    for (size_t i = tail_len - 22u + 1u; i-- > 0;) {
        if (tail[i] == 0x50u && tail[i + 1] == 0x4Bu && tail[i + 2] == 0x05u && tail[i + 3] == 0x06u) {
            const uint16_t comment_len = read_le16(tail.data() + i + 20);
            if (i + 22u + comment_len == tail_len) {
                eocd_pos = i;
                break;
            }
        }
    }
    if (eocd_pos == std::string::npos) return false;

    uint64_t cd_entries = read_le16(tail.data() + eocd_pos + 10);
    uint64_t cd_size = read_le32(tail.data() + eocd_pos + 12);
    uint64_t cd_offset = read_le32(tail.data() + eocd_pos + 16);

    // Optional ZIP64 EOCD locator (20 bytes immediately preceding EOCD)
    if ((cd_entries == 0xFFFFu || cd_size == 0xFFFFFFFFu || cd_offset == 0xFFFFFFFFu) && eocd_pos >= 20u) {
        const size_t loc = eocd_pos - 20u;
        if (tail[loc] == 0x50u && tail[loc + 1] == 0x4Bu && tail[loc + 2] == 0x06u && tail[loc + 3] == 0x07u) {
            const uint64_t z64_ofs = read_le64(tail.data() + loc + 8);
            if (z64_ofs + 56u <= fsz) {
                uint8_t z64[56]{};
                ifs.clear();
                ifs.seekg(static_cast<std::streamoff>(z64_ofs), std::ios::beg);
                ifs.read(reinterpret_cast<char*>(z64), 56);
                if (ifs && z64[0] == 0x50u && z64[1] == 0x4Bu && z64[2] == 0x06u && z64[3] == 0x06u) {
                    cd_entries = read_le64(z64 + 32);
                    cd_size = read_le64(z64 + 40);
                    cd_offset = read_le64(z64 + 48);
                }
            }
        }
    }

    if (cd_entries == 0 || cd_entries > 65536u || cd_size > 16u * 1024u * 1024u ||
        cd_offset > fsz || cd_size > fsz - cd_offset) {
        return false;
    }

    std::vector<uint8_t> cd(static_cast<size_t>(cd_size));
    ifs.clear();
    ifs.seekg(static_cast<std::streamoff>(cd_offset), std::ios::beg);
    ifs.read(reinterpret_cast<char*>(cd.data()), static_cast<std::streamsize>(cd_size));
    if (!ifs) return false;

    size_t pos = 0;
    for (uint64_t i = 0; i < cd_entries && pos + 46u <= cd.size(); ++i) {
        if (cd[pos] != 0x50u || cd[pos + 1] != 0x4Bu || cd[pos + 2] != 0x01u || cd[pos + 3] != 0x02u) {
            return false;
        }
        const uint16_t name_len = read_le16(cd.data() + pos + 28);
        const uint16_t extra_len = read_le16(cd.data() + pos + 30);
        const uint16_t comment_len = read_le16(cd.data() + pos + 32);
        if (pos + 46u + name_len + extra_len + comment_len > cd.size()) return false;
        const std::string_view name(reinterpret_cast<const char*>(cd.data() + pos + 46u), name_len);
        if (name == "index.yml") return true;
        pos += 46u + name_len + extra_len + comment_len;
    }
    return false;
}

ArcCreateImportResult ArcCreatePackageImporter::import_package(
    const std::string& arcpkg_path,
    const std::string& dest_root_dir,
    const ArcCreateZipOps& zip_ops,
    const ArcCreateImportOptions& opts) {
    ArcCreateImportResult result;
    if (arcpkg_path.empty() || dest_root_dir.empty()) {
        result.error = "Empty .arcpkg path or destination directory";
        return result;
    }
    if (!zip_ops.extract_zip_secure) {
        result.error = "Secure ZIP extractor unavailable";
        return result;
    }

    std::error_code ec;
    const fs::path src = path_from_utf8(arcpkg_path);
    const auto src_st = fs::symlink_status(src, ec);
    if (ec || fs::is_symlink(src_st) || !fs::is_regular_file(src_st)) {
        result.error = "ArcCreate package does not exist or is a symlink";
        return result;
    }
    const uint64_t fsz = fs::file_size(src, ec);
    if (ec || fsz < 22u) {
        result.error = "ArcCreate package is too small to be a valid ZIP archive";
        return result;
    }
    if (opts.max_package_bytes > 0 && fsz > opts.max_package_bytes) {
        result.error = "ArcCreate package exceeds 2 GiB maximum size limit";
        return result;
    }
    if (!is_arcpkg(arcpkg_path)) {
        result.error = "Archive is not a valid ArcCreate .arcpkg (missing root index.yml)";
        return result;
    }

    const fs::path dest_root = path_from_utf8(dest_root_dir);
    fs::create_directories(dest_root, ec);
    if (ec) {
        result.error = "Failed to create destination root directory";
        return result;
    }

    ScopedTempDir stage{dest_root / (".arcpkg_stage_" + std::to_string(next_stage_id()))};
    uint32_t extracted_files = 0;
    uint64_t extracted_bytes = 0;
    std::string zip_err;
    if (!zip_ops.extract_zip_secure(arcpkg_path, path_to_generic_utf8(stage.path),
                                    extracted_files, extracted_bytes, zip_err)) {
        result.error = zip_err.empty() ? "Failed to extract .arcpkg securely" : zip_err;
        return result;
    }
    if (extracted_files == 0 || extracted_files > opts.max_entries ||
        (opts.max_package_bytes > 0 && extracted_bytes > opts.max_package_bytes)) {
        result.error = "Extracted .arcpkg exceeded file count or 2 GiB byte limit";
        return result;
    }

    // Defense-in-depth scan of extracted staging directory: paths, symlinks, executables, case collisions
    std::unordered_map<std::string, fs::path> files;
    std::unordered_set<std::string> folded_paths;
    uint64_t walked_bytes = 0;

    std::error_code walk_ec;
    for (auto it = fs::recursive_directory_iterator(stage.path, fs::directory_options::none, walk_ec);
         !walk_ec && it != fs::recursive_directory_iterator(); it.increment(walk_ec)) {
        std::error_code st_ec;
        const auto st = fs::symlink_status(it->path(), st_ec);
        if (st_ec || fs::is_symlink(st)) {
            result.error = "Rejected symlink inside .arcpkg";
            return result;
        }
        const std::string rel = path_to_generic_utf8(fs::relative(it->path(), stage.path, st_ec));
        if (st_ec || !is_safe_package_path(rel)) {
            result.error = "Rejected unsafe relative path in .arcpkg: " + rel;
            return result;
        }
        const std::string folded = to_lower_ascii(rel);
        if (!folded_paths.insert(folded).second) {
            result.error = "Case-colliding path in .arcpkg: " + rel;
            return result;
        }
        if (fs::is_directory(st)) continue;
        if (!fs::is_regular_file(st)) {
            result.error = "Unsupported special file in .arcpkg: " + rel;
            return result;
        }
        if (is_blocked_executable_filename(rel)) {
            result.error = "Blocked executable filename in .arcpkg: " + rel;
            return result;
        }
        const uint64_t sz = fs::file_size(it->path(), st_ec);
        if (st_ec || (opts.max_package_bytes > 0 &&
                      (sz > opts.max_package_bytes || walked_bytes > opts.max_package_bytes - sz))) {
            result.error = "ArcCreate package exceeded 2 GiB aggregate size limit";
            return result;
        }
        walked_bytes += sz;
        uint8_t head[4]{};
        const size_t hlen = read_file_head(it->path(), head, sizeof(head));
        if (has_blocked_binary_magic(head, hlen)) {
            result.error = "Blocked executable binary magic in .arcpkg: " + rel;
            return result;
        }
        files.emplace(rel, it->path());
    }
    if (walk_ec) {
        result.error = "Failed to scan extracted .arcpkg directory";
        return result;
    }

    auto idx_it = files.find("index.yml");
    if (idx_it == files.end()) {
        result.error = "Missing root index.yml in .arcpkg";
        return result;
    }

    SafeYamlLimits yaml_limits{};
    yaml_limits.max_bytes = opts.max_yaml_bytes;

    std::string index_yaml_text;
    if (!read_file_bounded(idx_it->second, opts.max_yaml_bytes, index_yaml_text, result.error)) {
        return result;
    }
    auto index_doc = parse_safe_yaml(index_yaml_text, &result.error, yaml_limits);
    if (!index_doc || !index_doc->is_arr()) {
        if (result.error.empty()) result.error = "ArcCreate index.yml must be a YAML sequence";
        return result;
    }

    std::vector<const YamlValue*> level_entries;
    std::vector<const YamlValue*> pack_entries;
    std::unordered_set<std::string> seen_identifiers;
    std::unordered_set<std::string> level_filter(opts.level_identifiers.begin(), opts.level_identifiers.end());
    bool has_character_entries = false;

    for (const auto& entry : *index_doc->as_arr()) {
        if (!entry.is_map()) {
            result.error = "ArcCreate index.yml item must be a mapping";
            return result;
        }
        const std::string identifier = yaml_text(&entry, "identifier");
        const std::string type = yaml_text(&entry, "type");
        if (trim_sv(identifier).empty() || identifier.size() > 256u ||
            !seen_identifiers.insert(identifier).second) {
            result.error = "ArcCreate index.yml has missing, oversized, or duplicate identifier";
            return result;
        }
        std::string dir_err;
        auto dir_prefix = normalize_dir_prefix(entry.find("directory"), dir_err);
        auto settings_rel = normalize_rel_path(yaml_text(&entry, "settingsFile"), dir_err);
        if (!dir_prefix || !settings_rel) {
            result.error = dir_err;
            return result;
        }
        if (!files.contains(*dir_prefix + *settings_rel)) {
            result.error = "ArcCreate settingsFile missing: " + (*dir_prefix + *settings_rel);
            return result;
        }
        if (type == "level") {
            if (!level_filter.empty() && !level_filter.contains(identifier)) {
                continue;
            }
            if (level_entries.size() >= opts.max_levels) {
                result.error = "ArcCreate package exceeds maximum level count";
                return result;
            }
            level_entries.push_back(&entry);
        } else if (type == "pack") {
            pack_entries.push_back(&entry);
        } else if (type == "character") {
            has_character_entries = true;
        } else {
            result.error = "Unsupported ArcCreate resource type: " + type;
            return result;
        }
    }

    if (level_entries.empty()) {
        result.error = "ArcCreate package contains no level entries";
        return result;
    }

    std::unordered_set<std::string> local_level_ids;
    std::unordered_set<std::string> used_song_ids;

    for (const YamlValue* level_entry : level_entries) {
        const std::string identifier = yaml_text(level_entry, "identifier");
        local_level_ids.insert(identifier);

        std::string lerr;
        auto dir_opt = normalize_dir_prefix(level_entry->find("directory"), lerr);
        auto set_opt = normalize_rel_path(yaml_text(level_entry, "settingsFile"), lerr);
        if (!dir_opt || !set_opt) {
            result.failures.push_back({identifier, lerr});
            continue;
        }
        const std::string& dir = *dir_opt;
        const std::string settings_full = dir + *set_opt;

        std::string proj_text;
        if (!read_file_bounded(files.at(settings_full), opts.max_yaml_bytes, proj_text, lerr)) {
            result.failures.push_back({identifier, lerr});
            continue;
        }
        auto project = parse_safe_yaml(proj_text, &lerr, yaml_limits);
        const YamlValue* charts_val = (project && project->is_map()) ? project->find("charts") : nullptr;
        if (!charts_val || !charts_val->is_arr() || charts_val->as_arr()->empty() ||
            charts_val->as_arr()->size() > 5u) {
            result.failures.push_back({identifier, lerr.empty() ? "ArcCreate level must contain 1..5 charts" : lerr});
            continue;
        }

        std::string song_id = sanitize_song_id(identifier);
        if (used_song_ids.contains(song_id)) {
            int suffix = 2;
            while (used_song_ids.contains(song_id + "_" + std::to_string(suffix))) ++suffix;
            song_id += "_" + std::to_string(suffix);
        }
        used_song_ids.insert(song_id);

        const fs::path song_dir = dest_root / path_from_utf8(song_id);
        fs::create_directories(song_dir / ".source", ec);
        if (ec) {
            result.failures.push_back({identifier, "Failed to create song output directory"});
            continue;
        }

        ArcCreateImportedLevel imported;
        imported.identifier = identifier;
        imported.song_id = song_id;
        imported.output_dir = path_to_generic_utf8(song_dir);
        if (has_character_entries) {
            imported.warnings.push_back("ArcCreate character definitions were not imported");
        }

        bool level_ok = true;
        std::unordered_set<int> used_slots;
        std::string base_audio_rel;
        std::string base_jacket_rel;
        std::unordered_set<std::string> used_paths;
        int32_t song_side = 0;
        std::string song_title = identifier;
        std::string song_artist = "Unknown";
        double song_bpm_base = 100.0;
        std::string song_bpm_text = "120";
        int32_t song_preview_start = 0;
        int32_t song_preview_end = 0;
        std::vector<std::string> diff_json_objects;

        const fs::path level_stage_dir = dir.empty() ? stage.path : (stage.path / path_from_utf8(dir.substr(0, dir.size() - 1)));

        for (const auto& chart : *charts_val->as_arr()) {
            if (!chart.is_map()) {
                lerr = "ArcCreate chart item is not a YAML mapping";
                level_ok = false;
                break;
            }
            auto chart_rel = normalize_rel_path(yaml_text(&chart, "chartPath"), lerr);
            auto audio_rel = normalize_rel_path(yaml_text(&chart, "audioPath"), lerr);
            auto jacket_rel = normalize_rel_path(yaml_text(&chart, "jacketPath"), lerr);
            if (!chart_rel || !audio_rel || !jacket_rel) { level_ok = false; break; }

            const int slot = resolve_difficulty_slot(chart, *chart_rel, used_slots, imported.warnings);
            if (slot < 0 || !used_slots.insert(slot).second) {
                lerr = "Duplicate or unavailable difficulty slot: " + *chart_rel;
                level_ok = false;
                break;
            }

            const std::string aff_full = dir + *chart_rel;
            const std::string audio_full = dir + *audio_rel;
            const std::string jacket_full = dir + *jacket_rel;
            if (!files.contains(aff_full) || !files.contains(audio_full) || !files.contains(jacket_full)) {
                lerr = "Missing chart, audio, or jacket referenced by: " + *chart_rel;
                level_ok = false;
                break;
            }
            used_paths.insert(aff_full);
            used_paths.insert(audio_full);
            used_paths.insert(jacket_full);

            // 1. Preserve original .source/<slot>.aff and lower runtime <slot>.aff via ArcCreateAffCompiler
            std::string src_aff;
            if (!read_file_bounded(files.at(aff_full), opts.max_aff_bytes, src_aff, lerr)) {
                level_ok = false;
                break;
            }
            const std::string stem = std::to_string(slot);
            if (!write_string_file(song_dir / ".source" / (stem + ".aff"), src_aff, lerr)) {
                level_ok = false;
                break;
            }
            AcAffParseOptions aff_opts;
            aff_opts.base_dir = path_to_generic_utf8(level_stage_dir);
            // Preserve only files actually resolved by the confined AFF parser.
            // A separate directory per difficulty avoids collisions with other charts.
            std::vector<AcProvenanceDep> resolved_deps;
            std::unordered_set<std::string> seen_dep_paths;
            aff_opts.resolve_file = [&](std::string_view relative) -> std::optional<std::string> {
                auto data = ArcCreateAffCompiler::read_song_file(aff_opts.base_dir, relative);
                if (data) {
                    const std::string dep_rel = ".source/" + stem + "/" + std::string(relative);
                    if (!write_string_file(song_dir / ".source" / stem / path_from_utf8(relative), *data, lerr)) {
                        level_ok = false;
                        return std::nullopt;
                    }
                    if (seen_dep_paths.insert(dep_rel).second) {
                        resolved_deps.push_back({dep_rel, fnv1a64_hex(*data)});
                    }
                }
                return data;
            };
            const AcAffCompileResult compiled_aff = ArcCreateAffCompiler::compile(src_aff, aff_opts);
            if (!compiled_aff.ok || !level_ok) {
                if (lerr.empty()) lerr = compiled_aff.error;
                level_ok = false;
                break;
            }
            for (const auto& w : compiled_aff.warnings) imported.warnings.push_back(w);
            if (!write_string_file(song_dir / (stem + ".aff"), compiled_aff.native_aff, lerr)) {
                level_ok = false;
                break;
            }

            // 2. Validate & copy audio (OGG/WAV)
            uint8_t head[16]{};
            size_t hlen = read_file_head(files.at(audio_full), head, sizeof(head));
            std::string audio_ext;
            if (!has_valid_audio_header(head, hlen, audio_ext)) {
                lerr = "Audio must be valid OGG or WAV container: " + *audio_rel;
                level_ok = false;
                break;
            }
            if (base_audio_rel.empty()) base_audio_rel = *audio_rel;
            const bool audio_override = (*audio_rel != base_audio_rel);
            const std::string staged_audio_name = (audio_override ? stem : "base") + audio_ext;
            if (!copy_file_checked(files.at(audio_full), song_dir / staged_audio_name, lerr)) {
                level_ok = false;
                break;
            }

            // 3. Validate & copy jacket (detect real PNG/JPEG magic, tolerate misleading filename extension)
            hlen = read_file_head(files.at(jacket_full), head, sizeof(head));
            const std::string jext = detect_image_ext(head, hlen);
            if (jext != ".jpg" && jext != ".png") {
                lerr = "Jacket must be a valid PNG or JPEG image: " + *jacket_rel;
                level_ok = false;
                break;
            }
            if (base_jacket_rel.empty()) base_jacket_rel = *jacket_rel;
            const bool jacket_override = (*jacket_rel != base_jacket_rel);
            const std::string staged_jacket_name = (jacket_override ? stem : "base") + jext;
            if (!copy_file_checked(files.at(jacket_full), song_dir / staged_jacket_name, lerr)) {
                level_ok = false;
                break;
            }

            // 4. Optional compiled <chart_stem>.sc.json
            ArcCreateDifficultyInfo dinfo{};
            dinfo.rating_class = slot;
            dinfo.audio_override = audio_override;
            dinfo.jacket_override = jacket_override;
            dinfo.aff_file = stem + ".aff";
            dinfo.audio_file = staged_audio_name;
            dinfo.jacket_file = staged_jacket_name;
            dinfo.source_chart_path = *chart_rel;
            dinfo.source_difficulty = yaml_text(&chart, "difficulty");
            dinfo.difficulty_label = extract_difficulty_label(dinfo.source_difficulty);
            dinfo.difficulty_color = normalize_difficulty_color(yaml_text(&chart, "difficultyColor"));

            if (to_lower_ascii(*chart_rel).ends_with(".aff")) {
                const std::string sc_rel = chart_rel->substr(0, chart_rel->size() - 4u) + ".sc.json";
                const std::string sc_full = dir + sc_rel;
                if (auto sc_it = files.find(sc_full); sc_it != files.end()) {
                    const uint64_t sc_sz = fs::file_size(sc_it->second, ec);
                    if (ec || sc_sz > opts.max_sc_json_bytes) {
                        lerr = "Compiled scenecontrol JSON exceeds size limit: " + sc_rel;
                        level_ok = false;
                        break;
                    }
                    const std::string out_sc = stem + ".sc.json";
                    if (!copy_file_checked(sc_it->second, song_dir / out_sc, lerr)) {
                        level_ok = false;
                        break;
                    }
                    dinfo.scenecontrol_json = out_sc;
                    imported.has_compiled_scenecontrol = true;
                    used_paths.insert(sc_full);
                    std::string sc_bytes;
                    if (read_file_bounded(sc_it->second, opts.max_sc_json_bytes, sc_bytes, lerr)) {
                        resolved_deps.push_back({out_sc, fnv1a64_hex(sc_bytes)});
                    }
                }
            }

            // 4b. Write structured provenance manifest (.source/<slot>.provenance.json)
            //     recording source classification, dependency hashes, and unified IR summary stats.
            {
                AcChartProvenance prov{};
                prov.chart_stem = stem;
                prov.origin = AcProvenanceOrigin::CompatExport;
                prov.source_aff_hash = fnv1a64_hex(src_aff);
                prov.exported_native_aff_hash = fnv1a64_hex(compiled_aff.native_aff);
                if (compiled_aff.document) {
                    prov.ir_content_fingerprint =
                        fnv1a64_hex(std::to_string(compiled_aff.document->content_fingerprint));
                    prov.ir_audio_offset = compiled_aff.document->audio_offset;
                    compute_ir_summary_stats(*compiled_aff.document,
                                             prov.ir_note_count,
                                             prov.ir_duration_ms,
                                             prov.ir_wide_arctap_count,
                                             prov.ir_timing_group_count);
                }
                prov.dependencies = std::move(resolved_deps);
                const std::string prov_rel = ".source/" + stem + ".provenance.json";
                if (!write_string_file(song_dir / ".source" / (stem + ".provenance.json"),
                                       serialize_provenance_json(prov), lerr)) {
                    level_ok = false;
                    break;
                }
                dinfo.provenance_file = prov_rel;
                dinfo.ir_note_count = prov.ir_note_count;
                dinfo.ir_duration_ms = prov.ir_duration_ms;
                dinfo.ir_wide_arctap_count = prov.ir_wide_arctap_count;
                dinfo.ir_timing_group_count = prov.ir_timing_group_count;
            }

            // 5. Optional custom backgroundPath
            const std::string bg_raw = yaml_text(&chart, "backgroundPath");
            if (!bg_raw.empty()) {
                auto bg_rel = normalize_rel_path(bg_raw, lerr);
                if (!bg_rel) { level_ok = false; break; }
                const std::string bg_full = dir + *bg_rel;
                if (!files.contains(bg_full)) {
                    lerr = "Missing backgroundPath file: " + *bg_rel;
                    level_ok = false;
                    break;
                }
                hlen = read_file_head(files.at(bg_full), head, sizeof(head));
                const std::string bext = detect_image_ext(head, hlen);
                if (bext != ".jpg" && bext != ".png") {
                    lerr = "Background image must be a valid PNG or JPEG image: " + *bg_rel;
                    level_ok = false;
                    break;
                }
                dinfo.background_name = "arccreate_bg_" + stem;
                dinfo.background_file = dinfo.background_name + bext;
                if (!copy_file_checked(files.at(bg_full), song_dir / dinfo.background_file, lerr)) {
                    level_ok = false;
                    break;
                }
                used_paths.insert(bg_full);
            }

            // 6. Optional per-difficulty videoPath (MP4 / WebM container magic check)
            const std::string vid_raw = yaml_text(&chart, "videoPath");
            if (!vid_raw.empty()) {
                auto vid_rel = normalize_rel_path(vid_raw, lerr);
                if (!vid_rel) { level_ok = false; break; }
                const std::string vext = path_extension_lower(*vid_rel);
                if (vext != ".mp4" && vext != ".webm") {
                    lerr = "Background video must be MP4 or WebM: " + *vid_rel;
                    level_ok = false;
                    break;
                }
                const std::string vid_full = dir + *vid_rel;
                if (!files.contains(vid_full)) {
                    lerr = "Missing videoPath file: " + *vid_rel;
                    level_ok = false;
                    break;
                }
                hlen = read_file_head(files.at(vid_full), head, sizeof(head));
                const bool valid_vid = (vext == ".mp4") ? has_valid_mp4_header(head, hlen)
                                                        : has_valid_webm_header(head, hlen);
                if (!valid_vid) {
                    lerr = "Invalid MP4/WebM container magic in videoPath: " + *vid_rel;
                    level_ok = false;
                    break;
                }
                dinfo.video_file = stem + vext;
                if (!copy_file_checked(files.at(vid_full), song_dir / dinfo.video_file, lerr)) {
                    level_ok = false;
                    break;
                }
                if (vext == ".webm") {
                    imported.warnings.push_back(
                        "WebM background video (" + dinfo.video_file +
                        ") imported: supported on Android, but iOS AVPlayer requires MP4/H.264 transcoding");
                }
                used_paths.insert(vid_full);
            }

            // 7. Rating, BPM, colors.arc/arcLow & skin.side
            const std::string cc_raw = yaml_text(&chart, "chartConstant", "");
            double constant = 0.0;
            bool has_const = false;
            if (!cc_raw.empty()) {
                if (!parse_double_strict(cc_raw, constant) || constant < 0.0) {
                    lerr = "Invalid chartConstant in chart: " + *chart_rel;
                    level_ok = false;
                    break;
                }
                has_const = true;
            }
            // ArcCreate Values.BaseBpm defaults to 100 when baseBpm is omitted in arcproj.
            double bpm_val = 100.0;
            if (!parse_double_strict(yaml_text(&chart, "baseBpm", "100"), bpm_val) ||
                bpm_val <= 0.0 || bpm_val > 100000.0) {
                lerr = "Invalid baseBpm in chart: " + *chart_rel;
                level_ok = false;
                break;
            }
            const bool outside_display = (has_const && constant >= 1000.0);
            const double display_const = outside_display ? 1.0 : constant;
            // Missing chartConstant (e.g. authored difficulty "Beyond ?"): keep rating 0 -> displayed as "?".
            dinfo.rating = has_const ? static_cast<int32_t>(std::floor(display_const)) : 0;
            dinfo.rating_plus = (has_const && dinfo.rating >= 7 && (display_const - dinfo.rating) >= 0.69999);
            (void)parse_trailing_rating(dinfo.source_difficulty, dinfo.rating, dinfo.rating_plus);
            if (outside_display) {
                imported.warnings.push_back("chartConstant " + yaml_text(&chart, "chartConstant") +
                                            " exceeded display range; preserved as metadata");
            }

            if (const YamlValue* colors = chart.find("colors"); colors && colors->is_map()) {
                const YamlValue* high = colors->find("arc");
                const YamlValue* low = colors->find("arcLow");
                if (high && low && high->is_arr() && low->is_arr()) {
                    const size_t n = std::min<size_t>({high->as_arr()->size(), low->as_arr()->size(), 4096u});
                    bool translucent = false;
                    std::vector<uint8_t> alphas;
                    alphas.reserve(n * 2u);
                    dinfo.arc_palette_rgb.reserve(n * 2u);
                    for (size_t i = 0; i < n; ++i) {
                        for (const YamlValue* cv : {&(*high->as_arr())[i], &(*low->as_arr())[i]}) {
                            uint32_t argb = 0xFF000000u;
                            if (!parse_hex_argb(cv->as_str(), argb)) {
                                imported.warnings.push_back("Invalid ArcCreate arc color; defaulted to black");
                            }
                            dinfo.arc_palette_rgb.push_back(argb & 0xFFFFFFu);
                            const uint8_t a = static_cast<uint8_t>((argb >> 24) & 0xFFu);
                            alphas.push_back(a);
                            if (a != 255u) translucent = true;
                        }
                    }
                    if (translucent) dinfo.arc_palette_alpha = std::move(alphas);
                }
            }

            int32_t diff_side = 0;
            if (const YamlValue* skin = chart.find("skin"); skin && skin->is_map()) {
                const std::string side_s = to_lower_ascii(yaml_text(skin, "side"));
                if (side_s == "conflict" || side_s == "dark") diff_side = 1;
                else if (!side_s.empty() && side_s != "light") diff_side = -1;
            }
            dinfo.side = (diff_side >= 0) ? diff_side : song_side;

            const std::string title = yaml_text(&chart, "title", identifier);
            const std::string artist = yaml_text(&chart, "composer", "Unknown");
            const std::string bpm_text = yaml_text(&chart, "bpmText", yaml_text(&chart, "baseBpm", "100"));

            if (imported.difficulties.empty()) {
                song_title = title;
                song_artist = artist;
                song_bpm_base = bpm_val;
                song_bpm_text = bpm_text;
                if (diff_side >= 0) song_side = diff_side;
                double ps = 0.0, pe = 0.0;
                if (parse_double_strict(yaml_text(&chart, "previewStart", "0"), ps)) {
                    song_preview_start = std::max<int32_t>(0, static_cast<int32_t>(ps));
                }
                if (parse_double_strict(yaml_text(&chart, "previewEnd", "0"), pe)) {
                    song_preview_end = std::max<int32_t>(0, static_cast<int32_t>(pe));
                }
            }

            // Serialize difficulty JSON object
            std::string dj = "{";
            dj += "\"ratingClass\":" + std::to_string(dinfo.rating_class);
            dj += ",\"rating\":" + std::to_string(dinfo.rating);
            dj += ",\"ratingPlus\":" + std::string(dinfo.rating_plus ? "true" : "false");
            dj += ",\"audioOverride\":" + std::string(dinfo.audio_override ? "true" : "false");
            dj += ",\"jacketOverride\":" + std::string(dinfo.jacket_override ? "true" : "false");
            dj += ",\"chartDesigner\":"; append_json_escaped(dj, yaml_text(&chart, "charter"));
            dj += ",\"jacketDesigner\":"; append_json_escaped(dj, yaml_text(&chart, "illustrator"));
            dj += ",\"artist\":"; append_json_escaped(dj, artist);
            dj += ",\"bpm_base\":"; append_json_number(dj, bpm_val);
            dj += ",\"bpm\":"; append_json_escaped(dj, bpm_text);
            dj += ",\"title_localized\":{\"en\":"; append_json_escaped(dj, title); dj += "}";
            if (!dinfo.background_name.empty()) {
                dj += ",\"bg\":"; append_json_escaped(dj, dinfo.background_name);
            }
            if (!dinfo.scenecontrol_json.empty()) {
                dj += ",\"ark_scenecontrol\":"; append_json_escaped(dj, dinfo.scenecontrol_json);
            }
            if (!dinfo.video_file.empty()) {
                dj += ",\"ark_video\":"; append_json_escaped(dj, dinfo.video_file);
            }
            if (!dinfo.arc_palette_rgb.empty()) {
                dj += ",\"ark_arc_palette\":[";
                for (size_t i = 0; i < dinfo.arc_palette_rgb.size(); ++i) {
                    if (i > 0) dj.push_back(',');
                    dj += std::to_string(dinfo.arc_palette_rgb[i]);
                }
                dj.push_back(']');
                if (!dinfo.arc_palette_alpha.empty()) {
                    dj += ",\"ark_arc_palette_alpha\":[";
                    for (size_t i = 0; i < dinfo.arc_palette_alpha.size(); ++i) {
                        if (i > 0) dj.push_back(',');
                        dj += std::to_string(dinfo.arc_palette_alpha[i]);
                    }
                    dj.push_back(']');
                }
            }
            dj += ",\"ark_aff_file\":"; append_json_escaped(dj, dinfo.aff_file);
            dj += ",\"ark_audio_file\":"; append_json_escaped(dj, dinfo.audio_file);
            dj += ",\"ark_jacket_file\":"; append_json_escaped(dj, dinfo.jacket_file);
            if (!dinfo.background_file.empty()) {
                dj += ",\"ark_background_file\":"; append_json_escaped(dj, dinfo.background_file);
            }
            if (!dinfo.difficulty_label.empty()) {
                dj += ",\"ark_difficulty_label\":"; append_json_escaped(dj, dinfo.difficulty_label);
            }
            if (!dinfo.difficulty_color.empty()) {
                dj += ",\"ark_difficulty_color\":"; append_json_escaped(dj, dinfo.difficulty_color);
            }
            dj += ",\"ark_diff_side\":" + std::to_string(dinfo.side);
            dj += ",\"ark_source_chart\":"; append_json_escaped(dj, dinfo.source_chart_path);
            dj += ",\"ark_source_difficulty\":"; append_json_escaped(dj, dinfo.source_difficulty);
            dj.push_back('}');
            diff_json_objects.push_back(std::move(dj));
            imported.difficulties.push_back(std::move(dinfo));
        }

        if (!level_ok) {
            fs::remove_all(song_dir, ec);
            result.failures.push_back({identifier, lerr});
            continue;
        }

        // Preserve ALL Scenecontrol/ assets (images, fonts, Lua scripts, compiled .sc.json) + custom WAVs
        const std::string sc_prefix_lower = to_lower_ascii(dir + "Scenecontrol/");
        for (const auto& [path, full_src] : files) {
            if (!path.starts_with(dir)) continue;
            const std::string path_lower = to_lower_ascii(path);
            if (path_lower.starts_with(sc_prefix_lower) && path.size() > sc_prefix_lower.size()) {
                const std::string rel_sc = path.substr(dir.size());
                if (path_lower.ends_with(".lua")) imported.has_lua_scenecontrol = true;
                if (!copy_file_checked(full_src, song_dir / path_from_utf8(rel_sc), lerr)) {
                    level_ok = false;
                    break;
                }
                used_paths.insert(path);
            } else if (!used_paths.contains(path) && path_lower.ends_with(".wav")) {
                const std::string base = to_lower_ascii(path_basename(path));
                if (is_safe_wav_basename(base)) {
                    if (!copy_file_checked(full_src, song_dir / path_from_utf8(base), lerr)) {
                        level_ok = false;
                        break;
                    }
                    used_paths.insert(path);
                }
            }
        }

        if (!level_ok) {
            fs::remove_all(song_dir, ec);
            result.failures.push_back({identifier, lerr});
            continue;
        }

        // Preserve original level source tree inside arccreate-source.zip via host create_zip_secure
        if (opts.write_source_archive && zip_ops.create_zip_secure) {
            ScopedTempDir src_stage{song_dir / ".src_pack_stage"};
            fs::create_directories(src_stage.path, ec);
            for (const auto& [path, full_src] : files) {
                const bool is_root_idx = (path == "index.yml");
                if (!is_root_idx && !path.starts_with(dir)) continue;
                const std::string rel = is_root_idx ? std::string("index.yml") : path.substr(dir.size());
                if (!is_root_idx && rel == "index.yml") continue;
                if (!copy_file_checked(full_src, src_stage.path / path_from_utf8(rel), lerr)) {
                    level_ok = false;
                    break;
                }
            }
            if (level_ok) {
                const fs::path src_zip = song_dir / "arccreate-source.zip";
                uint32_t wf = 0;
                uint64_t wb = 0;
                if (!zip_ops.create_zip_secure(path_to_generic_utf8(src_stage.path), path_to_generic_utf8(src_zip), wf, wb, lerr)) {
                    level_ok = false;
                } else {
                    imported.source_archive_path = path_to_generic_utf8(src_zip);
                }
            }
            if (!level_ok) {
                fs::remove_all(song_dir, ec);
                result.failures.push_back({identifier, lerr});
                continue;
            }
        }

        // Serialize songlist JSON
        std::string sj = "{";
        sj += "\"id\":"; append_json_escaped(sj, song_id);
        sj += ",\"title_localized\":{\"en\":"; append_json_escaped(sj, song_title); sj += "}";
        sj += ",\"artist\":"; append_json_escaped(sj, song_artist);
        sj += ",\"bpm\":"; append_json_escaped(sj, song_bpm_text);
        sj += ",\"bpm_base\":"; append_json_number(sj, song_bpm_base);
        sj += ",\"side\":" + std::to_string(song_side);
        sj += ",\"audioPreview\":" + std::to_string(song_preview_start);
        sj += ",\"audioPreviewEnd\":" + std::to_string(song_preview_end);
        sj += ",\"difficulties\":[";
        for (size_t i = 0; i < diff_json_objects.size(); ++i) {
            if (i > 0) sj.push_back(',');
            sj += diff_json_objects[i];
        }
        sj += "]";
        sj += ",\"ark_source_format\":\"ArcCreate\"";
        sj += ",\"ark_source_identifier\":"; append_json_escaped(sj, identifier);
        sj += ",\"ark_has_lua_scenecontrol\":" + std::string(imported.has_lua_scenecontrol ? "true" : "false");
        sj += ",\"ark_has_compiled_scenecontrol\":" + std::string(imported.has_compiled_scenecontrol ? "true" : "false");
        sj += ",\"sourceCompatibilityWarnings\":[";
        for (size_t i = 0; i < imported.warnings.size(); ++i) {
            if (i > 0) sj.push_back(',');
            append_json_escaped(sj, imported.warnings[i]);
        }
        sj += "]}";

        imported.title = song_title;
        imported.songlist_json = std::move(sj);
        if (!write_string_file(song_dir / "songlist", imported.songlist_json, lerr)) {
            fs::remove_all(song_dir, ec);
            result.failures.push_back({identifier, lerr});
            continue;
        }
        result.levels.push_back(std::move(imported));
    }

    // Parse optional type: pack entries
    for (const YamlValue* pack_entry : pack_entries) {
        const std::string identifier = yaml_text(pack_entry, "identifier");
        std::string perr;
        auto dir_opt = normalize_dir_prefix(pack_entry->find("directory"), perr);
        auto set_opt = normalize_rel_path(yaml_text(pack_entry, "settingsFile"), perr);
        if (!dir_opt || !set_opt) {
            result.failures.push_back({identifier, perr});
            continue;
        }
        std::string pack_yaml_text;
        if (!read_file_bounded(files.at(*dir_opt + *set_opt), opts.max_yaml_bytes, pack_yaml_text, perr)) {
            result.failures.push_back({identifier, perr});
            continue;
        }
        auto pdoc = parse_safe_yaml(pack_yaml_text, &perr, yaml_limits);
        if (!pdoc || !pdoc->is_map()) {
            result.failures.push_back({identifier, perr.empty() ? "Invalid ArcCreate pack YAML" : perr});
            continue;
        }
        const std::string pack_name = yaml_text(&*pdoc, "packName");
        auto img_rel = normalize_rel_path(yaml_text(&*pdoc, "imagePath"), perr);
        const YamlValue* members_val = pdoc->find("levelIdentifiers");
        if (trim_sv(pack_name).empty() || !img_rel || !members_val || !members_val->is_arr() ||
            members_val->as_arr()->empty() || members_val->as_arr()->size() > 4096u) {
            result.failures.push_back({identifier, "Invalid ArcCreate pack metadata"});
            continue;
        }
        const std::string img_full = *dir_opt + *img_rel;
        if (!files.contains(img_full)) {
            result.failures.push_back({identifier, "Missing pack cover image: " + *img_rel});
            continue;
        }
        ArcCreateImportedPack pack;
        pack.identifier = identifier;
        pack.pack_name = pack_name;
        for (const auto& m : *members_val->as_arr()) {
            const std::string mid = m.as_str();
            if (!mid.empty() && local_level_ids.contains(mid)) pack.member_level_ids.push_back(mid);
        }
        const std::string pext = path_extension_lower(*img_rel);
        const fs::path cover_dst = dest_root / ("pack_" + sanitize_song_id(identifier) + (pext.empty() ? ".png" : pext));
        if (!copy_file_checked(files.at(img_full), cover_dst, perr)) {
            result.failures.push_back({identifier, perr});
            continue;
        }
        pack.cover_path = path_to_generic_utf8(cover_dst);
        result.packs.push_back(std::move(pack));
    }

    result.ok = !result.levels.empty();
    if (!result.ok && result.error.empty() && !result.failures.empty()) {
        result.error = result.failures.front().reason;
    }
    return result;
}

std::string build_arcpkg_manifest_json(const ArcCreateImportResult& res) {
    std::unordered_map<std::string, std::string> song_by_identifier;
    for (const auto& lv : res.levels) song_by_identifier[lv.identifier] = lv.song_id;

    std::string out;
    out.reserve(4096u * std::max<size_t>(1u, res.levels.size()));
    out += "{";
    out += std::string("\"ok\":") + (res.ok ? "true" : "false");
    out += ",\"error\":";
    append_json_escaped(out, res.error);

    out += ",\"levels\":[";
    for (size_t i = 0; i < res.levels.size(); ++i) {
        const auto& lv = res.levels[i];
        if (i > 0) out.push_back(',');
        out += "{\"identifier\":";
        append_json_escaped(out, lv.identifier);
        out += ",\"song_id\":";
        append_json_escaped(out, lv.song_id);
        out += ",\"output_dir\":";
        append_json_escaped(out, lv.output_dir);
        out += ",\"title\":";
        append_json_escaped(out, lv.title);
        out += ",\"songlist\":";
        out += lv.songlist_json.empty() ? "{}" : lv.songlist_json;
        out += ",\"has_compiled_scenecontrol\":";
        out += lv.has_compiled_scenecontrol ? "true" : "false";
        out += ",\"has_lua_scenecontrol\":";
        out += lv.has_lua_scenecontrol ? "true" : "false";
        out += ",\"warnings\":[";
        for (size_t w = 0; w < lv.warnings.size(); ++w) {
            if (w > 0) out.push_back(',');
            append_json_escaped(out, lv.warnings[w]);
        }
        out += "],\"difficulties\":[";
        for (size_t j = 0; j < lv.difficulties.size(); ++j) {
            const auto& d = lv.difficulties[j];
            if (j > 0) out.push_back(',');
            out += "{\"rating_class\":" + std::to_string(d.rating_class);
            out += ",\"rating\":" + std::to_string(d.rating);
            out += ",\"rating_plus\":";
            out += d.rating_plus ? "true" : "false";
            out += ",\"audio_override\":";
            out += d.audio_override ? "true" : "false";
            out += ",\"jacket_override\":";
            out += d.jacket_override ? "true" : "false";
            out += ",\"aff_file\":";
            append_json_escaped(out, d.aff_file);
            out += ",\"audio_file\":";
            append_json_escaped(out, d.audio_file);
            out += ",\"jacket_file\":";
            append_json_escaped(out, d.jacket_file);
            out += ",\"background_file\":";
            append_json_escaped(out, d.background_file);
            out += ",\"video_file\":";
            append_json_escaped(out, d.video_file);
            out += ",\"scenecontrol_json\":";
            append_json_escaped(out, d.scenecontrol_json);
            out += ",\"source_difficulty\":";
            append_json_escaped(out, d.source_difficulty);
            out += ",\"difficulty_label\":";
            append_json_escaped(out, d.difficulty_label);
            out += ",\"difficulty_color\":";
            append_json_escaped(out, d.difficulty_color);
            out += ",\"side\":" + std::to_string(d.side);
            out += ",\"provenance_file\":";
            append_json_escaped(out, d.provenance_file);
            out += ",\"ir_note_count\":" + std::to_string(d.ir_note_count);
            out += ",\"ir_duration_ms\":" + std::to_string(d.ir_duration_ms);
            out += ",\"ir_wide_arctap_count\":" + std::to_string(d.ir_wide_arctap_count);
            out += ",\"ir_timing_group_count\":" + std::to_string(d.ir_timing_group_count);
            out.push_back('}');
        }
        out += "]}";
    }
    out += "],\"packs\":[";
    for (size_t i = 0; i < res.packs.size(); ++i) {
        const auto& p = res.packs[i];
        if (i > 0) out.push_back(',');
        out += "{\"identifier\":";
        append_json_escaped(out, p.identifier);
        out += ",\"pack_name\":";
        append_json_escaped(out, p.pack_name);
        out += ",\"cover_path\":";
        append_json_escaped(out, p.cover_path);
        out += ",\"member_identifiers\":[";
        for (size_t m = 0; m < p.member_level_ids.size(); ++m) {
            if (m > 0) out.push_back(',');
            append_json_escaped(out, p.member_level_ids[m]);
        }
        out += "],\"member_song_ids\":[";
        bool first_sid = true;
        for (const auto& mid : p.member_level_ids) {
            auto it = song_by_identifier.find(mid);
            if (it == song_by_identifier.end()) continue;
            if (!first_sid) out.push_back(',');
            first_sid = false;
            append_json_escaped(out, it->second);
        }
        out += "]}";
    }
    out += "],\"failures\":[";
    for (size_t i = 0; i < res.failures.size(); ++i) {
        if (i > 0) out.push_back(',');
        out += "{\"identifier\":";
        append_json_escaped(out, res.failures[i].identifier);
        out += ",\"reason\":";
        append_json_escaped(out, res.failures[i].reason);
        out.push_back('}');
    }
    out += "]}";
    return out;
}

} // namespace ark_scenecontrol_ext
