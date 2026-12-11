#include "net_service/net_service.hpp"
#include "ark/core/http_host.hpp"
#include "host/generated/ark_net_api.generated.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>

#include "ark/core/crypto.hpp"
#include "ark/core/fs_utf8.hpp"
#include "ark/core/signature_resolver.hpp"
#include "ark/core/trampoline_slot_pool.hpp"
#include "cocos312/game_string.hpp"
#include "data/atomic_document_store.hpp"
#include "game/targets.hpp"
#include "game/views.hpp"
#include "registry_service/registry_port.hpp"
#include "storage_service/mod_storage_port.hpp"

namespace ark::runtime {
namespace {

constexpr size_t kMaxRequests = 64;
constexpr size_t kMaxRequestsPerMod = 16;
constexpr size_t kMaxMocksPerMod = 16;
constexpr size_t kMaxDiagnosticsPerMod = 64;
constexpr size_t kMaxHeaders = 64;
constexpr size_t kMaxHeaderBytes = 8192;

const char* http_method_name(int32_t req_type) noexcept {
    switch (req_type) {
        case 0: return "GET";
        case 1: return "POST";
        case 2: return "PUT";
        case 3: return "DELETE";
        default: return "UNKNOWN";
    }
}

bool is_supported_method(std::string_view m) noexcept {
    return m == "GET" || m == "POST" || m == "PUT" ||
           m == "DELETE" || m == "PATCH" || m == "HEAD";
}

bool equals_ascii_ci(std::string_view a, std::string_view b) noexcept {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        const unsigned char ca = static_cast<unsigned char>(a[i]);
        const unsigned char cb = static_cast<unsigned char>(b[i]);
        const char la = (ca >= 'A' && ca <= 'Z') ? static_cast<char>(ca - 'A' + 'a') : static_cast<char>(ca);
        const char lb = (cb >= 'A' && cb <= 'Z') ? static_cast<char>(cb - 'A' + 'a') : static_cast<char>(cb);
        if (la != lb) return false;
    }
    return true;
}

void copy_cstr_buf(char* dst, size_t cap, std::string_view src) noexcept {
    if (!dst || cap == 0) return;
    const size_t n = std::min(src.size(), cap - 1);
    if (n > 0) std::memcpy(dst, src.data(), n);
    dst[n] = '\0';
}

bool parse_ipv4_octets(std::string_view host, uint8_t out[4]) noexcept {
    size_t pos = 0;
    for (int i = 0; i < 4; ++i) {
        const size_t dot = (i < 3) ? host.find('.', pos) : std::string_view::npos;
        if (i < 3 && dot == std::string_view::npos) return false;
        const std::string_view seg = (dot == std::string_view::npos)
                                         ? host.substr(pos)
                                         : host.substr(pos, dot - pos);
        if (seg.empty() || seg.size() > 3 || (seg.size() > 1 && seg.front() == '0')) return false;
        unsigned val = 0;
        const auto res = std::from_chars(seg.data(), seg.data() + seg.size(), val);
        if (res.ec != std::errc{} || res.ptr != seg.data() + seg.size() || val > 255u) {
            return false;
        }
        out[i] = static_cast<uint8_t>(val);
        pos = dot + 1;
    }
    return true;
}

bool parse_ipv6_address(std::string_view folded, uint16_t (&parts)[8]) noexcept {
    if (folded.size() < 2 || !folded.starts_with('[') || !folded.ends_with(']')) return false;
    folded.remove_prefix(1);
    folded.remove_suffix(1);
    unsigned count = 0;
    int compression = -1;
    if (folded.starts_with("::")) {
        compression = 0;
        folded.remove_prefix(2);
    }
    while (!folded.empty()) {
        if (count >= 8) return false;
        const auto separator = folded.find(':');
        const auto group = folded.substr(0, separator);
        if (group.empty()) return false;
        if (group.find('.') != std::string_view::npos) {
            uint8_t ipv4[4]{};
            if (separator != std::string_view::npos || count > 6 || !parse_ipv4_octets(group, ipv4)) return false;
            parts[count++] = static_cast<uint16_t>((ipv4[0] << 8) | ipv4[1]);
            parts[count++] = static_cast<uint16_t>((ipv4[2] << 8) | ipv4[3]);
            break;
        }
        if (group.size() > 4) return false;
        const auto result = std::from_chars(group.data(), group.data() + group.size(), parts[count++], 16);
        if (result.ec != std::errc{} || result.ptr != group.data() + group.size()) return false;
        if (separator == std::string_view::npos) break;
        folded.remove_prefix(separator + 1);
        if (folded.starts_with(':')) {
            if (compression >= 0) return false;
            compression = static_cast<int>(count);
            folded.remove_prefix(1);
        } else if (folded.empty()) {
            return false;
        }
    }
    if (compression < 0) return count == 8;
    if (count == 8) return false;
    const auto index = static_cast<unsigned>(compression);
    std::move_backward(parts + index, parts + count, parts + 8);
    std::fill(parts + index, parts + index + (8 - count), 0);
    return true;
}

bool is_local_ipv4(const uint8_t (&ip)[4]) noexcept {
    if (ip[0] == 0) return true;
    if (ip[0] == 127) return true;                            // 127.0.0.0/8 loopback
    if (ip[0] == 10) return true;                             // 10.0.0.0/8 RFC 1918
    if (ip[0] == 172 && ip[1] >= 16 && ip[1] <= 31) return true; // 172.16.0.0/12 RFC 1918
    if (ip[0] == 192 && ip[1] == 168) return true;            // 192.168.0.0/16 RFC 1918
    if (ip[0] == 169 && ip[1] == 254) return true;
    return false;
}

bool is_private_or_loopback_host(std::string_view host) noexcept {
    host = core::normalize_dns_host(host);
    if (equals_ascii_ci(host, "localhost")) return true;
    uint8_t ip[4]{};
    if (parse_ipv4_octets(host, ip)) return is_local_ipv4(ip);

    uint16_t address[8]{};
    if (!parse_ipv6_address(host, address)) return false;
    if ((address[0] & 0xfe00u) == 0xfc00u || (address[0] & 0xffc0u) == 0xfe80u) return true;
    if (std::any_of(address, address + 5, [](auto group) { return group != 0; })) return false;
    if (address[5] == 0 && address[6] == 0 && address[7] <= 1) return true;
    if (address[5] != 0xffffu) return false;
    const uint8_t mapped[4]{static_cast<uint8_t>(address[6] >> 8), static_cast<uint8_t>(address[6]),
                            static_cast<uint8_t>(address[7] >> 8), static_cast<uint8_t>(address[7])};
    return is_local_ipv4(mapped);
}

bool valid_host_token(std::string_view host) noexcept {
    host = core::normalize_dns_host(host);
    if (host.empty() || host.size() > 253) return false;
    if (host.front() == '[' && host.back() == ']') {
        uint16_t address[8]{};
        return parse_ipv6_address(host, address);
    }
    const auto last_dot = host.find_last_of('.');
    const auto last_label = host.substr(last_dot == std::string_view::npos ? 0 : last_dot + 1);
    const bool hex_literal = (last_label.starts_with("0x") || last_label.starts_with("0X")) &&
        std::all_of(last_label.begin() + 2, last_label.end(), [](char ch) {
            return (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f') || (ch >= 'A' && ch <= 'F');
        });
    if (!last_label.empty() && (std::all_of(last_label.begin(), last_label.end(), [](char ch) {
            return ch >= '0' && ch <= '9';
        }) || hex_literal)) {
        uint8_t ipv4[4]{};
        return parse_ipv4_octets(host, ipv4);
    }
    if (host.starts_with('.') || host.find("..") != std::string_view::npos) return false;
    for (const char ch : host) {
        if (!((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
              (ch >= '0' && ch <= '9') || ch == '-' || ch == '.')) {
            return false;
        }
    }
    return true;
}

bool split_authority(std::string_view authority, std::string_view& out_host, std::string_view& out_port) noexcept {
    if (authority.empty()) return false;
    if (authority.find('@') != std::string_view::npos) return false;
    if (authority.front() == '[') {
        const size_t close = authority.find(']');
        if (close == std::string_view::npos) return false;
        out_host = authority.substr(0, close + 1);
        if (close + 1 == authority.size()) {
            out_port = {};
            return true;
        }
        if (authority[close + 1] != ':') return false;
        out_port = authority.substr(close + 2);
        return !out_port.empty();
    }
    const size_t colon = authority.find(':');
    if (colon == std::string_view::npos) {
        out_host = authority;
        out_port = {};
        return true;
    }
    if (authority.find(':', colon + 1) != std::string_view::npos) return false;
    out_host = authority.substr(0, colon);
    out_port = authority.substr(colon + 1);
    return !out_port.empty();
}

bool valid_port(std::string_view port) noexcept {
    if (port.empty()) return true;
    unsigned number = 0;
    const auto result = std::from_chars(port.data(), port.data() + port.size(), number);
    return result.ec == std::errc{} && result.ptr == port.data() + port.size() &&
           number >= 1 && number <= 65535;
}

bool valid_path(std::string_view path, bool allow_percent_encoding) noexcept {
    if (path.empty() || path.size() > 2048 || path.front() != '/' || path.starts_with("//")) return false;
    const size_t query = path.find('?');
    const auto pathname = path.substr(0, query);
    for (const char ch : path) {
        if (ch <= ' ' || ch > '~' || ch == '#' || ch == '\\') return false;
    }
    if (!allow_percent_encoding && pathname.find('%') != std::string_view::npos) return false;
    size_t offset = 1;
    while (offset <= pathname.size()) {
        const size_t slash = pathname.find('/', offset);
        const auto segment = pathname.substr(offset, slash == std::string_view::npos ? slash : slash - offset);
        if (segment == "." || segment == ".." || segment.find(';') != std::string_view::npos) return false;
        if (slash == std::string_view::npos) break;
        offset = slash + 1;
    }
    return true;
}

bool valid_headers(const std::vector<std::pair<std::string, std::string>>& headers) noexcept {
    if (headers.size() > kMaxHeaders) return false;
    for (const auto& [k, v] : headers) {
        if (k.empty() || k.size() > 256 || v.size() > kMaxHeaderBytes) return false;
        for (unsigned char c : k) {
            if (c <= 0x20u || c >= 0x7Fu || c == ':') return false;
        }
        for (unsigned char c : v) {
            if (c == '\r' || c == '\n' || c == '\0') return false;
        }
    }
    return true;
}

bool valid_request(const NetRequest& request) noexcept {
    if (!is_supported_method(request.method)) return false;
    if (request.body.size() > NetService::kMaxBodyBytes) return false;
    if ((request.method == "GET" || request.method == "HEAD") && !request.body.empty()) return false;
    if (!valid_headers(request.headers)) return false;
    if (!request.url.empty()) {
        return NetService::is_valid_dynamic_url(request.url) && !NetService::is_official_url(request.url);
    }
    return is_valid_registry_local_name(request.endpoint) && valid_path(request.path, true);
}

std::string normalize_prefix(std::string_view url) {
    std::string out(url);
    while (out.ends_with('/')) out.pop_back();
    return out;
}

std::string extract_host_lowercase(std::string_view url) {
    std::string_view rest = url;
    if (const size_t scheme = url.find("://"); scheme != std::string_view::npos) {
        rest = url.substr(scheme + 3);
    }
    auto authority = rest.substr(0, rest.find_first_of("/?#"));
    if (const size_t at = authority.rfind('@'); at != std::string_view::npos) {
        authority = authority.substr(at + 1);
    }
    std::string_view host_raw;
    if (!authority.empty() && authority.front() == '[') {
        const size_t close = authority.find(']');
        host_raw = (close == std::string_view::npos) ? authority : authority.substr(0, close + 1);
    } else {
        host_raw = authority.substr(0, authority.find(':'));
    }
    host_raw = core::normalize_dns_host(host_raw);
    std::string out;
    out.reserve(host_raw.size());
    for (unsigned char c : host_raw) {
        out.push_back((c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : static_cast<char>(c));
    }
    return out;
}

bool is_official_lowiro_host(std::string_view host) noexcept {
    return core::is_official_http_host(host);
}

bool is_official_api_host(std::string_view host) noexcept {
    constexpr std::string_view kSuffix = ".lowiro.com";
    if (!host.ends_with(kSuffix)) return false;
    const auto sub = host.substr(0, host.size() - kSuffix.size());
    return sub == "arcapi" || sub.starts_with("arcapi-");
}

bool is_official_auth_host(std::string_view host) noexcept {
    constexpr std::string_view kSuffix = ".lowiro.com";
    if (!host.ends_with(kSuffix)) return false;
    const auto sub = host.substr(0, host.size() - kSuffix.size());
    return sub == "auth" || sub.starts_with("auth-");
}

bool is_reserved_rest_endpoint_segment(std::string_view seg) noexcept {
    static constexpr std::string_view kBusinessSegments[] = {
        "score", "scores", "songs", "packs", "world", "friend", "friends",
        "users", "oauth", "serve", "games", "purchase", "present", "course",
        "aggregate", "account", "character", "multiplayer", "download",
        "bundle", "profile", "login", "token", "health", "status", "assets",
        "charts", "leaderboard", "ranking", "events", "items", "store",
        "files", "media", "story", "replay", "partner", "partners", "setting",
        "settings", "system", "client", "server", "notification", "notifications",
    };
    for (const auto reserved : kBusinessSegments) {
        if (seg == reserved) return true;
    }
    return false;
}

std::string normalize_api_path_prefix(std::string_view prefix) {
    while (!prefix.empty() && prefix.back() == '/') {
        prefix.remove_suffix(1);
    }
    if (prefix.size() < 2u || prefix.front() != '/' || prefix.size() > 128u) {
        return {};
    }
    size_t pos = 1u;
    while (pos < prefix.size()) {
        const size_t slash = prefix.find('/', pos);
        const std::string_view seg = (slash == std::string_view::npos)
                                         ? prefix.substr(pos)
                                         : prefix.substr(pos, slash - pos);
        if (seg.empty()) return {};
        for (unsigned char ch : seg) {
            const bool ok = (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
                            (ch >= '0' && ch <= '9') || ch == '_' || ch == '-';
            if (!ok) return {};
        }
        if (slash == std::string_view::npos) break;
        pos = slash + 1u;
    }
    return std::string(prefix);
}

// Official Arcaea API requests carry a rotating two-segment path prefix right after the host
// (e.g. `/steeptennis/40/...` in 6.x, `/concentrateavailable/43/...` in 7.3.1c).
// Prefer the exact `official_api_path_prefix` from the active BindingProfile when configured.
// Fall back to a controlled two-segment codename match (never stripping REST business routes
// such as `/user/123/profile` or `/pack/10`) only when no prefix is pinned for the target host.
std::string_view strip_official_api_version_prefix(std::string_view remainder,
                                                   std::string_view configured_prefix,
                                                   bool exact_configured_host) noexcept {
    if (!configured_prefix.empty()) {
        if (remainder.starts_with(configured_prefix)) {
            if (remainder.size() == configured_prefix.size()) {
                return {};
            }
            const char boundary = remainder[configured_prefix.size()];
            if (boundary == '/' || boundary == '?' || boundary == '#') {
                return remainder.substr(configured_prefix.size());
            }
        }
        if (exact_configured_host) {
            return remainder;
        }
    }

    if (remainder.size() < 8u || remainder.front() != '/') return remainder;
    const size_t seg1_end = remainder.find('/', 1);
    if (seg1_end == std::string_view::npos || seg1_end <= 5u) return remainder;
    const auto seg1 = remainder.substr(1, seg1_end - 1);
    for (unsigned char ch : seg1) {
        if (ch < 'a' || ch > 'z') return remainder;
    }
    if (is_reserved_rest_endpoint_segment(seg1)) return remainder;

    const size_t seg2_start = seg1_end + 1;
    if (seg2_start >= remainder.size()) return remainder;
    const size_t seg2_end = remainder.find('/', seg2_start);
    // Official rotating prefixes always precede an actual endpoint path (e.g. `/<codename>/<ver>/score/song`).
    if (seg2_end == std::string_view::npos || seg2_end + 1u >= remainder.size()) return remainder;
    const auto seg2 = remainder.substr(seg2_start, seg2_end - seg2_start);
    if (seg2.empty() || seg2.size() > 4u || (seg2.size() > 1u && seg2.front() == '0')) return remainder;
    for (unsigned char ch : seg2) {
        if (ch < '0' || ch > '9') return remainder;
    }
    return remainder.substr(seg2_end);
}

std::optional<unsigned> parse_major_game_version(std::string_view game_version) noexcept {
    if (game_version.empty()) return std::nullopt;
    const size_t dot = game_version.find('.');
    if (dot == std::string_view::npos || dot == 0) return std::nullopt;
    unsigned major = 0;
    const auto res = std::from_chars(game_version.data(), game_version.data() + dot, major);
    if (res.ec != std::errc{} || res.ptr != game_version.data() + dot) return std::nullopt;
    return major;
}

bool is_path_inside_root(const std::filesystem::path& target, const std::filesystem::path& root) {
    std::error_code ec;
    const auto canon_root = std::filesystem::weakly_canonical(root, ec);
    if (ec || canon_root.empty()) return false;
    const auto canon_target = std::filesystem::weakly_canonical(target, ec);
    if (ec || canon_target.empty()) return false;
    const std::string r = core::path_to_generic_utf8(canon_root);
    const std::string t = core::path_to_generic_utf8(canon_target);
    return t.size() > r.size() + 1 &&
           t.compare(0, r.size(), r) == 0 &&
           t[r.size()] == '/';
}

constexpr std::string_view kCommunityRouteOwner = "__community_profile__";

} // namespace

bool NetService::is_valid_base_url(std::string_view url) noexcept {
    if (url.empty() || url.size() > 2048) return false;
    const bool secure = url.starts_with("https://");
    if (!secure && !url.starts_with("http://")) return false;
    const auto without_scheme = url.substr(secure ? 8 : 7);
    const size_t path_start = without_scheme.find('/');
    const auto authority = without_scheme.substr(0, path_start);
    std::string_view host;
    std::string_view port;
    if (!split_authority(authority, host, port)) return false;
    if (!valid_host_token(host) || !valid_port(port)) return false;
    if (!secure && !is_private_or_loopback_host(host)) return false;
    if (path_start == std::string_view::npos) return true;
    if (url.find('?') != std::string_view::npos || url.find('#') != std::string_view::npos) return false;
    return valid_path(without_scheme.substr(path_start), false);
}

bool NetService::is_valid_dynamic_url(std::string_view url) noexcept {
    if (url.empty() || url.size() > 4096) return false;
    if (is_official_url(url)) return false;
    const bool secure = url.starts_with("https://");
    if (!secure && !url.starts_with("http://")) return false;
    const auto without_scheme = url.substr(secure ? 8 : 7);
    const size_t delim = without_scheme.find_first_of("/?#");
    const auto authority = without_scheme.substr(0, delim);
    std::string_view host;
    std::string_view port;
    if (!split_authority(authority, host, port)) return false;
    if (!valid_host_token(host) || !valid_port(port)) return false;
    if (!secure && !is_private_or_loopback_host(host)) return false;
    if (delim == std::string_view::npos) return true;
    if (without_scheme[delim] == '#') return false;
    if (without_scheme[delim] == '?') {
        const auto q = without_scheme.substr(delim);
        for (const char ch : q) {
            if (ch <= ' ' || ch > '~' || ch == '#' || ch == '\\') return false;
        }
        return true;
    }
    return valid_path(without_scheme.substr(delim), true);
}

bool NetService::is_allowed_redirect(std::string_view initial_url, std::string_view next_url) noexcept {
    if (!is_valid_dynamic_url(next_url)) return false;
    if (initial_url.starts_with("https://") && !next_url.starts_with("https://")) return false;
    return !is_private_or_loopback_host(extract_host_lowercase(next_url)) ||
           is_private_or_loopback_host(extract_host_lowercase(initial_url));
}

NetService::NetService(std::string_view config_file,
                       Transport transport,
                       MainThreadDispatcher* main_thread)
    : transport_(std::move(transport)),
      main_thread_(main_thread),
      alive_(std::make_shared<std::atomic<bool>>(true)) {
    init_exported_api_table();
    std::optional<ArkNetworkMode> desired_mode;
    if (!config_file.empty()) {
        const auto doc = data::load_versioned_document(
            core::path_from_utf8(config_file), "net_endpoints", /*current_schema_version=*/1);
        if (doc.ok() && doc.payload.is_obj()) {
            if (const auto* nm = doc.payload.find("network_mode"); nm && nm->is_str()) {
                if (auto parsed = parse_network_mode(nm->as_str())) desired_mode = *parsed;
            }
            if (const auto* cs = doc.payload.find("community_server"); cs && cs->is_obj()) {
                CommunityServerProfile prof;
                if (const auto* v = cs->find("id")) prof.id = v->as_str();
                if (const auto* v = cs->find("name")) prof.name = v->as_str();
                if (prof.name.empty()) prof.name = prof.id;
                if (const auto* v = cs->find("api_origin")) prof.api_origin = v->as_str();
                if (const auto* v = cs->find("auth_origin")) prof.auth_origin = v->as_str();
                if (const auto* v = cs->find("from_api_origin"); v && v->is_str() && !v->as_str().empty()) {
                    prof.from_api_origin = v->as_str();
                }
                if (const auto* v = cs->find("from_auth_origin"); v && v->is_str() && !v->as_str().empty()) {
                    prof.from_auth_origin = v->as_str();
                }
                if (const auto* v = cs->find("allow_mod_endpoints")) prof.allow_mod_endpoints = v->as_bool(false);
                if (const auto* v = cs->find("allow_custom_song_scores")) prof.allow_custom_song_scores = v->as_bool(false);
                if (const auto* v = cs->find("allow_modified_gameplay_scores")) prof.allow_modified_gameplay_scores = v->as_bool(false);
                if (const auto* v = cs->find("allow_cloud_sync_custom_songs")) prof.allow_cloud_sync_custom_songs = v->as_bool(false);
                if (!prof.id.empty() && !prof.api_origin.empty()) {
                    std::string err;
                    (void)configure_community_server("__user_config__", std::move(prof), false, err);
                }
            }
            if (const auto* routes = doc.payload.find("backend_routes"); routes && routes->is_obj()) {
                for (const auto& [name, origin] : *routes->as_obj()) {
                    if (origin.is_str()) {
                        std::string err;
                        (void)register_backend_route("__user_config__", name, origin.as_str(), err);
                    }
                }
            }
            if (transport_) {
                if (const auto* eps = doc.payload.find("endpoints"); eps && eps->is_arr()) {
                    for (const auto& item : *eps->as_arr()) {
                        if (!item.is_obj() || endpoints_.size() >= 128) break;
                        const auto* mod_v = item.find("mod_id");
                        const auto* name_v = item.find("name");
                        const auto* url_v = item.find("base_url");
                        if (!mod_v || !name_v || !url_v || !mod_v->is_str() || !name_v->is_str() || !url_v->is_str()) continue;
                        const std::string m = mod_v->as_str();
                        const std::string n = name_v->as_str();
                        const std::string u = url_v->as_str();
                        if (!is_valid_storage_mod_id(m) || !is_valid_registry_local_name(n) ||
                            !is_valid_base_url(u)) continue;
                        endpoints_.try_emplace({m, n}, normalize_prefix(u));
                    }
                }
            }
        } else if (doc.status == data::DocumentLoadStatus::LegacyFormat) {
            std::ifstream config{std::string(config_file)};
            std::string line;
            while (std::getline(config, line)) {
                if (line.size() > 4096) continue;
                if (const size_t hash = line.find('#'); hash != std::string::npos) {
                    line.resize(hash);
                }
                std::istringstream fields(line);
                std::string first;
                if (!(fields >> first)) continue;

                if (first == "network_mode") {
                    std::string mode_tok, extra;
                    if ((fields >> mode_tok) && !(fields >> extra)) {
                        if (auto parsed = parse_network_mode(mode_tok)) {
                            desired_mode = *parsed;
                        }
                    }
                    continue;
                }
                if (first == "community_server") {
                    std::string id, api_origin, auth_origin, extra;
                    if ((fields >> id >> api_origin) &&
                        (!(fields >> auth_origin) || !(fields >> extra))) {
                        CommunityServerProfile prof;
                        prof.id = std::move(id);
                        prof.name = prof.id;
                        prof.api_origin = std::move(api_origin);
                        prof.auth_origin = std::move(auth_origin);
                        std::string err;
                        (void)configure_community_server("__user_config__", std::move(prof), false, err);
                    }
                    continue;
                }
                if (first == "community_policy") {
                    std::string key, val, extra;
                    if ((fields >> key >> val) && !(fields >> extra)) {
                        const bool flag = (val == "1" || val == "true" || val == "on");
                        std::lock_guard lock(mutex_);
                        if (community_profile_) {
                            if (key == "allow_mod_endpoints") community_profile_->allow_mod_endpoints = flag;
                            else if (key == "allow_custom_song_scores") community_profile_->allow_custom_song_scores = flag;
                            else if (key == "allow_modified_gameplay_scores") community_profile_->allow_modified_gameplay_scores = flag;
                            else if (key == "allow_cloud_sync_custom_songs") community_profile_->allow_cloud_sync_custom_songs = flag;
                        }
                    }
                    continue;
                }

                std::string second, third, extra;
                if (!(fields >> second >> third) || (fields >> extra)) continue;
                if (first == "backend_route") {
                    std::string err;
                    (void)register_backend_route("__user_config__", second, third, err);
                    continue;
                }
                if (!transport_ || endpoints_.size() >= 128) continue;
                if (!is_valid_storage_mod_id(first) || !is_valid_registry_local_name(second) ||
                    !is_valid_base_url(third)) continue;
                endpoints_.try_emplace({std::move(first), std::move(second)}, normalize_prefix(third));
            }
        }
    }
    if (desired_mode) {
        std::string err;
        (void)set_network_mode(*desired_mode, err);
    }
    if (transport_ && (!endpoints_.empty() || network_mode_.load(std::memory_order_acquire) == ARK_NET_MODE_COMMUNITY)) {
        std::lock_guard lock(mutex_);
        ensure_worker_started_locked();
    }
}

NetService::~NetService() {
    alive_->store(false, std::memory_order_release);
    unexport_from_mod_bus();
    uninstall_native_observer();
    {
        std::lock_guard lock(mutex_);
        stopping_ = true;
        for (auto& [_, pend] : pending_) {
            (void)cancel_pending_locked(pend);
        }
    }
    wake_.notify_one();
    if (worker_.joinable()) worker_.join();
}

void NetService::bind_main_thread(MainThreadDispatcher* main_thread) noexcept {
    main_thread_.store(main_thread, std::memory_order_release);
}

void NetService::set_game_version(std::string_view game_version) {
    const auto major = parse_major_game_version(game_version);
    if (!major) return;
    if (*major >= 7u) {
        set_default_official_origins(
            std::string(CommunityServerProfile::kDefaultOfficialApiOriginV4),
            std::string(CommunityServerProfile::kDefaultOfficialAuthOriginV2));
    } else {
        set_default_official_origins(
            std::string(CommunityServerProfile::kDefaultOfficialApiOrigin),
            std::string(CommunityServerProfile::kDefaultOfficialAuthOrigin));
    }
}

void NetService::configure_from_binding_profile(const core::BindingProfile& profile) {
    if (profile.network_environment && !profile.network_environment->empty()) {
        const auto& env = *profile.network_environment;
        if (!env.official_api_origin.empty() || !env.official_auth_origin.empty()) {
            set_default_official_origins(env.official_api_origin, env.official_auth_origin);
        } else if (!profile.game_version.empty()) {
            set_game_version(profile.game_version);
        }
        set_official_api_path_prefix(env.official_api_path_prefix);
        return;
    }
    set_official_api_path_prefix({});
    if (!profile.game_version.empty()) {
        set_game_version(profile.game_version);
    }
}

void NetService::set_official_api_path_prefix(std::string path_prefix) {
    std::lock_guard lock(mutex_);
    official_api_path_prefix_ = normalize_api_path_prefix(path_prefix);
}

void NetService::set_default_official_origins(std::string api_origin, std::string auth_origin) {
    std::lock_guard lock(mutex_);
    if (!api_origin.empty() && is_valid_base_url(api_origin)) {
        default_official_api_origin_ = normalize_prefix(api_origin);
    }
    if (!auth_origin.empty() && is_valid_base_url(auth_origin)) {
        default_official_auth_origin_ = normalize_prefix(auth_origin);
    }
    if (community_profile_) {
        if (community_uses_default_api_) community_profile_->from_api_origin = default_official_api_origin_;
        if (community_uses_default_auth_) community_profile_->from_auth_origin = default_official_auth_origin_;
        sync_community_routes_locked();
    }
}

void NetService::set_allowed_download_roots(std::vector<std::string> roots) {
    std::lock_guard lock(mutex_);
    allowed_download_roots_ = std::move(roots);
}

void NetService::ensure_worker_started_locked() {
    if (transport_ && !stopping_ && !worker_.joinable()) {
        worker_ = std::thread(&NetService::worker_loop, this);
    }
}

void NetService::sync_community_routes_locked() {
    std::erase_if(backend_routes_, [](const BackendRouteSpec& r) {
        return r.owner == kCommunityRouteOwner;
    });
    if (network_mode_.load(std::memory_order_acquire) == ARK_NET_MODE_COMMUNITY && community_profile_) {
        const auto& prof = *community_profile_;
        auto add_unique = [&](std::string_view from_p, std::string_view to_p) {
            if (from_p.empty() || to_p.empty()) return;
            for (const auto& r : backend_routes_) {
                if (r.owner == kCommunityRouteOwner && r.from_prefix == from_p) return;
            }
            backend_routes_.push_back({std::string(kCommunityRouteOwner), std::string(from_p), std::string(to_p)});
        };
        if (!prof.auth_origin.empty() && !prof.from_auth_origin.empty()) {
            add_unique(prof.from_auth_origin, prof.auth_origin);
            if (community_uses_default_auth_) {
                add_unique(CommunityServerProfile::kDefaultOfficialAuthOrigin, prof.auth_origin);
                add_unique(CommunityServerProfile::kDefaultOfficialAuthOriginV2, prof.auth_origin);
            }
        }
        if (!prof.api_origin.empty() && !prof.from_api_origin.empty()) {
            add_unique(prof.from_api_origin, prof.api_origin);
            if (community_uses_default_api_) {
                add_unique(CommunityServerProfile::kDefaultOfficialApiOrigin, prof.api_origin);
                add_unique(CommunityServerProfile::kDefaultOfficialApiOriginV4, prof.api_origin);
            }
        }
    }
    has_backend_routes_.store(!backend_routes_.empty(), std::memory_order_release);
}

void NetService::set_network_mode_changed_callback(NetworkModeChangedCallback cb) {
    ArkNetworkMode cur_mode = ARK_NET_MODE_OFFICIAL;
    std::optional<CommunityServerProfile> cur_prof;
    NetworkModeChangedCallback notify_cb;
    {
        std::lock_guard lock(mutex_);
        network_mode_cb_ = std::move(cb);
        notify_cb = network_mode_cb_;
        cur_mode = network_mode_.load(std::memory_order_acquire);
        cur_prof = community_profile_;
    }
    if (notify_cb) {
        notify_cb(cur_mode, cur_prof);
    }
}

void NetService::set_server_environment_changed_callback(ServerEnvironmentChangedCallback cb) {
    bool is_off = true;
    ArkNetworkMode cur_mode = ARK_NET_MODE_OFFICIAL;
    std::string cur_url;
    ServerEnvironmentChangedCallback notify_cb;
    {
        std::lock_guard lock(mutex_);
        server_env_cb_ = std::move(cb);
        notify_cb = server_env_cb_;
        is_off = server_is_official_.load(std::memory_order_acquire);
        cur_mode = network_mode_.load(std::memory_order_acquire);
        cur_url = connected_server_url_;
    }
    if (notify_cb) {
        notify_cb(is_off, cur_mode, cur_url);
    }
}

bool NetService::configure_community_server(std::string_view owner,
                                            CommunityServerProfile profile,
                                            bool activate,
                                            std::string& error,
                                            bool lock_mode) {
    const bool is_user_cfg = (owner == "__user_config__");
    if (!is_user_cfg && !is_valid_storage_mod_id(owner)) {
        error = "invalid mod id";
        return false;
    }
    if (!is_valid_storage_mod_id(profile.id)) {
        error = "invalid community server profile id";
        return false;
    }
    if (!is_valid_base_url(profile.api_origin)) {
        error = "community api_origin must be a valid https:// or loopback/LAN http:// URL";
        return false;
    }
    if (!profile.auth_origin.empty() && !is_valid_base_url(profile.auth_origin)) {
        error = "community auth_origin must be empty or a valid https:// or loopback/LAN http:// URL";
        return false;
    }
    const std::string norm_from_api =
        profile.from_api_origin.empty() ? std::string{} : normalize_prefix(profile.from_api_origin);
    const std::string norm_from_auth =
        profile.from_auth_origin.empty() ? std::string{} : normalize_prefix(profile.from_auth_origin);

    if (!norm_from_api.empty() && !is_valid_base_url(profile.from_api_origin)) {
        error = "community from_api_origin must be a valid URL prefix";
        return false;
    }
    if (!norm_from_auth.empty() && !is_valid_base_url(profile.from_auth_origin)) {
        error = "community from_auth_origin must be a valid URL prefix";
        return false;
    }

    profile.api_origin = normalize_prefix(profile.api_origin);
    if (!profile.auth_origin.empty()) {
        profile.auth_origin = normalize_prefix(profile.auth_origin);
    }
    if (is_official_url(profile.api_origin) ||
        (!profile.auth_origin.empty() && is_official_url(profile.auth_origin))) {
        error = "community server origins must NEVER target official lowiro.com hosts";
        return false;
    }
    if (profile.name.empty()) {
        profile.name = profile.id;
    }

    NetworkModeChangedCallback cb;
    ServerEnvironmentChangedCallback env_cb;
    ArkNetworkMode next_mode = ARK_NET_MODE_OFFICIAL;
    bool next_official = true;
    std::string next_url;
    std::optional<CommunityServerProfile> snapshot;
    {
        std::lock_guard lock(mutex_);
        if (community_mode_locked_ && owner != community_mode_lock_owner_) {
            error = "community profile is locked by its current owner";
            return false;
        }
        const bool use_default_api =
            norm_from_api.empty() ||
            norm_from_api == default_official_api_origin_ ||
            norm_from_api == CommunityServerProfile::kDefaultOfficialApiOrigin ||
            norm_from_api == CommunityServerProfile::kDefaultOfficialApiOriginV4 ||
            (!official_api_path_prefix_.empty() &&
             norm_from_api == default_official_api_origin_ + official_api_path_prefix_);
        const bool use_default_auth =
            norm_from_auth.empty() ||
            norm_from_auth == default_official_auth_origin_ ||
            norm_from_auth == CommunityServerProfile::kDefaultOfficialAuthOrigin ||
            norm_from_auth == CommunityServerProfile::kDefaultOfficialAuthOriginV2;
        if (activate && lock_mode) {
            community_mode_locked_ = true;
            community_mode_lock_owner_ = std::string(owner);
        }
        community_uses_default_api_ = use_default_api;
        community_uses_default_auth_ = use_default_auth;
        profile.from_api_origin = use_default_api ? default_official_api_origin_ : normalize_prefix(profile.from_api_origin);
        profile.from_auth_origin = use_default_auth ? default_official_auth_origin_ : normalize_prefix(profile.from_auth_origin);

        community_profile_ = std::move(profile);
        community_profile_owner_ = std::string(owner);
        if (activate) {
            network_mode_.store(ARK_NET_MODE_COMMUNITY, std::memory_order_release);
            server_is_official_.store(false, std::memory_order_release);
            auto_detected_community_ = false;
            connected_server_url_ = community_profile_->api_origin;
            ensure_worker_started_locked();
        }
        sync_community_routes_locked();
        next_mode = network_mode_.load(std::memory_order_acquire);
        next_official = server_is_official_.load(std::memory_order_acquire);
        next_url = connected_server_url_;
        snapshot = community_profile_;
        cb = network_mode_cb_;
        env_cb = server_env_cb_;
    }
    if (cb) cb(next_mode, snapshot);
    if (env_cb) env_cb(next_official, next_mode, next_url);
    return true;
}

bool NetService::set_network_mode(ArkNetworkMode mode, std::string& error) {
    NetworkModeChangedCallback cb;
    ServerEnvironmentChangedCallback env_cb;
    std::optional<CommunityServerProfile> snapshot;
    bool next_official = true;
    std::string next_url;
    {
        std::lock_guard lock(mutex_);
        if (community_mode_locked_ && mode != ARK_NET_MODE_COMMUNITY) {
            error = "network mode is locked to Community by its current owner";
            return false;
        }
        if (mode == ARK_NET_MODE_COMMUNITY && !community_profile_.has_value()) {
            error = "community server profile must be configured before enabling community mode";
            return false;
        }
        network_mode_.store(mode, std::memory_order_release);
        auto_detected_community_ = false;
        if (mode == ARK_NET_MODE_OFFLINE) {
            for (auto& [_, pend] : pending_) {
                if (pend.routed) (void)cancel_pending_locked(pend);
            }
            jobs_.clear();
            std::erase_if(pending_, [](const auto& entry) { return entry.second.routed; });
            server_is_official_.store(true, std::memory_order_release);
        } else if (mode == ARK_NET_MODE_COMMUNITY) {
            server_is_official_.store(false, std::memory_order_release);
            if (community_profile_) connected_server_url_ = community_profile_->api_origin;
            ensure_worker_started_locked();
        } else {
            server_is_official_.store(true, std::memory_order_release);
            connected_server_url_.clear();
        }
        sync_community_routes_locked();
        snapshot = community_profile_;
        next_official = server_is_official_.load(std::memory_order_acquire);
        next_url = connected_server_url_;
        cb = network_mode_cb_;
        env_cb = server_env_cb_;
    }
    if (cb) cb(mode, snapshot);
    if (env_cb) env_cb(next_official, mode, next_url);
    return true;
}

bool NetService::clear_community_server(std::string_view owner) {
    NetworkModeChangedCallback cb;
    ServerEnvironmentChangedCallback env_cb;
    ArkNetworkMode next_mode = ARK_NET_MODE_OFFICIAL;
    bool next_official = true;
    std::string next_url;
    bool cleared = false;
    {
        std::lock_guard lock(mutex_);
        if (!community_profile_.has_value()) return false;
        if (community_mode_locked_ && owner != community_mode_lock_owner_) return false;
        if (!owner.empty() && owner != "__user_config__" && community_profile_owner_ != owner) {
            return false;
        }
        community_profile_.reset();
        community_profile_owner_.clear();
        if (owner == community_mode_lock_owner_) {
            community_mode_locked_ = false;
            community_mode_lock_owner_.clear();
        }
        community_uses_default_api_ = true;
        community_uses_default_auth_ = true;
        if (network_mode_.load(std::memory_order_acquire) == ARK_NET_MODE_COMMUNITY) {
            network_mode_.store(ARK_NET_MODE_OFFICIAL, std::memory_order_release);
        }
        auto_detected_community_ = false;
        server_is_official_.store(true, std::memory_order_release);
        connected_server_url_.clear();
        sync_community_routes_locked();
        next_mode = network_mode_.load(std::memory_order_acquire);
        next_official = server_is_official_.load(std::memory_order_acquire);
        next_url = connected_server_url_;
        cb = network_mode_cb_;
        env_cb = server_env_cb_;
        cleared = true;
    }
    if (cleared) {
        if (cb) cb(next_mode, std::nullopt);
        if (env_cb) env_cb(next_official, next_mode, next_url);
    }
    return cleared;
}

ArkNetworkMode NetService::network_mode() const noexcept {
    return network_mode_.load(std::memory_order_acquire);
}

std::optional<CommunityServerProfile> NetService::community_server_profile() const {
    std::lock_guard lock(mutex_);
    return community_profile_;
}

NetServerInfo NetService::server_info() const {
    std::lock_guard lock(mutex_);
    NetServerInfo out{};
    out.mode = network_mode_.load(std::memory_order_acquire);
    out.is_official = server_is_official_.load(std::memory_order_acquire);
    out.has_community_profile = community_profile_.has_value();
    out.connected_url = connected_server_url_;
    return out;
}

bool NetService::is_official_server() const noexcept {
    return server_is_official_.load(std::memory_order_acquire);
}

std::string NetService::connected_server_url() const {
    std::lock_guard lock(mutex_);
    return connected_server_url_;
}

void NetService::observe_connected_server_url(std::string_view actual_url) {
    if (actual_url.empty()) return;
    const std::string host = extract_host_lowercase(actual_url);
    if (host.empty()) return;

    const bool detected_official = is_official_lowiro_host(host);
    const std::string redacted = redact_url(actual_url);

    NetworkModeChangedCallback mode_cb;
    ServerEnvironmentChangedCallback env_cb;
    std::optional<CommunityServerProfile> prof_snap;
    ArkNetworkMode next_mode = ARK_NET_MODE_OFFICIAL;
    bool mode_changed = false;
    bool env_changed = false;

    {
        std::lock_guard lock(mutex_);
        const bool prev_official = server_is_official_.load(std::memory_order_acquire);
        const ArkNetworkMode prev_mode = network_mode_.load(std::memory_order_acquire);
        const bool url_changed = (connected_server_url_ != redacted);

        connected_server_url_ = redacted;
        server_is_official_.store(detected_official, std::memory_order_release);

        if (!detected_official) {
            if (prev_mode == ARK_NET_MODE_OFFICIAL) {
                network_mode_.store(ARK_NET_MODE_COMMUNITY, std::memory_order_release);
                auto_detected_community_ = true;
                mode_changed = true;
            }
        } else {
            if (auto_detected_community_ && !community_profile_.has_value() &&
                prev_mode == ARK_NET_MODE_COMMUNITY) {
                network_mode_.store(ARK_NET_MODE_OFFICIAL, std::memory_order_release);
                auto_detected_community_ = false;
                mode_changed = true;
            }
        }

        next_mode = network_mode_.load(std::memory_order_acquire);
        env_changed = (prev_official != detected_official) || mode_changed || url_changed;
        if (mode_changed) {
            mode_cb = network_mode_cb_;
            prof_snap = community_profile_;
        }
        if (env_changed) {
            env_cb = server_env_cb_;
        }
    }

    if (mode_changed && mode_cb) {
        mode_cb(next_mode, prof_snap);
    }
    if (env_changed && env_cb) {
        env_cb(detected_official, next_mode, redacted);
    }
}

std::string_view NetService::network_mode_name(ArkNetworkMode mode) noexcept {
    switch (mode) {
        case ARK_NET_MODE_OFFICIAL:  return "official";
        case ARK_NET_MODE_COMMUNITY: return "community";
        case ARK_NET_MODE_OFFLINE:   return "offline";
        default:                     return "official";
    }
}

std::optional<ArkNetworkMode> NetService::parse_network_mode(std::string_view name) noexcept {
    if (name == "official")  return ARK_NET_MODE_OFFICIAL;
    if (name == "community") return ARK_NET_MODE_COMMUNITY;
    if (name == "offline")   return ARK_NET_MODE_OFFLINE;
    return std::nullopt;
}

bool NetService::is_official_url(std::string_view url) noexcept {
    const std::string host = extract_host_lowercase(url);
    return !host.empty() && is_official_lowiro_host(host);
}

void NetService::set_sandbox_mode(ArkSandboxMode mode) {
    std::lock_guard lock(mutex_);
    if (mode_ == mode) return;
    mode_ = mode;
    if (mode == ARK_SANDBOX_STANDARD &&
        network_mode_.load(std::memory_order_acquire) != ARK_NET_MODE_OFFLINE) {
        for (auto& [_, pend] : pending_) {
            if (!pend.routed) (void)cancel_pending_locked(pend);
        }
        std::erase_if(pending_, [](const auto& entry) { return !entry.second.routed; });
    }
}

bool NetService::validate_download_path_locked(std::string_view path, std::string& error) const {
    if (path.empty()) return true;
    if (path.size() > 1024) {
        error = "download_path too long";
        return false;
    }
    for (unsigned char c : path) {
        if (c < 0x20u) {
            error = "download_path contains control characters";
            return false;
        }
    }
    const std::filesystem::path p = core::path_from_utf8(path);
    for (const auto& part : p) {
        if (part == "..") {
            error = "download_path must not contain '..' traversal";
            return false;
        }
    }
    if (!allowed_download_roots_.empty()) {
        bool inside_any = false;
        for (const auto& root : allowed_download_roots_) {
            if (is_path_inside_root(p, core::path_from_utf8(root))) {
                inside_any = true;
                break;
            }
        }
        if (!inside_any) {
            error = "download_path must reside inside an allowed mod data or cache directory";
            return false;
        }
    }
    return true;
}

bool NetService::register_mock(std::string_view owner, NetRequest request, NetResponse response,
                               std::string& error) {
    if (!is_valid_storage_mod_id(owner) || !valid_request(request) ||
        response.status < 200 || response.status > 599 || response.body.size() > kMaxBodyBytes) {
        error = "invalid mock endpoint, path, method, status or response body";
        return false;
    }
    const std::string mod_id(owner);
    const std::string mock_ep = request.url.empty() ? request.endpoint : std::string("__url__");
    const std::string mock_path = request.url.empty() ? request.path : request.url;
    const MockKey key{mod_id, mock_ep, request.method, mock_path};
    std::lock_guard lock(mutex_);
    if (!mocks_.contains(key) &&
        std::count_if(mocks_.begin(), mocks_.end(), [&mod_id](const auto& entry) {
            return std::get<0>(entry.first) == mod_id;
        }) >= static_cast<std::ptrdiff_t>(kMaxMocksPerMod)) {
        error = "mock limit reached";
        return false;
    }
    response.error.clear();
    mocks_.insert_or_assign(key, std::move(response));
    return true;
}

uint64_t NetService::submit(std::string_view owner,
                            NetRequest request,
                            std::string& error,
                            ResponseCallback on_complete,
                            ProgressCallback on_progress) {
    if (!is_valid_storage_mod_id(owner) || !valid_request(request)) {
        error = "invalid endpoint, url, method, headers, path or request body";
        return 0;
    }
    auto* dispatcher = main_thread_.load(std::memory_order_acquire);
    if ((on_complete || on_progress) && !dispatcher) {
        error = "MainThreadDispatcher is required for async network callbacks";
        return 0;
    }
    MainThreadDispatcher::CompletionSlot completion_slot;
    if (on_complete) {
        completion_slot = dispatcher->reserve_completion();
        if (!completion_slot) {
            error = "Network completion capacity reached";
            return 0;
        }
    }
    const std::string mod_id(owner);
    const bool is_dynamic_url = !request.url.empty();
    const std::string mock_ep = is_dynamic_url ? std::string("__url__") : request.endpoint;
    const std::string mock_path = is_dynamic_url ? request.url : request.path;
    if (!request.cancel_flag) {
        request.cancel_flag = std::make_shared<std::atomic<bool>>(false);
    }

    uint64_t id = 0;
    {
        std::lock_guard lock(mutex_);
        if (!validate_download_path_locked(request.download_path, error)) {
            return 0;
        }
        // Delivered and dispatcher-cancelled callbacks release their payload outside this service.
        std::erase_if(pending_, [](const auto& entry) {
            return entry.second.completion_task != 0 && entry.second.delivery.expired();
        });
        if (pending_.size() >= kMaxRequests ||
            std::count_if(pending_.begin(), pending_.end(), [&mod_id](const auto& entry) {
                return entry.second.owner == mod_id;
            }) >= static_cast<std::ptrdiff_t>(kMaxRequestsPerMod)) {
            error = "network request limit reached";
            return 0;
        }

        auto enqueue_live = [&](std::string target_url) -> uint64_t {
            if (!transport_) {
                error = "network transport is unavailable";
                return 0;
            }
            if (is_official_url(target_url)) {
                error = "mod HTTP requests must NEVER target official lowiro.com hosts";
                return 0;
            }
            ensure_worker_started_locked();
            const uint64_t req_id = next_id_++;
            auto cancel = request.cancel_flag;
            pending_.emplace(req_id, Pending{mod_id, true, std::nullopt, std::move(on_complete),
                                            std::move(cancel), std::move(completion_slot), {}});
            jobs_.push_back({req_id, mod_id, std::move(target_url), std::move(request), std::move(on_progress)});
            wake_.notify_one();
            return req_id;
        };

        auto dispatch_mock = [&](const char* missing_msg) -> uint64_t {
            const auto mock = mocks_.find({mod_id, mock_ep, request.method, mock_path});
            if (mock == mocks_.end()) {
                error = missing_msg;
                return 0;
            }
            const uint64_t req_id = next_id_++;
            pending_.emplace(req_id, Pending{mod_id, false, std::nullopt, std::move(on_complete),
                                            request.cancel_flag, std::move(completion_slot), {}});
            complete_locked(req_id, request, mock->second, 0.0, true);
            return req_id;
        };

        const auto net_mode = network_mode_.load(std::memory_order_acquire);
        if (net_mode == ARK_NET_MODE_OFFLINE) {
            id = dispatch_mock("network mode is offline; only registered mock responses are available");
            if (id == 0) return 0;
        } else if (net_mode == ARK_NET_MODE_COMMUNITY) {
            const bool allow_live = !community_profile_.has_value() || community_profile_->allow_mod_endpoints;
            std::string target_url;
            if (allow_live) {
                if (is_dynamic_url) {
                    target_url = request.url;
                } else if (const auto ep = endpoints_.find({mod_id, request.endpoint}); ep != endpoints_.end()) {
                    if (!is_official_url(ep->second)) target_url = ep->second + request.path;
                } else if (request.endpoint == "community" && community_profile_) {
                    target_url = community_profile_->api_origin + request.path;
                }
            }
            if (!target_url.empty() && transport_) {
                return enqueue_live(std::move(target_url));
            }
            if (mode_ == ARK_SANDBOX_OFFLINE) {
                id = dispatch_mock("community endpoint is unavailable or absent from the user configuration");
            }
            if (id == 0) {
                if (error.empty()) {
                    error = transport_
                                ? "community endpoint is unavailable or absent from the user configuration"
                                : "network transport is unavailable for community mode request";
                }
                return 0;
            }
        } else {
            if (is_dynamic_url) {
                return enqueue_live(request.url);
            }
            const auto endpoint = endpoints_.find({mod_id, request.endpoint});
            if (endpoint == endpoints_.end()) {
                error = "endpoint is unavailable or absent from the user configuration";
                return 0;
            }
            return enqueue_live(endpoint->second + request.path);
        }
    }
    return id;
}

bool NetService::cancel_request(std::string_view owner, uint64_t id) {
    if (id == 0) return false;
    std::lock_guard lock(mutex_);
    const auto it = pending_.find(id);
    if (it == pending_.end() || (!owner.empty() && it->second.owner != owner)) {
        return false;
    }
    const bool cancelled = cancel_pending_locked(it->second);
    std::erase_if(jobs_, [id](const Job& j) { return j.id == id; });
    pending_.erase(it);
    return cancelled;
}

bool NetService::cancel_pending_locked(Pending& pending) {
    if (pending.cancel_flag) pending.cancel_flag->store(true, std::memory_order_release);
    if (pending.completion_task == 0) return true;
    auto* dispatcher = main_thread_.load(std::memory_order_acquire);
    return dispatcher && dispatcher->cancel(pending.completion_task);
}

std::optional<NetResponse> NetService::take_response(std::string_view owner, uint64_t id, std::string& state) {
    std::lock_guard lock(mutex_);
    const auto found = pending_.find(id);
    if (found == pending_.end() || found->second.owner != owner || found->second.completion_task != 0) {
        state = "unknown_request";
        return std::nullopt;
    }
    if (!found->second.response) {
        state = "pending";
        return std::nullopt;
    }
    auto response = std::move(found->second.response);
    pending_.erase(found);
    return response;
}

std::vector<NetDiagnostic> NetService::diagnostics(std::string_view owner) const {
    std::lock_guard lock(mutex_);
    const auto found = diagnostics_.find(std::string(owner));
    if (found == diagnostics_.end()) return {};
    return {found->second.begin(), found->second.end()};
}

void NetService::unregister_mod(std::string_view owner) {
    NetworkModeChangedCallback cb;
    ServerEnvironmentChangedCallback env_cb;
    bool notify_mode = false;
    ArkNetworkMode next_mode = ARK_NET_MODE_OFFICIAL;
    bool next_official = true;
    std::string next_url;
    {
        std::lock_guard lock(mutex_);
        for (auto& [_, pend] : pending_) {
            if (pend.owner == owner) (void)cancel_pending_locked(pend);
        }
        std::erase_if(pending_, [owner](const auto& entry) { return entry.second.owner == owner; });
        std::erase_if(jobs_, [this](const auto& job) { return !pending_.contains(job.id); });
        std::erase_if(mocks_, [owner](const auto& entry) { return std::get<0>(entry.first) == owner; });
        std::erase_if(backend_routes_, [owner](const auto& r) { return r.owner == owner; });
        if (community_profile_.has_value() && community_profile_owner_ == owner) {
            community_profile_.reset();
            community_profile_owner_.clear();
            if (community_mode_lock_owner_ == owner) {
                community_mode_locked_ = false;
                community_mode_lock_owner_.clear();
            }
            community_uses_default_api_ = true;
            community_uses_default_auth_ = true;
            if (network_mode_.load(std::memory_order_acquire) == ARK_NET_MODE_COMMUNITY) {
                network_mode_.store(ARK_NET_MODE_OFFICIAL, std::memory_order_release);
            }
            auto_detected_community_ = false;
            server_is_official_.store(true, std::memory_order_release);
            connected_server_url_.clear();
            sync_community_routes_locked();
            next_mode = network_mode_.load(std::memory_order_acquire);
            next_official = server_is_official_.load(std::memory_order_acquire);
            next_url = connected_server_url_;
            cb = network_mode_cb_;
            env_cb = server_env_cb_;
            notify_mode = true;
        } else {
            has_backend_routes_.store(!backend_routes_.empty(), std::memory_order_release);
        }
        diagnostics_.erase(std::string(owner));
    }
    if (notify_mode) {
        if (cb) cb(next_mode, std::nullopt);
        if (env_cb) env_cb(next_official, next_mode, next_url);
    }
}

bool NetService::register_backend_route(std::string_view owner,
                                        std::string_view from_prefix,
                                        std::string_view to_prefix,
                                        std::string& error) {
    const bool is_user_cfg = (owner == "__user_config__");
    if (!is_user_cfg && !is_valid_storage_mod_id(owner)) {
        error = "invalid mod id";
        return false;
    }
    if (!is_valid_base_url(from_prefix) || !is_valid_base_url(to_prefix)) {
        error = "backend route URLs must be valid https:// or loopback/LAN http:// prefixes";
        return false;
    }
    const std::string norm_from = normalize_prefix(from_prefix);
    const std::string norm_to = normalize_prefix(to_prefix);
    if (norm_from == norm_to) {
        error = "from_prefix and to_prefix must differ";
        return false;
    }
    if (is_official_lowiro_host(extract_host_lowercase(norm_to))) {
        error = "routing destination must not target official lowiro.com hosts";
        return false;
    }
    std::lock_guard lock(mutex_);
    for (auto& existing : backend_routes_) {
        if (existing.owner == owner && existing.from_prefix == norm_from) {
            existing.to_prefix = norm_to;
            has_backend_routes_.store(true, std::memory_order_release);
            return true;
        }
    }
    const size_t owned = static_cast<size_t>(std::count_if(
        backend_routes_.begin(), backend_routes_.end(),
        [owner](const BackendRouteSpec& r) { return r.owner == owner; }));
    if (owned >= kMaxBackendRoutesPerMod) {
        error = "backend route limit reached";
        return false;
    }
    backend_routes_.push_back({std::string(owner), norm_from, norm_to});
    has_backend_routes_.store(true, std::memory_order_release);
    return true;
}

size_t NetService::clear_backend_routes(std::string_view owner) {
    std::lock_guard lock(mutex_);
    const size_t before = backend_routes_.size();
    std::erase_if(backend_routes_, [owner](const BackendRouteSpec& r) { return r.owner == owner; });
    has_backend_routes_.store(!backend_routes_.empty(), std::memory_order_release);
    return before - backend_routes_.size();
}

std::vector<BackendRouteSpec> NetService::list_backend_routes() const {
    std::lock_guard lock(mutex_);
    return backend_routes_;
}

std::optional<std::string> NetService::rewrite_url_if_routed(std::string_view raw_url) const {
    if (raw_url.empty()) return std::nullopt;
    std::lock_guard lock(mutex_);
    const BackendRouteSpec* best = nullptr;
    for (const auto& route : backend_routes_) {
        if (!raw_url.starts_with(route.from_prefix)) continue;
        // Enforce URL boundary so `https://auth.lowiro.com` never matches `https://auth.lowiro.com.evil.test`.
        if (raw_url.size() > route.from_prefix.size()) {
            const char next_ch = raw_url[route.from_prefix.size()];
            if (next_ch != '/' && next_ch != '?') continue;
        }
        if (!best || route.from_prefix.size() >= best->from_prefix.size()) {
            best = &route;
        }
    }
    if (best) {
        std::string_view remainder = raw_url.substr(best->from_prefix.size());
        if (best->owner == kCommunityRouteOwner && community_uses_default_api_) {
            const std::string route_host = extract_host_lowercase(best->from_prefix);
            if (is_official_api_host(route_host)) {
                const bool exact_host =
                    route_host == extract_host_lowercase(default_official_api_origin_);
                remainder = strip_official_api_version_prefix(
                    remainder, official_api_path_prefix_, exact_host);
            }
        }
        std::string rewritten = best->to_prefix;
        rewritten.append(remainder);
        return rewritten;
    }

    const bool in_community =
        network_mode_.load(std::memory_order_acquire) == ARK_NET_MODE_COMMUNITY &&
        community_profile_.has_value();
    if (!in_community || !is_official_url(raw_url)) {
        return std::nullopt;
    }

    const size_t scheme_end = raw_url.find("://");
    const size_t path_start = scheme_end == std::string_view::npos
                                  ? std::string_view::npos
                                  : raw_url.find_first_of("/?#", scheme_end + 3);
    const std::string_view remainder =
        path_start == std::string_view::npos ? std::string_view{} : raw_url.substr(path_start);
    const std::string host = extract_host_lowercase(raw_url);

    // Future-proof default community routing across versioned official hosts (e.g. arcapi-v5, auth-v3).
    if (community_uses_default_auth_ && !community_profile_->auth_origin.empty() &&
        is_official_auth_host(host)) {
        std::string rewritten = community_profile_->auth_origin;
        rewritten.append(remainder);
        return rewritten;
    }
    if (community_uses_default_api_ && !community_profile_->api_origin.empty() &&
        is_official_api_host(host)) {
        const bool exact_host = host == extract_host_lowercase(default_official_api_origin_);
        std::string rewritten = community_profile_->api_origin;
        rewritten.append(strip_official_api_version_prefix(
            remainder, official_api_path_prefix_, exact_host));
        return rewritten;
    }

    if (!community_mode_locked_) {
        return std::nullopt;
    }

    std::string rewritten = community_profile_->api_origin;
    if (path_start == std::string_view::npos) {
        rewritten.push_back('/');
    } else {
        rewritten.append(remainder);
    }
    return rewritten;
}

void NetService::complete_locked(
    uint64_t id, const NetRequest& request, NetResponse response, double elapsed_ms, bool mocked) {
    if (stopping_) return;
    const auto pending = pending_.find(id);
    if (pending == pending_.end()) return;
    auto& events = diagnostics_[pending->second.owner];
    if (events.size() == kMaxDiagnosticsPerMod) events.pop_front();
    const std::string diag_ep = request.url.empty() ? request.endpoint : std::string("url");
    const std::string diag_path = request.url.empty()
                                      ? request.path.substr(0, request.path.find('?'))
                                      : redact_url(request.url);
    events.push_back({id, diag_ep, request.method, diag_path, response.status, elapsed_ms, mocked});
    auto* mt = main_thread_.load(std::memory_order_acquire);
    if (!mt || !pending->second.on_complete) {
        pending->second.response = std::move(response);
        return;
    }
    auto delivery = std::make_shared<CompletedDispatch>(CompletedDispatch{
        std::move(pending->second.on_complete), std::move(response)});
    pending->second.delivery = delivery;
    pending->second.completion_task = mt->post_completion(
        std::move(pending->second.completion_slot),
        [alive = alive_, id, delivery = std::move(delivery)]() {
            if (alive->load(std::memory_order_acquire)) {
                delivery->callback(id, delivery->response);
            }
        },
        pending->second.owner);
    if (pending->second.completion_task == 0) pending_.erase(pending);
}

void NetService::dispatch_progress_to_main_thread(uint64_t id,
                                                  std::string owner,
                                                  ProgressCallback cb,
                                                  std::shared_ptr<std::atomic<bool>> cancel_flag,
                                                  uint64_t bytes_received,
                                                  int64_t total_bytes) {
    auto* mt = main_thread_.load(std::memory_order_acquire);
    if (!mt || !cb || !alive_->load(std::memory_order_acquire)) return;
    auto alive = alive_;
    (void)mt->post(
        [alive = std::move(alive), cb = std::move(cb), cancel_flag = std::move(cancel_flag),
         id, bytes_received, total_bytes]() {
            if (!alive->load(std::memory_order_acquire) ||
                (cancel_flag && cancel_flag->load(std::memory_order_acquire))) return;
            cb(id, bytes_received, total_bytes);
        },
        owner);
}

void NetService::worker_loop() {
    for (;;) {
        Job job;
        {
            std::unique_lock lock(mutex_);
            wake_.wait(lock, [this] { return stopping_ || !jobs_.empty(); });
            if (stopping_) return;
            job = std::move(jobs_.front());
            jobs_.pop_front();
        }
        const auto start = std::chrono::steady_clock::now();
        NetResponse response;
        if (job.request.cancel_flag && job.request.cancel_flag->load(std::memory_order_acquire)) {
            response.error = "HTTP request cancelled";
        } else {
            if (job.on_progress) {
                auto cb_copy = job.on_progress;
                auto owner_copy = job.owner;
                const uint64_t req_id = job.id;
                job.request.on_progress = [this, req_id, owner_copy = std::move(owner_copy),
                                           cancel_flag = job.request.cancel_flag,
                                           cb_copy = std::move(cb_copy)](uint64_t rx, int64_t total) {
                    dispatch_progress_to_main_thread(req_id, owner_copy, cb_copy, cancel_flag, rx, total);
                };
            }
            const bool stream_to_disk = !job.request.download_path.empty();
            if (stream_to_disk) {
                job.request.max_body_bytes = download_limit(job.request.max_body_bytes);
            }
            try {
                response = transport_(job.target_url, job.request);
            } catch (...) {
                response.error = "network transport failed";
            }

            // Fallback disk finalization when a host/mock transport returned body bytes in memory
            // for a download_path request (Android transport streams directly and sets downloaded_path).
            if (stream_to_disk && response.downloaded_path.empty() &&
                response.body.size() > job.request.max_body_bytes && response.error.empty() &&
                response.status >= 200 && response.status < 300) {
                response.error = "HTTP download exceeds size limit";
                response.body.clear();
            }
            if (stream_to_disk && response.downloaded_path.empty() &&
                response.error.empty() && response.status >= 200 && response.status < 300) {
                const std::filesystem::path dst_path = core::path_from_utf8(job.request.download_path);
                const std::filesystem::path tmp_path = core::path_from_utf8(job.request.download_path + ".ark_tmp");
                std::error_code ec;
                if (dst_path.has_parent_path()) {
                    std::filesystem::create_directories(dst_path.parent_path(), ec);
                }
                const std::string sha = core::crypto::sha256_hex(response.body.data(), response.body.size());
                if (!job.request.expected_sha256.empty() &&
                    !equals_ascii_ci(sha, job.request.expected_sha256)) {
                    response.error = "Downloaded file SHA-256 verification failed";
                    response.body.clear();
                } else {
                    std::ofstream ofs(tmp_path, std::ios::binary | std::ios::trunc);
                    if (!ofs.is_open()) {
                        response.error = "Failed to open temporary download file";
                    } else {
                        ofs.write(response.body.data(), static_cast<std::streamsize>(response.body.size()));
                        ofs.flush();
                        const bool ok = ofs.good();
                        ofs.close();
                        if (!ok) {
                            std::filesystem::remove(tmp_path, ec);
                            response.error = "Failed writing downloaded file";
                        } else {
                            std::filesystem::remove(dst_path, ec);
                            ec.clear();
                            std::filesystem::rename(tmp_path, dst_path, ec);
                            if (ec) {
                                std::filesystem::remove(tmp_path, ec);
                                response.error = "Failed finalizing downloaded file: " + ec.message();
                            } else {
                                response.bytes_received = response.body.size();
                                response.sha256 = sha;
                                response.downloaded_path = core::path_to_generic_utf8(dst_path);
                                response.body.clear();
                                if (job.on_progress) {
                                    dispatch_progress_to_main_thread(
                                        job.id, job.owner, job.on_progress, job.request.cancel_flag,
                                        response.bytes_received, static_cast<int64_t>(response.bytes_received));
                                }
                            }
                        }
                    }
                }
            } else if (!job.request.expected_sha256.empty() && !response.downloaded_path.empty() &&
                       response.error.empty()) {
                std::string actual_sha = response.sha256;
                if (actual_sha.empty()) {
                    if (auto computed = core::crypto::sha256_file(response.downloaded_path)) {
                        actual_sha = *computed;
                        response.sha256 = actual_sha;
                    }
                }
                if (actual_sha.empty() || !equals_ascii_ci(actual_sha, job.request.expected_sha256)) {
                    std::error_code rm_ec;
                    std::filesystem::remove(core::path_from_utf8(response.downloaded_path), rm_ec);
                    response.downloaded_path.clear();
                    response.error = "Downloaded file SHA-256 verification failed";
                }
            }
            if (response.final_url.empty()) response.final_url = job.target_url;
            if (response.bytes_received == 0 && !response.body.empty()) {
                response.bytes_received = response.body.size();
            }
        }
        const auto elapsed = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start);
        {
            std::lock_guard lock(mutex_);
            complete_locked(job.id, job.request, std::move(response), elapsed.count(), false);
        }
    }
}

std::string NetService::redact_url(std::string_view raw_url) {
    if (raw_url.empty()) return {};
    constexpr size_t kMaxUrlChars = 512;
    const size_t cut = raw_url.find_first_of("?#");
    std::string_view base = raw_url.substr(0, cut);
    if (base.size() > 2048) base = base.substr(0, 2048);

    std::string out;
    out.reserve(std::min<size_t>(base.size(), kMaxUrlChars));

    const size_t scheme_pos = base.find("://");
    if (scheme_pos != std::string_view::npos) {
        const auto scheme = base.substr(0, scheme_pos);
        const auto rest = base.substr(scheme_pos + 3);
        const size_t path_pos = rest.find('/');
        auto authority = rest.substr(0, path_pos);
        const size_t at = authority.rfind('@');
        if (at != std::string_view::npos) {
            authority = authority.substr(at + 1);
        }
        auto append_clean = [&](std::string_view sv) {
            for (const char ch : sv) {
                if (out.size() >= kMaxUrlChars) break;
                if (ch >= '!' && ch <= '~') out.push_back(ch);
            }
        };
        append_clean(scheme);
        if (out.size() + 3 <= kMaxUrlChars) out.append("://");
        append_clean(authority);
        if (path_pos != std::string_view::npos) {
            append_clean(rest.substr(path_pos));
        }
    } else {
        for (const char ch : base) {
            if (out.size() >= kMaxUrlChars) break;
            if (ch >= '!' && ch <= '~') out.push_back(ch);
        }
    }
    return out;
}

void NetService::init_exported_api_table() {
    auto c_get_mode = []() -> ArkNetworkMode {
        auto* self = core::ServiceInstanceSlot<NetService>::get();
        return self ? self->network_mode() : ARK_NET_MODE_OFFICIAL;
    };
    auto c_set_mode = [](const char* owner_mod_id, ArkNetworkMode mode, char* err_buf, size_t err_cap) -> bool {
        auto* self = core::ServiceInstanceSlot<NetService>::get();
        if (!self) {
            copy_cstr_buf(err_buf, err_cap, "NetService unavailable");
            return false;
        }
        if (!owner_mod_id || !*owner_mod_id) {
            copy_cstr_buf(err_buf, err_cap, "owner_mod_id required");
            return false;
        }
        std::string err;
        const bool ok = self->set_network_mode(mode, err);
        if (!ok) copy_cstr_buf(err_buf, err_cap, err);
        return ok;
    };
    auto c_get_server_info = [](ArkNetServerInfo* out_info) -> bool {
        auto* self = core::ServiceInstanceSlot<NetService>::get();
        if (!self || !out_info) return false;
        const auto info = self->server_info();
        std::memset(out_info, 0, sizeof(*out_info));
        out_info->mode = info.mode;
        out_info->is_official = info.is_official ? 1u : 0u;
        out_info->has_community_profile = info.has_community_profile ? 1u : 0u;
        copy_cstr_buf(out_info->connected_url, sizeof(out_info->connected_url), info.connected_url);
        return true;
    };
    auto c_is_official_url = [](const char* url) -> bool {
        return url && NetService::is_official_url(url);
    };
    auto c_configure_community = [](const char* owner_mod_id, const ArkNetCommunityProfile* profile,
                                    bool activate, char* err_buf, size_t err_cap) -> bool {
        auto* self = core::ServiceInstanceSlot<NetService>::get();
        if (!self || !profile || !owner_mod_id) {
            copy_cstr_buf(err_buf, err_cap, "Invalid arguments or NetService unavailable");
            return false;
        }
        CommunityServerProfile p{};
        p.id = std::string(profile->id, strnlen(profile->id, sizeof(profile->id)));
        p.name = std::string(profile->name, strnlen(profile->name, sizeof(profile->name)));
        p.api_origin = std::string(profile->api_origin, strnlen(profile->api_origin, sizeof(profile->api_origin)));
        p.auth_origin = std::string(profile->auth_origin, strnlen(profile->auth_origin, sizeof(profile->auth_origin)));
        if (profile->from_api_origin[0] != '\0') {
            p.from_api_origin = std::string(profile->from_api_origin,
                                            strnlen(profile->from_api_origin, sizeof(profile->from_api_origin)));
        }
        if (profile->from_auth_origin[0] != '\0') {
            p.from_auth_origin = std::string(profile->from_auth_origin,
                                             strnlen(profile->from_auth_origin, sizeof(profile->from_auth_origin)));
        }
        p.allow_mod_endpoints = profile->allow_mod_endpoints != 0;
        p.allow_custom_song_scores = profile->allow_custom_song_scores != 0;
        p.allow_modified_gameplay_scores = profile->allow_modified_gameplay_scores != 0;
        p.allow_cloud_sync_custom_songs = profile->allow_cloud_sync_custom_songs != 0;
        std::string err;
        const bool ok = self->configure_community_server(owner_mod_id, std::move(p), activate, err);
        if (!ok) copy_cstr_buf(err_buf, err_cap, err);
        return ok;
    };
    auto c_get_community = [](ArkNetCommunityProfile* out_profile) -> bool {
        auto* self = core::ServiceInstanceSlot<NetService>::get();
        if (!self || !out_profile) return false;
        const auto prof = self->community_server_profile();
        if (!prof) return false;
        std::memset(out_profile, 0, sizeof(*out_profile));
        copy_cstr_buf(out_profile->id, sizeof(out_profile->id), prof->id);
        copy_cstr_buf(out_profile->name, sizeof(out_profile->name), prof->name);
        copy_cstr_buf(out_profile->api_origin, sizeof(out_profile->api_origin), prof->api_origin);
        copy_cstr_buf(out_profile->auth_origin, sizeof(out_profile->auth_origin), prof->auth_origin);
        copy_cstr_buf(out_profile->from_api_origin, sizeof(out_profile->from_api_origin), prof->from_api_origin);
        copy_cstr_buf(out_profile->from_auth_origin, sizeof(out_profile->from_auth_origin), prof->from_auth_origin);
        out_profile->allow_mod_endpoints = prof->allow_mod_endpoints ? 1u : 0u;
        out_profile->allow_custom_song_scores = prof->allow_custom_song_scores ? 1u : 0u;
        out_profile->allow_modified_gameplay_scores = prof->allow_modified_gameplay_scores ? 1u : 0u;
        out_profile->allow_cloud_sync_custom_songs = prof->allow_cloud_sync_custom_songs ? 1u : 0u;
        return true;
    };
    auto c_clear_community = [](const char* owner_mod_id) -> bool {
        auto* self = core::ServiceInstanceSlot<NetService>::get();
        return self && self->clear_community_server(owner_mod_id ? owner_mod_id : "");
    };
    auto c_register_route = [](const char* owner_mod_id, const char* from_prefix, const char* to_prefix,
                               char* err_buf, size_t err_cap) -> bool {
        auto* self = core::ServiceInstanceSlot<NetService>::get();
        if (!self || !owner_mod_id || !from_prefix || !to_prefix) {
            copy_cstr_buf(err_buf, err_cap, "Invalid arguments or NetService unavailable");
            return false;
        }
        std::string err;
        const bool ok = self->register_backend_route(owner_mod_id, from_prefix, to_prefix, err);
        if (!ok) copy_cstr_buf(err_buf, err_cap, err);
        return ok;
    };
    auto c_clear_routes = [](const char* owner_mod_id) -> size_t {
        auto* self = core::ServiceInstanceSlot<NetService>::get();
        return (self && owner_mod_id) ? self->clear_backend_routes(owner_mod_id) : 0u;
    };
    auto c_request = [](const char* owner_mod_id, const ArkNetRequestSpec* spec,
                        ArkNetResponseCallback on_complete, ArkNetProgressCallback on_progress,
                        void* user_data, char* err_buf, size_t err_cap) -> uint64_t {
        auto* self = core::ServiceInstanceSlot<NetService>::get();
        if (!self || !owner_mod_id || !spec) {
            copy_cstr_buf(err_buf, err_cap, "Invalid arguments or NetService unavailable");
            return 0;
        }
        NetRequest req{};
        if (spec->endpoint) req.endpoint = spec->endpoint;
        if (spec->url) req.url = spec->url;
        req.method = (spec->method && *spec->method) ? std::string(spec->method) : std::string("GET");
        if (spec->path) req.path = spec->path;
        if (spec->body && spec->body_len > 0) req.body.assign(spec->body, spec->body_len);
        if (spec->headers && spec->header_count > 0) {
            const uint32_t cnt = std::min<uint32_t>(spec->header_count, static_cast<uint32_t>(kMaxHeaders));
            req.headers.reserve(cnt);
            for (uint32_t i = 0; i < cnt; ++i) {
                if (spec->headers[i].name && spec->headers[i].value) {
                    req.headers.emplace_back(spec->headers[i].name, spec->headers[i].value);
                }
            }
        }
        if (spec->connect_timeout_ms > 0) req.connect_timeout_ms = spec->connect_timeout_ms;
        if (spec->read_timeout_ms > 0) req.read_timeout_ms = spec->read_timeout_ms;
        if (spec->total_timeout_ms > 0) req.total_timeout_ms = spec->total_timeout_ms;
        if (spec->max_body_bytes > 0) req.max_body_bytes = spec->max_body_bytes;
        req.follow_redirects = (spec->follow_redirects != 0);
        if (spec->max_redirects > 0) req.max_redirects = spec->max_redirects;
        if (spec->download_path) req.download_path = spec->download_path;
        if (spec->expected_sha256) req.expected_sha256 = spec->expected_sha256;

        ResponseCallback resp_cb;
        if (on_complete) {
            resp_cb = [on_complete, user_data](uint64_t req_id, const NetResponse& resp) {
                std::vector<ArkNetHeader> c_headers;
                c_headers.reserve(resp.headers.size());
                for (const auto& [k, v] : resp.headers) {
                    c_headers.push_back(ArkNetHeader{k.c_str(), v.c_str()});
                }
                ArkNetResponseView view{};
                view.request_id = req_id;
                view.status = resp.status;
                view.header_count = static_cast<uint32_t>(c_headers.size());
                view.body = resp.body.data();
                view.body_len = resp.body.size();
                view.error = resp.error.empty() ? nullptr : resp.error.c_str();
                view.final_url = resp.final_url.empty() ? nullptr : resp.final_url.c_str();
                view.downloaded_path = resp.downloaded_path.empty() ? nullptr : resp.downloaded_path.c_str();
                view.sha256 = resp.sha256.empty() ? nullptr : resp.sha256.c_str();
                view.bytes_received = resp.bytes_received;
                view.headers = c_headers.empty() ? nullptr : c_headers.data();
                on_complete(&view, user_data);
            };
        }
        ProgressCallback prog_cb;
        if (on_progress) {
            prog_cb = [on_progress, user_data](uint64_t req_id, uint64_t rx, int64_t total) {
                on_progress(req_id, rx, total, user_data);
            };
        }

        std::string err;
        const uint64_t id = self->submit(owner_mod_id, std::move(req), err, std::move(resp_cb), std::move(prog_cb));
        if (id == 0) copy_cstr_buf(err_buf, err_cap, err);
        return id;
    };
    auto c_cancel = [](const char* owner_mod_id, uint64_t request_id) -> bool {
        auto* self = core::ServiceInstanceSlot<NetService>::get();
        return self && self->cancel_request(owner_mod_id ? owner_mod_id : "", request_id);
    };
    auto c_unregister = [](const char* owner_mod_id) -> void {
        auto* self = core::ServiceInstanceSlot<NetService>::get();
        if (self && owner_mod_id) self->unregister_mod(owner_mod_id);
    };

    exported_api_ = idl::make_ArkNetAPI(
        c_get_mode, c_set_mode, c_get_server_info, c_is_official_url,
        c_configure_community, c_get_community, c_clear_community,
        c_register_route, c_clear_routes, c_request, c_cancel, c_unregister);
}

bool NetService::export_to_mod_bus(core::ModBus& mod_bus) {
    active_slot_guard_.bind(this);
    mod_bus_ = &mod_bus;
    return idl::export_api(mod_bus, exported_api_);
}

void NetService::unexport_from_mod_bus() {
    if (mod_bus_) {
        idl::unexport_api(*mod_bus_, exported_api_);
        mod_bus_ = nullptr;
    }
    active_slot_guard_.reset();
}

struct NetService::DetourSlots {
    struct ProcessResponseTag {
        using Service = NetService;
        static void invoke(NetService* self, ProcessResponseFn orig,
                           void* client, void* response, char* error_buf) {
            if (!orig) return;
            const auto start = std::chrono::steady_clock::now();
            orig(client, response, error_buf);
            const auto elapsed = std::chrono::duration<double, std::milli>(
                std::chrono::steady_clock::now() - start);
            if (self) self->record_native_response(response, elapsed.count());
        }
    };

    struct SendTag {
        using Service = NetService;
        static void invoke(NetService* self, SendFn orig, void* client, void* request) {
            if (self) self->rewrite_native_request_url(request);
            if (orig) orig(client, request);
        }
    };

    using ProcessResponsePool = core::TrampolineSlotPool<ProcessResponseTag, void(void*, void*, char*), 8>;
    using SendPool            = core::TrampolineSlotPool<SendTag, void(void*, void*), 8>;

    ProcessResponsePool::Lease process_response;
    SendPool::Lease send;
};

bool NetService::install_native_observer(const core::IBinaryImage& image,
                                         core::NativeHookRegistry& registry,
                                         core::ILogger* logger) {
    if (registry_hook_handle_ != 0) return true;
    bindings_.set_from_image(image);
    if (!registry.is_inline_hooking_available()) {
        return false;
    }

    auto slots = std::make_unique<DetourSlots>();
    slots->process_response = DetourSlots::ProcessResponsePool::acquire(this);
    if (!slots->process_response) {
        return false;
    }

    ArkHookResult res{};
    if (!registry.hook_inline_verified("ark:net_service",
                                       bindings::HttpClientSignatures::kProcessResponse,
                                       slots->process_response.fn_ptr(),
                                       100, &res, slots->process_response.next_slot_sink())) {
        if (logger) {
            logger->log(ARK_LOG_WARN, "NetService",
                        "Failed to install chained read-only HttpClient::processResponse observer");
        }
        return false;
    }

    registry_ = &registry;
    registry_hook_handle_ = res.handle;
    next_process_response_.store(res.next_fn_slot, std::memory_order_release);

    slots->send = DetourSlots::SendPool::acquire(this);
    if (slots->send) {
        ArkHookResult send_res{};
        if (registry.hook_inline_verified("ark:net_service",
                                          bindings::HttpClientSignatures::kSend,
                                          slots->send.fn_ptr(),
                                          kSendRouterHookPriority, &send_res, slots->send.next_slot_sink())) {
            send_registry_hook_handle_ = send_res.handle;
            next_send_.store(send_res.next_fn_slot, std::memory_order_release);
        } else {
            slots->send.release();
        }
    }

    slots_ = std::move(slots);

    if (logger) {
        logger->log(ARK_LOG_INFO, "NetService",
                    "Installed chained HttpClient::processResponse observer" +
                        std::string(has_native_router() ? " + HttpClient::send community router" : ""));
    }
    return true;
}

void NetService::uninstall_native_observer() {
    if (send_registry_hook_handle_ != 0 && registry_) {
        registry_->unhook(send_registry_hook_handle_, "ark:net_service");
    }
    if (registry_hook_handle_ != 0 && registry_) {
        registry_->unhook(registry_hook_handle_, "ark:net_service");
    }
    send_registry_hook_handle_ = 0;
    registry_hook_handle_ = 0;
    registry_ = nullptr;
    next_send_.store(nullptr, std::memory_order_release);
    next_process_response_.store(nullptr, std::memory_order_release);
    slots_.reset();
}

bool NetService::has_native_observer() const noexcept {
    return registry_hook_handle_ != 0 &&
           next_process_response_.load(std::memory_order_acquire) != nullptr;
}

bool NetService::has_native_router() const noexcept {
    return send_registry_hook_handle_ != 0 &&
           next_send_.load(std::memory_order_acquire) != nullptr;
}

std::vector<NativeHttpDiagnostic> NetService::native_diagnostics() const {
    std::lock_guard lock(mutex_);
    return {native_diagnostics_.begin(), native_diagnostics_.end()};
}

void NetService::record_native_response(void* response, double elapsed_ms) {
    if (!response) return;
    const bindings::HttpResponseView resp(response, bindings_.get());
    const auto req = resp.request();
    const bool succeed = resp.succeed();
    const int64_t status_code = resp.response_code();

    std::string method = "UNKNOWN";
    std::string redacted_url;
    std::string raw_url;
    if (req) {
        method = http_method_name(req.request_type());
        if (auto url_sv = req.url_view(); url_sv && !url_sv->empty()) {
            raw_url = std::string(*url_sv);
            redacted_url = redact_url(*url_sv);
        }
    }

    if (!raw_url.empty()) {
        observe_connected_server_url(raw_url);
    }

    std::lock_guard lock(mutex_);
    if (native_diagnostics_.size() >= kMaxNativeDiagnostics) {
        native_diagnostics_.pop_front();
    }
    native_diagnostics_.push_back(NativeHttpDiagnostic{
        next_native_id_++,
        std::move(method),
        std::move(redacted_url),
        static_cast<int32_t>(std::clamp<int64_t>(status_code, -1, 9999)),
        succeed,
        elapsed_ms,
    });
}

void NetService::rewrite_native_request_url(void* request) {
    if (!request) return;
    const bindings::HttpRequestView req(request, bindings_.get());
    auto url_sv = req.url_view();
    if (!url_sv || url_sv->empty()) return;

    std::string final_url(*url_sv);
    if (auto* assign_fn = bindings::GameStdStringBridge::bound_assign_fn()) {
        const auto rewritten = rewrite_url_if_routed(*url_sv);
        if (rewritten && !rewritten->empty() && rewritten->size() <= 4096) {
            if (auto* url_str = req.url_ptr()) {
                assign_fn(url_str, rewritten->data(), rewritten->size());
                final_url = *rewritten;
            }
        }
    }
    observe_connected_server_url(final_url);
}

} // namespace ark::runtime
