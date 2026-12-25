#include "net_service/net_service.hpp"
#include "net_service/net_service_internal.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>

#include "ark/core/crypto.hpp"
#include "ark/core/http_host.hpp"
#include "storage_service/mod_storage_port.hpp"

namespace ark::runtime {

using namespace net_detail;

namespace {

constexpr std::string_view kCommunityRouteOwner = "__community_profile__";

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
    if (ip[0] == 0) return true;                                  // 0.0.0.0/8 "this network"
    if (ip[0] == 127) return true;                                // 127.0.0.0/8 loopback
    if (ip[0] == 10) return true;                                 // 10.0.0.0/8 RFC 1918
    if (ip[0] == 100 && ip[1] >= 64 && ip[1] <= 127) return true; // 100.64.0.0/10 CGNAT (RFC 6598)
    if (ip[0] == 172 && ip[1] >= 16 && ip[1] <= 31) return true;  // 172.16.0.0/12 RFC 1918
    if (ip[0] == 192 && ip[1] == 168) return true;                // 192.168.0.0/16 RFC 1918
    if (ip[0] == 169 && ip[1] == 254) return true;                // 169.254.0.0/16 link-local / metadata
    if (ip[0] >= 224) return true;                                // 224.0.0.0/4 multicast + 240.0.0.0/4 reserved
    return false;
}

bool is_localhost_name(std::string_view host) noexcept {
    if (equals_ascii_ci(host, "localhost")) return true;
    constexpr std::string_view kSuffix = ".localhost";
    return host.size() > kSuffix.size() &&
           equals_ascii_ci(host.substr(host.size() - kSuffix.size()), kSuffix);
}

bool is_private_or_loopback_host_impl(std::string_view host) noexcept {
    host = core::normalize_dns_host(host);
    if (is_localhost_name(host)) return true;
    uint8_t ip[4]{};
    if (parse_ipv4_octets(host, ip)) return is_local_ipv4(ip);

    uint16_t address[8]{};
    if (!parse_ipv6_address(host, address)) return false;
    // fc00::/7 (ULA), fe80::/10 (link-local), fec0::/10 (site-local), ff00::/8 (multicast)
    if ((address[0] & 0xfe00u) == 0xfc00u ||
        (address[0] & 0xffc0u) == 0xfe80u ||
        (address[0] & 0xffc0u) == 0xfec0u ||
        (address[0] & 0xff00u) == 0xff00u) {
        return true;
    }
    // 64:ff9b::/96 (NAT64 well-known prefix) and 64:ff9b:1::/48 (local-use NAT64)
    if (address[0] == 0x0064u && address[1] == 0xff9bu &&
        ((address[2] == 0 && address[3] == 0 && address[4] == 0 && address[5] == 0) ||
         address[2] == 0x0001u)) {
        return true;
    }
    if (std::any_of(address, address + 5, [](auto group) { return group != 0; })) return false;
    // :: (unspecified), ::1 (loopback), ::a.b.c.d (IPv4-compatible IPv6 such as [::127.0.0.1])
    if (address[5] == 0) {
        if (address[6] == 0 && address[7] <= 1) return true;
        const uint8_t compat[4]{static_cast<uint8_t>(address[6] >> 8), static_cast<uint8_t>(address[6]),
                                static_cast<uint8_t>(address[7] >> 8), static_cast<uint8_t>(address[7])};
        return is_local_ipv4(compat);
    }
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


} // namespace

namespace net_detail {

bool valid_path(std::string_view path, bool allow_percent_encoding) noexcept {
    // Signed CDN links often carry long policy and signature parameters.
    const size_t limit = allow_percent_encoding ? 16384u : 2048u;
    if (path.empty() || path.size() > limit || path.front() != '/' || path.starts_with("//")) return false;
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

static bool is_official_api_host(std::string_view host) noexcept {
    constexpr std::string_view kSuffix = ".lowiro.com";
    if (!host.ends_with(kSuffix)) return false;
    const auto sub = host.substr(0, host.size() - kSuffix.size());
    return sub == "arcapi" || sub.starts_with("arcapi-");
}

static bool is_official_auth_host(std::string_view host) noexcept {
    constexpr std::string_view kSuffix = ".lowiro.com";
    if (!host.ends_with(kSuffix)) return false;
    const auto sub = host.substr(0, host.size() - kSuffix.size());
    return sub == "auth" || sub.starts_with("auth-");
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
static std::string_view strip_official_api_version_prefix(std::string_view remainder,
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


bool is_private_or_loopback_host(std::string_view host) noexcept {
    return is_private_or_loopback_host_impl(host);
}

bool is_valid_dynamic_url_syntax(std::string_view url, bool allow_private_or_http) noexcept {
    if (url.empty() || url.size() > 16384) return false;
    if (NetService::is_official_url(url)) return false;
    const bool secure = url.starts_with("https://");
    if (!secure && (!allow_private_or_http || !url.starts_with("http://"))) return false;
    const auto without_scheme = url.substr(secure ? 8 : 7);
    const size_t delim = without_scheme.find_first_of("/?#");
    const auto authority = without_scheme.substr(0, delim);
    std::string_view host;
    std::string_view port;
    if (!split_authority(authority, host, port)) return false;
    if (!valid_host_token(host) || !valid_port(port)) return false;
    const bool is_private = is_private_or_loopback_host_impl(host);
    if (!allow_private_or_http && is_private) return false;
    if (!secure && !is_private) return false;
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

} // namespace net_detail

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
    if (!secure && !is_private_or_loopback_host_impl(host)) return false;
    if (path_start == std::string_view::npos) return true;
    if (url.find('?') != std::string_view::npos || url.find('#') != std::string_view::npos) return false;
    return valid_path(without_scheme.substr(path_start), false);
}

bool NetService::is_valid_dynamic_url(std::string_view url) noexcept {
    return is_valid_dynamic_url_syntax(url, /*allow_private_or_http=*/false);
}

bool NetService::may_forward_header(std::string_view name) noexcept {
    // A mod may use any header for its session token. A cross-origin CDN hop
    // receives only representation and cache/range headers.
    for (const auto safe : {"Accept", "Accept-Encoding", "Accept-Language", "User-Agent", "Range",
                            "If-Range", "If-None-Match", "If-Modified-Since", "Cache-Control"}) {
        if (equals_ascii_ci(name, safe)) return true;
    }
    return false;
}

bool NetService::is_allowed_redirect(std::string_view initial_url, std::string_view next_url) noexcept {
    if (is_official_url(next_url)) return false;
    if (initial_url.starts_with("https://") && !next_url.starts_with("https://")) return false;
    const bool init_private = is_private_or_loopback_host_impl(net_detail::extract_host_lowercase(initial_url));
    if (!is_valid_dynamic_url_syntax(next_url, /*allow_private_or_http=*/init_private)) return false;
    const bool next_private = is_private_or_loopback_host_impl(net_detail::extract_host_lowercase(next_url));
    return !next_private || init_private;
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


bool NetService::configure_community_server(std::string_view owner,
                                            CommunityServerProfile profile,
                                            bool activate,
                                            std::string& error,
                                            bool lock_mode) {
    const bool is_user_cfg = (!core::current_owner() && owner == "__user_config__");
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
        if (community_mode_locked_ && core::resource_key(owner) != community_mode_lock_owner_) {
            error = "community profile is locked by its current owner";
            return false;
        }
        if (!track_owner(owner, error, true)) return false;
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
            community_mode_lock_owner_ = core::resource_key(owner);
        }
        community_uses_default_api_ = use_default_api;
        community_uses_default_auth_ = use_default_auth;
        profile.from_api_origin = use_default_api ? default_official_api_origin_ : normalize_prefix(profile.from_api_origin);
        profile.from_auth_origin = use_default_auth ? default_official_auth_origin_ : normalize_prefix(profile.from_auth_origin);

        community_profile_ = std::move(profile);
        community_profile_owner_ = core::resource_key(owner);
        if (activate) {
            network_mode_.store(ARK_NET_MODE_COMMUNITY, std::memory_order_release);
            server_is_official_.store(false, std::memory_order_release);
            auto_detected_community_ = false;
            connected_server_url_ = community_profile_->api_origin;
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
    if (const auto& token = core::current_owner(); token && !token->permits(ARK_CAP_NET_ROUTE)) {
        error = "Missing network routing capability";
        return false;
    }
    PendingMap retired;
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
            detach_routes_locked(true, retired);
            server_is_official_.store(true, std::memory_order_release);
        } else if (mode == ARK_NET_MODE_COMMUNITY) {
            server_is_official_.store(false, std::memory_order_release);
            if (community_profile_) connected_server_url_ = community_profile_->api_origin;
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
    retire(retired);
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
        if (const auto& token = core::current_owner(); token && (!token->active() || token->mod_id != owner)) return false;
        if (community_mode_locked_ && core::resource_key(owner) != community_mode_lock_owner_) return false;
        if (!owner.empty() && (core::current_owner() || owner != "__user_config__") && community_profile_owner_ != core::resource_key(owner)) {
            return false;
        }
        community_profile_.reset();
        community_profile_owner_.clear();
        if (core::resource_key(owner) == community_mode_lock_owner_) {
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


namespace {

bool is_recognized_game_api_path(std::string_view url) noexcept {
    const size_t scheme = url.find("://");
    if (scheme == std::string_view::npos) return false;
    const size_t slash = url.find('/', scheme + 3);
    if (slash == std::string_view::npos) return false;
    std::string_view path = url.substr(slash);
    if (const size_t cut = path.find_first_of("?#"); cut != std::string_view::npos) {
        path = path.substr(0, cut);
    }
    static constexpr std::string_view kApiSegments[] = {
        "/compose", "/score/", "/user/", "/auth/", "/game/",
        "/world/", "/pack/", "/friend/", "/purchase/", "/serve/",
        "/oauth/", "/account/", "/aggregate",
    };
    for (std::string_view seg : kApiSegments) {
        if (path.find(seg) != std::string_view::npos) return true;
    }
    return false;
}

} // namespace

void NetService::observe_connected_server_url(std::string_view actual_url) {
    if (actual_url.empty()) return;
    const std::string host = net_detail::extract_host_lowercase(actual_url);
    if (host.empty()) return;

    const bool detected_official = core::is_official_http_host(host);
    const std::string redacted = redact_url(actual_url);

    NetworkModeChangedCallback mode_cb;
    ServerEnvironmentChangedCallback env_cb;
    std::optional<CommunityServerProfile> prof_snap;
    ArkNetworkMode next_mode = ARK_NET_MODE_OFFICIAL;
    bool mode_changed = false;
    bool env_changed = false;

    {
        std::lock_guard lock(mutex_);
        // Only recognize official *.lowiro.com endpoints, explicitly configured community
        // origins/backend routes, or known game API paths. Random third-party HTTP calls
        // must never passively flip OFFICIAL -> COMMUNITY or weaken OFFLINE isolation.
        if (!detected_official) {
            const bool known_game_endpoint =
                matches_configured_community_origin_locked(actual_url) ||
                is_recognized_game_api_path(actual_url);
            if (!known_game_endpoint) {
                return;
            }
        }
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


bool NetService::is_official_url(std::string_view url) noexcept {
    const std::string host = extract_host_lowercase(url);
    return !host.empty() && core::is_official_http_host(host);
}


bool NetService::register_backend_route(std::string_view owner,
                                        std::string_view from_prefix,
                                        std::string_view to_prefix,
                                        std::string& error) {
    const bool is_user_cfg = (!core::current_owner() && owner == "__user_config__");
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
    if (core::is_official_http_host(extract_host_lowercase(norm_to))) {
        error = "routing destination must not target official lowiro.com hosts";
        return false;
    }
    std::lock_guard lock(mutex_);
    if (!track_owner(owner, error)) return false;
    for (auto& existing : backend_routes_) {
        if (existing.owner == owner && existing.owner_id == caller_id() && existing.from_prefix == norm_from) {
            existing.to_prefix = norm_to;
            has_backend_routes_.store(true, std::memory_order_release);
            return true;
        }
    }
    const size_t owned = static_cast<size_t>(std::count_if(
        backend_routes_.begin(), backend_routes_.end(),
        [owner](const BackendRouteSpec& r) { return r.owner == owner && r.owner_id == caller_id(); }));
    if (owned >= kMaxBackendRoutesPerMod) {
        error = "backend route limit reached";
        return false;
    }
    backend_routes_.push_back({std::string(owner), norm_from, norm_to, caller_id()});
    has_backend_routes_.store(true, std::memory_order_release);
    return true;
}

size_t NetService::clear_backend_routes(std::string_view owner) {
    if (const auto& token = core::current_owner(); token &&
        (token->mod_id != owner || !token->permits(ARK_CAP_NET_ROUTE))) return 0;
    std::lock_guard lock(mutex_);
    const size_t before = backend_routes_.size();
    std::erase_if(backend_routes_, [owner](const BackendRouteSpec& r) { return r.owner == owner && r.owner_id == caller_id(); });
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


} // namespace ark::runtime
