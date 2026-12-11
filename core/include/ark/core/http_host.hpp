#pragma once

#include <cstddef>
#include <string_view>

namespace ark::core {

[[nodiscard]] inline std::string_view normalize_dns_host(std::string_view host) noexcept {
    while (host.ends_with('.')) host.remove_suffix(1);
    return host;
}

[[nodiscard]] inline bool is_official_http_host(std::string_view host) noexcept {
    constexpr std::string_view domain = "lowiro.com";
    host = normalize_dns_host(host);
    if (host.size() < domain.size()) return false;
    const std::size_t offset = host.size() - domain.size();
    if (offset != 0 && host[offset - 1] != '.') return false;
    for (std::size_t i = 0; i < domain.size(); ++i) {
        const char ch = host[offset + i];
        if ((ch >= 'A' && ch <= 'Z' ? ch + ('a' - 'A') : ch) != domain[i]) return false;
    }
    return true;
}

} // namespace ark::core
