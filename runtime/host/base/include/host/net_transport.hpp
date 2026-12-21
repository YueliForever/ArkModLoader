#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "ark_api.h"

namespace ark::runtime {

inline std::string_view network_mode_name(ArkNetworkMode mode) noexcept {
    switch (mode) {
        case ARK_NET_MODE_OFFICIAL:  return "official";
        case ARK_NET_MODE_COMMUNITY: return "community";
        case ARK_NET_MODE_OFFLINE:   return "offline";
    }
    return "official";
}

struct NetRequest {
    std::string endpoint;
    std::string method = "GET";
    std::string path;
    std::string body;

    /* Extended HTTP & streaming download options */
    std::string url; /* Optional full dynamic non-official URL (overrides endpoint+path) */
    std::vector<std::pair<std::string, std::string>> headers;
    bool follow_redirects = true;
    uint32_t max_redirects = 5;
    uint32_t connect_timeout_ms = 10000;
    uint32_t read_timeout_ms = 30000;
    uint32_t total_timeout_ms = 0;     /* Select the overall budget for HTTP or streaming at admission. */
    size_t max_body_bytes = 0;         /* Zero selects the transport default for memory or disk. */
    std::string download_path;         /* Non-empty: stream body directly to disk via atomic rename */
    std::string expected_sha256;       /* Optional lowercase hex SHA-256 verification for downloads */
    std::function<void(uint64_t bytes_received, int64_t total_bytes)> on_progress;
    std::shared_ptr<std::atomic<bool>> cancel_flag;
    uint32_t max_retries = 0;          /* Opt in for GET and HEAD. Never replay remote writes. */
    size_t expected_bytes = 0;         /* Exact file size from a resource manifest. Zero means unknown. */
};

struct NetResponse {
    int32_t status = 0;
    std::string body;
    std::string error;

    /* Extended response metadata */
    std::vector<std::pair<std::string, std::string>> headers;
    std::string final_url;
    std::string downloaded_path;
    uint64_t bytes_received = 0;
    std::string sha256;
    std::vector<std::string> set_cookies;  /* Preserve repeated headers for session clients. */
    uint32_t attempts = 1;
    bool transient_error = false;      /* Set by the transport on connection loss or timeout. */
};

using NetTransport = std::function<NetResponse(const std::string& url, const NetRequest&)>;

} // namespace ark::runtime
