#include "net_service/net_service.hpp"
#include "net_service/net_service_internal.hpp"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>

#include "ark/core/crypto.hpp"
#include "ark/core/fs_utf8.hpp"
#include "host/registry_port.hpp"
#include "storage_service/mod_storage_port.hpp"

namespace ark::runtime {

using namespace net_detail;

namespace {

constexpr size_t kMaxRequests = 128;
constexpr size_t kMaxRequestsPerMod = MainThreadDispatcher::kRequestsPerInstance;
constexpr size_t kMaxMocksPerMod = 16;
constexpr size_t kMaxDiagnosticsPerMod = 64;
constexpr size_t kMaxHeaderBytes = 8192;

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
        // Basic syntax check here; private/loopback SSRF policy (with explicit community
        // server exception) is enforced under mutex_ inside submit_impl().
        return is_valid_dynamic_url_syntax(request.url, /*allow_private_or_http=*/true) &&
               !NetService::is_official_url(request.url);
    }
    return is_valid_registry_local_name(request.endpoint) && valid_path(request.path, true);
}

void wipe_string(std::string& s) noexcept {
    volatile char* p = s.data();
    for (size_t i = 0; i < s.size(); ++i) p[i] = '\0';
    s.clear();
}

bool is_blocked_download_extension(const std::filesystem::path& p) {
    std::string ext = core::path_to_generic_utf8(p.extension());
    for (char& c : ext) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + ('a' - 'A'));
    }
    static constexpr std::string_view kBlocked[] = {
        ".so", ".dylib", ".dll", ".dex", ".odex", ".vdex", ".apk", ".jar",
        ".elf", ".oat", ".wasm", ".exe", ".bat", ".cmd", ".ps1", ".sh"
    };
    for (std::string_view b : kBlocked) {
        if (ext == b) return true;
    }
    return false;
}

bool has_executable_magic(const std::filesystem::path& file_path) {
    std::ifstream in(file_path, std::ios::binary);
    if (!in) return false;
    unsigned char hdr[4]{};
    in.read(reinterpret_cast<char*>(hdr), 4);
    const auto n = in.gcount();
    if (n >= 2 && hdr[0] == 'M' && hdr[1] == 'Z') return true; // PE/DLL/EXE
    if (n < 4) return false;
    if (hdr[0] == 0x7Fu && hdr[1] == 'E' && hdr[2] == 'L' && hdr[3] == 'F') return true; // ELF
    if (hdr[0] == 'd' && hdr[1] == 'e' && hdr[2] == 'x' && hdr[3] == '\n') return true;  // DEX
    if (hdr[0] == 'v' && hdr[1] == 'd' && hdr[2] == 'e' && hdr[3] == 'x') return true;   // VDEX
    if (hdr[0] == 0x00u && hdr[1] == 'a' && hdr[2] == 's' && hdr[3] == 'm') return true; // Wasm
    const uint32_t m = (static_cast<uint32_t>(hdr[0]) << 24) |
                       (static_cast<uint32_t>(hdr[1]) << 16) |
                       (static_cast<uint32_t>(hdr[2]) << 8) |
                       static_cast<uint32_t>(hdr[3]);
    return m == 0xFEEDFACEu || m == 0xCEFAEDFEu ||
           m == 0xFEEDFACFu || m == 0xCFFAEDFEu ||
           m == 0xCAFEBABEu || m == 0xBEBAFECAu;
}

bool has_symlink_component_within_root(const std::filesystem::path& target,
                                       const std::filesystem::path& root) {
    std::error_code ec;
    const auto st = std::filesystem::symlink_status(target, ec);
    if (!ec && std::filesystem::is_symlink(st)) return true;
    const auto canon_root = std::filesystem::weakly_canonical(root, ec);
    if (ec || canon_root.empty()) return true;
    std::filesystem::path cur = target.parent_path();
    for (int depth = 0; depth < 64 && !cur.empty(); ++depth) {
        const auto pst = std::filesystem::symlink_status(cur, ec);
        if (!ec && std::filesystem::is_symlink(pst)) return true;
        const auto cur_canon = std::filesystem::weakly_canonical(cur, ec);
        if (!ec && cur_canon == canon_root) break;
        const auto next = cur.parent_path();
        if (next == cur) break;
        cur = next;
    }
    return false;
}

bool url_matches_origin_prefix(std::string_view url, std::string_view origin) noexcept {
    if (origin.empty() || url.size() < origin.size()) return false;
    std::string_view clean_origin = origin;
    while (clean_origin.ends_with('/')) clean_origin.remove_suffix(1);
    if (clean_origin.empty() || url.size() < clean_origin.size()) return false;
    if (!equals_ascii_ci(url.substr(0, clean_origin.size()), clean_origin)) return false;
    if (url.size() == clean_origin.size()) return true;
    const char next = url[clean_origin.size()];
    return next == '/' || next == '?' || next == '#';
}


std::optional<std::chrono::milliseconds> retry_delay(const NetResponse& response, uint32_t attempt) {
    if (!response.transient_error && response.status != 408 && response.status != 429 &&
        response.status != 500 && response.status != 502 && response.status != 503 && response.status != 504)
        return std::nullopt;
    auto delay = std::chrono::milliseconds(500u << (attempt - 1));
    for (const auto& [key, value] : response.headers) {
        if (!equals_ascii_ci(key, "Retry-After")) continue;
        uint32_t seconds = 0;
        const auto end = value.data() + value.size();
        const auto parsed = std::from_chars(value.data(), end, seconds);
        // An unsupported HTTP-date must not cause an earlier retry.
        if (parsed.ec != std::errc{} || parsed.ptr != end || seconds > NetService::kMaxTotalTimeoutMs / 1000)
            return std::nullopt;
        delay = std::max(delay, std::chrono::milliseconds(1000u * seconds));
    }
    return delay;
}

bool complete_download(const NetRequest& request, const NetResponse& response, uint64_t size) {
    if (request.expected_bytes && size != request.expected_bytes) return false;
    std::optional<uint64_t> expected;
    bool encoded = false;
    for (const auto& [key, value] : response.headers) {
        if (equals_ascii_ci(key, "Content-Encoding") && !equals_ascii_ci(value, "identity")) encoded = true;
        if (!equals_ascii_ci(key, "Content-Length")) continue;
        uint64_t length = 0;
        const auto end = value.data() + value.size();
        const auto parsed = std::from_chars(value.data(), end, length);
        if (parsed.ec != std::errc{} || parsed.ptr != end || (expected && *expected != length)) return false;
        expected = length;
    }
    // Native transports may return decoded bytes while retaining the wire length.
    return encoded || !expected || size == *expected;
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


} // namespace

bool NetService::matches_configured_community_origin_locked(std::string_view url) const {
    if (community_profile_) {
        if (url_matches_origin_prefix(url, community_profile_->api_origin) ||
            url_matches_origin_prefix(url, community_profile_->auth_origin)) {
            return true;
        }
    }
    for (const auto& r : backend_routes_) {
        if (url_matches_origin_prefix(url, r.to_prefix)) return true;
    }
    return false;
}

bool NetService::validate_download_path_locked(std::string_view owner,
                                               std::string_view path,
                                               std::string& error,
                                               const core::OwnerToken* explicit_owner) const {
    if (path.empty()) return true;
    if (writes_paused_checker_ && writes_paused_checker_()) {
        error = "downloads are paused while backup/restore is active";
        return false;
    }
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
    const core::OwnerToken& token = explicit_owner ? *explicit_owner : core::current_owner();
    const bool allow_native_binary_artifact =
        (token && token->active() &&
         (token->authority == core::Authority::FirstParty || token->authority == core::Authority::Manager)) ||
        (!token && (owner == "ark.updater" || owner == "ark.mod_manager"));
    if (!allow_native_binary_artifact && is_blocked_download_extension(p)) {
        error = "download_path uses a blocked executable extension";
        return false;
    }
    if (allowed_download_roots_.empty()) {
        error = "download_path rejected: no allowed download roots configured";
        return false;
    }

    const bool is_unprivileged_mod = token && !allow_native_binary_artifact;
    if (is_unprivileged_mod && !user_mod_data_root_.empty()) {
        const std::string_view owner_id = token->mod_id.empty() ? owner : std::string_view(token->mod_id);
        if (!is_valid_storage_mod_id(owner_id)) {
            error = "invalid mod id for download confinement";
            return false;
        }
        const auto mod_files = core::path_from_utf8(user_mod_data_root_) /
                               core::path_from_utf8(owner_id) / "files";
        if (!is_path_inside_root(p, mod_files) || has_symlink_component_within_root(p, mod_files)) {
            error = "download_path must reside inside the owning mod's private files directory";
            return false;
        }
        return true;
    }

    bool inside_any = false;
    for (const auto& root : allowed_download_roots_) {
        const auto root_path = core::path_from_utf8(root);
        if (is_path_inside_root(p, root_path) && !has_symlink_component_within_root(p, root_path)) {
            inside_any = true;
            break;
        }
    }
    if (!inside_any) {
        error = "download_path must reside inside an allowed mod data or cache directory";
        return false;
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
    const auto mod_id = core::resource_key(owner);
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
    if (!track_owner(owner, error)) return false;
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
    if (request.max_retries > kMaxRetries ||
        (request.max_retries && request.method != "GET" && request.method != "HEAD")) {
        error = "max_retries requires GET or HEAD and must be between 0 and 3";
        return 0;
    }
    if (request.expected_bytes && (request.download_path.empty() ||
                                   request.expected_bytes > download_limit(request.max_body_bytes))) {
        error = "expected_bytes requires a download within the size limit";
        return 0;
    }
    if (!request.download_path.empty() && request.method == "HEAD") {
        error = "use request for HEAD metadata";
        return 0;
    }
    return submit_impl(owner, std::move(request), error, std::move(on_complete), std::move(on_progress), {});
}

int64_t NetService::unix_time() noexcept {
    return std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
}

uint64_t NetService::credential(std::string_view owner, NetCredentialSpec spec, std::string& error,
                                ResponseCallback on_complete) {
    if (!credentials_) {
        error = "credential_store_unavailable";
        return 0;
    }
    if (spec.origin.ends_with('/')) spec.origin.pop_back();
    for (char& c : spec.origin) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + ('a' - 'A'));
    if (!is_valid_storage_mod_id(owner) || !spec.origin.starts_with("https://") ||
        spec.origin.find_first_of("/?#", 8) != std::string::npos ||
        !is_valid_dynamic_url(spec.origin) || !is_valid_registry_local_name(spec.slot) ||
        (spec.op != "load" && spec.op != "save" && spec.op != "clear") ||
        spec.value.size() > kMaxCredentialBytes || (spec.op == "save") != !spec.value.empty()) {
        error = "invalid credential operation, HTTPS origin, slot or value";
        return 0;
    }
    if (spec.origin.ends_with(":443")) spec.origin.resize(spec.origin.size() - 4);
    const std::string scope = std::string(owner) + "\n" + spec.origin + "\n" + spec.slot;
    NetRequest request;
    request.method = std::move(spec.op);
    request.body = std::move(spec.value);
    return submit_impl(owner, std::move(request), error, std::move(on_complete), {},
                       core::crypto::sha256_hex(scope.data(), scope.size()));
}

uint64_t NetService::submit_impl(std::string_view owner, NetRequest request, std::string& error,
                                 ResponseCallback on_complete, ProgressCallback on_progress,
                                 std::string credential_key) {
    const std::string mod_id(owner);
    const bool is_dynamic_url = !request.url.empty();
    const std::string mock_ep = is_dynamic_url ? std::string("__url__") : request.endpoint;
    const std::string mock_path = is_dynamic_url ? request.url : request.path;
    if (!request.cancel_flag) {
        request.cancel_flag = std::make_shared<std::atomic<bool>>(false);
    }

    uint64_t id = 0;
    PendingMap released;
    {
        std::lock_guard lock(mutex_);
        for (auto it = pending_.begin(); it != pending_.end();) {
            const auto& ticket = it->second.request;
            // A standalone polling client has no mandatory frame pump.
            if (ticket.released() || (ticket.terminal() && !ticket.receipt())) {
                released.insert(pending_.extract(it++));
            } else ++it;
        }
        if (!validate_download_path_locked(owner, request.download_path, error)) {
            return 0;
        }
        if (is_dynamic_url && !is_valid_dynamic_url(request.url) &&
            !matches_configured_community_origin_locked(request.url)) {
            error = "dynamic URL targets a blocked private/loopback/reserved host";
            return 0;
        }
        std::string destination_key;
        if (!request.download_path.empty()) {
            std::error_code ec;
            const auto path = std::filesystem::absolute(core::path_from_utf8(request.download_path), ec);
            if (!ec) destination_key = core::path_to_generic_utf8(std::filesystem::weakly_canonical(path, ec));
            if (ec || destination_key.empty()) {
                error = "invalid download destination";
                return 0;
            }
            // Normalize ASCII case for the concurrency lock key so case-insensitive
            // filesystems cannot race on aliased destination paths.
            for (char& c : destination_key) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + ('a' - 'A'));
            for (const auto& [_, item] : pending_) {
                if (item.destination_key == destination_key && !item.request.terminal()) {
                    error = "download_destination_busy";
                    return 0;
                }
            }
        }
        auto* dispatcher = main_thread_.load(std::memory_order_acquire);
        if ((on_complete || on_progress) && !dispatcher) {
            error = "MainThreadDispatcher is required for async network callbacks";
            return 0;
        }
        if (!dispatcher) {
            if (!polling_dispatcher_) polling_dispatcher_ = std::make_unique<MainThreadDispatcher>();
            dispatcher = polling_dispatcher_.get();
        }
        if (stopping_ || pending_.size() >= kMaxRequests || jobs_.size() >= kMaxRequests ||
            std::count_if(pending_.begin(), pending_.end(), [&mod_id](const auto& entry) {
                return entry.second.owner == mod_id && core::same_owner(entry.second.request.owner());
            }) >= static_cast<std::ptrdiff_t>(kMaxRequestsPerMod)) {
            error = "network request limit reached";
            return 0;
        }

        const auto fallback = request.download_path.empty() ? 120000u : 600000u;
        request.total_timeout_ms = std::clamp(request.total_timeout_ms ? request.total_timeout_ms : fallback,
                                               1000u, kMaxTotalTimeoutMs);
        const auto budget = std::chrono::milliseconds(request.total_timeout_ms);
        const auto deadline = Clock::now() + budget;
        auto admit = [&](bool routed) -> AsyncRequest {
            if (!track_owner(owner, error)) return {};
            auto ticket = dispatcher->accept_request(owner, credential_key.empty() ? "net.http" : "net.credential", budget,
                                                     request.cancel_flag);
            if (!ticket) {
                error = "Network completion capacity reached";
                return {};
            }
            const auto subscription = on_complete
                ? ticket.subscribe([this, alive = alive_](const RequestReceipt& receipt) {
                    if (alive->load(std::memory_order_acquire)) deliver_response(receipt);
                }) : 0;
            if (on_complete && !subscription) {
                ticket.retire();
                error = "Network completion unavailable";
                return {};
            }
            Pending entry{mod_id, routed, ticket, subscription, std::move(on_complete), std::move(on_progress),
                          std::nullopt, !credential_key.empty(), std::move(destination_key), {}};
            entry.progress.max_attempts = request.max_retries + 1;
            if (request.expected_bytes) entry.progress.total_bytes = static_cast<int64_t>(request.expected_bytes);
            pending_.emplace(ticket.id(), std::move(entry));
            return ticket;
        };

        if (!credential_key.empty()) {
            if (!ensure_workers_started_locked(true)) {
                error = "credential_worker_unavailable";
                return 0;
            }
            auto ticket = admit(false);
            if (!ticket) return 0;
            jobs_.push_back({ticket, {}, std::move(request), deadline, std::move(credential_key)});
            wake_.notify_one();
            return ticket.id();
        }

        auto enqueue_live = [&](std::string target_url, bool allow_private) -> uint64_t {
            if (!transport_) {
                error = "network transport is unavailable";
                return 0;
            }
            if (is_official_url(target_url)) {
                error = "mod HTTP requests must NEVER target official lowiro.com hosts";
                return 0;
            }
            if (!allow_private && !is_valid_dynamic_url(target_url)) {
                error = "URL targets a blocked private/loopback/reserved host";
                return 0;
            }
            if (!ensure_workers_started_locked(false)) {
                error = "network_worker_unavailable";
                return 0;
            }
            const auto ticket = admit(true);
            if (!ticket) return 0;
            request.on_progress = [this, ticket, alive = alive_](uint64_t received, int64_t total) {
                if (alive->load(std::memory_order_acquire)) enqueue_progress(ticket, received, total);
            };
            jobs_.push_back({ticket, std::move(target_url), std::move(request), deadline, {}, {}, 1, allow_private, mod_id});
            wake_.notify_one();
            return ticket.id();
        };

        auto dispatch_mock = [&](const char* missing_msg) -> uint64_t {
            auto mock = mocks_.find({core::resource_key(owner), mock_ep, request.method, mock_path});
            if (mock == mocks_.end() && core::current_owner())
                mock = mocks_.find({mod_id, mock_ep, request.method, mock_path});
            if (mock == mocks_.end()) {
                error = missing_msg;
                return 0;
            }
            auto ticket = admit(false);
            if (!ticket) return 0;
            complete_locked(ticket, request, mock->second, 0.0, true);
            return ticket.id();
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
                const bool allow_private =
                    !is_dynamic_url || matches_configured_community_origin_locked(target_url);
                return enqueue_live(std::move(target_url), allow_private);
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
                const bool allow_private = matches_configured_community_origin_locked(request.url);
                return enqueue_live(request.url, allow_private);
            }
            const auto endpoint = endpoints_.find({mod_id, request.endpoint});
            if (endpoint == endpoints_.end()) {
                error = "endpoint is unavailable or absent from the user configuration";
                return 0;
            }
            return enqueue_live(endpoint->second + request.path, /*allow_private=*/true);
        }
    }
    return id;
}

bool NetService::cancel_request(std::string_view owner, uint64_t id) {
    PendingMap::node_type entry;
    AsyncRequest request;
    {
        std::lock_guard lock(mutex_);
        const auto it = pending_.find(id);
        if (it == pending_.end() || !core::same_owner(it->second.request.owner()) ||
            (!owner.empty() && it->second.owner != owner)) return false;
        request = it->second.request;
    }
    // A write already handed to the remote server, or a rename already
    // committed, must keep tracking its real response.
    if (request.cancel() != RequestCancel::Cancelled) return false;
    {
        std::lock_guard lock(mutex_);
        entry = pending_.extract(id);
        std::erase_if(jobs_, [id](const Job& job) { return job.ticket.id() == id; });
    }
    // The legacy callback is silent on cancellation. Other subscribers
    // retain the terminal record and get their own cancellation notification.
    if (entry && entry.mapped().subscription) request.unsubscribe(entry.mapped().subscription);
    return true;
}

void NetService::retire(PendingMap& retired) {
    for (auto& [_, pending] : retired) {
        if (pending.credential && pending.response) wipe_string(pending.response->body);
        pending.request.retire();
    }
}

void NetService::detach_routes_locked(bool routed, PendingMap& retired) {
    for (auto it = pending_.begin(); it != pending_.end();) {
        if (!it->second.credential && it->second.routed == routed) retired.insert(pending_.extract(it++));
        else ++it;
    }
    if (routed) std::erase_if(jobs_, [](const Job& job) { return job.credential_key.empty(); });
}

std::optional<NetProgress> NetService::progress(std::string_view owner, uint64_t id, std::string& error) const {
    std::lock_guard lock(mutex_);
    const auto it = pending_.find(id);
    if (it == pending_.end() || it->second.owner != owner || it->second.credential ||
        !core::same_owner(it->second.request.owner()) || it->second.request.released()) {
        error = "unknown_request";
        return std::nullopt;
    }
    const auto& entry = it->second;
    auto out = entry.progress;
    const auto now = Clock::now();
    if (entry.request.terminal()) {
        const auto receipt = entry.request.receipt();
        if (!receipt) {
            error = "unknown_request";
            return std::nullopt;
        }
        out.state = receipt->phase == RequestPhase::Succeeded && entry.response &&
                    entry.response->status >= 200 && entry.response->status < 300 ? "completed" : "failed";
    }
    if (out.state == "retrying") {
        out.retry_in_ms = std::max<int64_t>(0,
            std::chrono::duration_cast<std::chrono::milliseconds>(entry.retry_at - now).count());
    }
    if (out.state == "running" && out.bytes_received > 0) {
        const double elapsed = std::chrono::duration<double>(now - entry.started).count();
        out.bytes_per_second = static_cast<double>(out.bytes_received) / std::max(0.001, elapsed);
    }
    if (out.state == "completed") {
        out.fraction = 1.0;
        out.eta_ms = 0;
        if (out.total_bytes < 0) out.total_bytes = static_cast<int64_t>(out.bytes_received);
    } else if (out.total_bytes > 0) {
        out.fraction = std::min(1.0, static_cast<double>(out.bytes_received) / static_cast<double>(out.total_bytes));
        if (out.bytes_per_second > 0.0 && out.bytes_received <= static_cast<uint64_t>(out.total_bytes)) {
            const double left = static_cast<double>(out.total_bytes) - static_cast<double>(out.bytes_received);
            out.eta_ms = static_cast<int64_t>(std::min(2147483647.0, left * 1000.0 / out.bytes_per_second));
        }
    }
    return out;
}

std::optional<NetResponse> NetService::take_response(std::string_view owner, uint64_t id, std::string& state) {
    PendingMap::node_type entry;
    std::shared_ptr<const RequestReceipt> receipt;
    {
        std::lock_guard lock(mutex_);
        const auto it = pending_.find(id);
        if (it == pending_.end() || !core::same_owner(it->second.request.owner()) ||
            it->second.owner != owner || it->second.on_complete) {
            state = "unknown_request";
            return std::nullopt;
        }
        auto& ticket = it->second.request;
        if (!ticket.terminal() && !ticket.released()) {
            state = "pending";
            return std::nullopt;
        }
        receipt = ticket.receipt();
        entry = pending_.extract(it);
    }
    if (!receipt) {
        state = "unknown_request";
        return std::nullopt;
    }
    if (std::any_cast<NetDiagnostic>(&receipt->result) && entry.mapped().response)
        return std::move(entry.mapped().response);
    return NetResponse{0, {}, receipt->error};
}

std::vector<NetDiagnostic> NetService::diagnostics(std::string_view owner) const {
    if (const auto& token = core::current_owner(); token &&
        (token->mod_id != owner || !token->permits(ARK_CAP_NET_ROUTE))) return {};
    std::lock_guard lock(mutex_);
    const auto found = diagnostics_.find(core::resource_key(owner));
    if (found == diagnostics_.end()) return {};
    return {found->second.begin(), found->second.end()};
}

void NetService::unregister_mod(std::string_view owner) {
    if (const auto& token = core::current_owner(); token && token->mod_id != owner) return;
    NetworkModeChangedCallback cb;
    ServerEnvironmentChangedCallback env_cb;
    bool notify_mode = false;
    ArkNetworkMode next_mode = ARK_NET_MODE_OFFICIAL;
    bool next_official = true;
    std::string next_url;
    PendingMap retired;
    {
        std::lock_guard lock(mutex_);
        for (auto it = pending_.begin(); it != pending_.end();) {
            if (it->second.owner == owner && it->second.request.owner() == core::current_owner())
                retired.insert(pending_.extract(it++));
            else ++it;
        }
        std::erase_if(jobs_, [&retired](const Job& job) { return retired.contains(job.ticket.id()); });
        std::erase_if(mocks_, [owner](const auto& entry) { return std::get<0>(entry.first) == core::resource_key(owner); });
        std::erase_if(backend_routes_, [owner](const auto& r) { return r.owner == owner && r.owner_id == caller_id(); });
        if (community_profile_.has_value() && community_profile_owner_ == core::resource_key(owner)) {
            community_profile_.reset();
            community_profile_owner_.clear();
            if (community_mode_lock_owner_ == core::resource_key(owner)) {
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
        diagnostics_.erase(core::resource_key(owner));
    }
    retire(retired);
    if (notify_mode) {
        if (cb) cb(next_mode, std::nullopt);
        if (env_cb) env_cb(next_official, next_mode, next_url);
    }
}


void NetService::complete_locked(
    const AsyncRequest& ticket, const NetRequest& request, NetResponse response, double elapsed_ms, bool mocked) {
    if (ticket.terminal()) return;
    // A transport failure after a mutating HTTP call cannot establish
    // whether the peer processed it. Never replay that operation.
    const bool uncertain = ticket.phase() == RequestPhase::AwaitingConfirmation && !response.status;
    if (uncertain && response.error.empty()) response.error = "HTTP result unconfirmed";
    const auto phase = uncertain ? RequestPhase::Unconfirmed :
                       response.error.empty() ? RequestPhase::Succeeded : RequestPhase::Failed;
    const auto id = ticket.id();
    const auto pending = pending_.find(id);
    if (stopping_ || pending == pending_.end() || ticket.released() ||
        (ticket.owner() && !ticket.owner()->active())) {
        // The worker still owns the outcome after the last listener has
        // detached. Resolve committed writes without retaining large bodies.
        ticket.finish(phase, std::move(response.error));
        return;
    }
    auto& entry = pending->second;
    auto& progress = entry.progress;
    entry.destination_key.clear();
    progress.state = "finishing";
    progress.bytes_received = response.bytes_received ? response.bytes_received : response.body.size();
    progress.attempt = response.attempts;
    NetDiagnostic summary{};
    summary.id = id;
    if (!entry.credential) {
        for (const auto& [key, value] : response.headers) {
            if (equals_ascii_ci(key, "Set-Cookie")) response.set_cookies.push_back(value);
        }
        core::OwnerScope scope(ticket.owner());
        auto& events = diagnostics_[core::resource_key(entry.owner)];
        if (events.size() == kMaxDiagnosticsPerMod) events.pop_front();
        const std::string diag_ep = request.url.empty() ? request.endpoint : std::string("url");
        const std::string diag_path = request.url.empty()
                                          ? request.path.substr(0, request.path.find('?'))
                                          : redact_url(request.url);
        summary = {id, diag_ep, request.method, diag_path, response.status, elapsed_ms, mocked};
        events.push_back(summary);
    }
    auto error = response.error;
    pending->second.response = std::move(response);
    if (pending->second.on_complete) {
        ticket.complete(phase, std::move(error), std::move(summary));
    } else {
        // The polling API has no mandatory frame pump. Offline mocks are
        // readable immediately and live results are consumed exactly once.
        ticket.finish(phase, std::move(error), std::move(summary));
    }
}

void NetService::deliver_response(const RequestReceipt& receipt) {
    PendingMap::node_type entry;
    {
        std::lock_guard lock(mutex_);
        entry = pending_.extract(receipt.id);
    }
    if (!entry) return;
    auto& pending = entry.mapped();
    if (receipt.phase == RequestPhase::Cancelled) return;
    if (!core::same_owner(pending.request.owner())) return;
    // Only the accepted transport proposal carries its diagnostic. A GL
    // deadline can replace a queued 200 with a timeout or unconfirmed write.
    if (pending.response && std::any_cast<NetDiagnostic>(&receipt.result)) {
        pending.on_complete(receipt.id, *pending.response);
        if (pending.credential) wipe_string(pending.response->body);
    } else {
        if (pending.credential && pending.response) wipe_string(pending.response->body);
        pending.on_complete(receipt.id, NetResponse{0, {}, receipt.error});
    }
}

void NetService::enqueue_progress(const AsyncRequest& ticket, uint64_t received, int64_t total) {
    uint32_t attempt = 0;
    {
        std::lock_guard lock(mutex_);
        const auto it = pending_.find(ticket.id());
        if (it == pending_.end() || !ticket.live()) return;
        auto& progress = it->second.progress;
        if (progress.state != "running") return;
        progress.bytes_received = received;
        if (total >= 0) progress.total_bytes = total;
        if (!it->second.on_progress) return;
        total = progress.total_bytes;
        attempt = progress.attempt;
    }
    ticket.progress([this, alive = alive_, id = ticket.id(), received, total, attempt] {
        if (!alive->load(std::memory_order_acquire)) return;
        ProgressCallback callback;
        {
            std::lock_guard lock(mutex_);
            const auto it = pending_.find(id);
            if (it == pending_.end() || !core::same_owner(it->second.request.owner()) ||
                it->second.progress.attempt != attempt || it->second.progress.state == "retrying") return;
            callback = it->second.on_progress;
        }
        if (callback) callback(id, received, total);
    });
}

NetResponse NetService::execute_job(Job& job) {
    namespace fs = std::filesystem;
    auto& request = job.request;
    const auto& ticket = job.ticket;
    auto cancelled = [&] {
        return !ticket.live() || request.cancel_flag->load(std::memory_order_acquire);
    };
    auto failure = [](std::string error) { return NetResponse{0, {}, std::move(error)}; };
    if (cancelled()) return failure("HTTP request cancelled");
    if (!job.credential_key.empty()) {
        if (request.method != "load" && !ticket.commit()) return failure("credential_cancelled");
        return credentials_(job.credential_key, request.method, request.body);
    }

    // Both native transports stream and rename to the supplied path. Confine
    // them to a new sibling staging directory so cancellation, verification
    // failure and a failed final rename cannot destroy an existing download.
    const bool downloading = !request.download_path.empty();
    const auto destination = core::path_from_utf8(request.download_path);
    struct Staging {
        fs::path directory;
        ~Staging() {
            if (directory.empty()) return;
            std::error_code ec;
            fs::remove(directory / "download", ec);
            fs::remove(directory, ec);
        }
    } staging;
    std::error_code ec;
    if (downloading) {
        if (destination.has_parent_path()) fs::create_directories(destination.parent_path(), ec);
        const auto dir = destination.parent_path() / (".ark_download_" + std::to_string(ticket.id()));
        if (ec || !fs::create_directory(dir, ec)) return failure("Failed to stage download");
        staging.directory = dir;
        request.download_path = core::path_to_generic_utf8(dir / "download");
        request.max_body_bytes = download_limit(request.max_body_bytes);
    }

    const bool remote_write = request.method != "GET" && request.method != "HEAD";
    if (cancelled() || (remote_write && !ticket.commit())) return failure("HTTP request cancelled");
    if (remote_write) ticket.await_confirmation();
    auto response = transport_(job.target_url, request);
    // An actual remote response remains evidence even after the caller
    // retired. Only the subsequent local publication still requires a lease.
    if (response.final_url.empty()) response.final_url = job.target_url;
    // Post-transfer SSRF / redirect re-validation on response.final_url.
    if (response.error.empty()) {
        const bool bad_final =
            is_official_url(response.final_url) ||
            (job.target_url.starts_with("https://") && !response.final_url.starts_with("https://")) ||
            (!job.allow_private_origin && !is_valid_dynamic_url(response.final_url)) ||
            (job.allow_private_origin && !is_valid_dynamic_url(response.final_url) &&
             !is_allowed_redirect(job.target_url, response.final_url));
        if (bad_final) {
            wipe_string(response.body);
            return failure("Blocked redirect destination in final_url");
        }
    }
    if (!response.bytes_received) response.bytes_received = response.body.size();
    if (!downloading || !response.error.empty() || response.status < 200 || response.status >= 300) return response;

    if (cancelled()) return NetResponse{response.status, {}, "HTTP download cancelled"};
    if (response.status == 204 || response.status == 205 ||
        (response.status == 206 && std::none_of(request.headers.begin(), request.headers.end(),
            [](const auto& header) { return equals_ascii_ci(header.first, "Range"); }))) {
        return failure("Unexpected empty or partial download response");
    }
    const auto temporary = staging.directory / "download";
    if (response.downloaded_path.empty()) {
        if (response.body.size() > request.max_body_bytes) return failure("HTTP download exceeds size limit");
        std::ofstream out(temporary, std::ios::binary | std::ios::trunc);
        if (!out) return failure("Failed to open temporary download file");
        out.write(response.body.data(), static_cast<std::streamsize>(response.body.size()));
        out.close();
        if (!out) return failure("Failed writing downloaded file");
        response.sha256 = core::crypto::sha256_hex(response.body.data(), response.body.size());
        response.bytes_received = response.body.size();
        response.body.clear();
        if (request.on_progress) request.on_progress(response.bytes_received, static_cast<int64_t>(response.bytes_received));
    } else if (core::path_from_utf8(response.downloaded_path) != temporary) {
        return failure("Unexpected transport download path");
    }
    const auto size = fs::file_size(temporary, ec);
    if (ec) return failure("Missing staged download");
    if (size > request.max_body_bytes) return failure("HTTP download exceeds size limit");
    if (!complete_download(request, response, size)) return failure("Downloaded file size mismatch");
    response.bytes_received = size;
    if (!request.expected_sha256.empty()) {
        if (response.sha256.empty()) response.sha256 = core::crypto::sha256_file(request.download_path).value_or("");
        if (!equals_ascii_ci(response.sha256, request.expected_sha256))
            return failure("Downloaded file SHA-256 verification failed");
    }
    const auto& owner_tok = ticket.owner();
    const bool allow_native_binary_artifact =
        (owner_tok && owner_tok->active() &&
         (owner_tok->authority == core::Authority::FirstParty || owner_tok->authority == core::Authority::Manager)) ||
        (!owner_tok && (job.owner_mod_id == "ark.updater" || job.owner_mod_id == "ark.mod_manager"));
    if (!allow_native_binary_artifact && has_executable_magic(temporary)) {
        return failure("Downloaded file contains blocked executable magic bytes");
    }
    {
        std::lock_guard lock(mutex_);
        std::string validation_error;
        const auto path = core::path_to_generic_utf8(destination);
        if (stopping_ || !pending_.contains(ticket.id()) || cancelled() ||
            !validate_download_path_locked(job.owner_mod_id, path, validation_error, &owner_tok) || (!remote_write && !ticket.commit()))
            return NetResponse{response.status, {}, validation_error.empty() ? "HTTP download cancelled" : validation_error};
    }
    fs::rename(temporary, destination, ec);
    if (ec) return failure("Failed finalizing downloaded file: " + ec.message());
    response.downloaded_path = core::path_to_generic_utf8(destination);
    return response;
}

bool NetService::take_job_locked(std::unique_lock<std::mutex>& lock, Job& job) {
    while (!stopping_) {
        const auto now = Clock::now();
        auto next = Clock::time_point::max();
        for (auto it = jobs_.begin(); it != jobs_.end();) {
            const auto pending = pending_.find(it->ticket.id());
            if (pending == pending_.end() || it->ticket.terminal()) {
                it = jobs_.erase(it);
                continue;
            }
            if (it->ready_at > now) {
                next = std::min(next, it->ready_at);
            } else if (it->credential_key.empty() || !credential_active_) {
                job = std::move(*it);
                jobs_.erase(it);
                ++busy_workers_;
                if (!job.credential_key.empty()) credential_active_ = true;
                auto& entry = pending->second;
                entry.started = now;
                entry.progress.state = "running";
                entry.progress.attempt = job.attempt;
                return true;
            }
            ++it;
        }
        if (next == Clock::time_point::max()) wake_.wait(lock);
        else wake_.wait_until(lock, next);
    }
    return false;
}

void NetService::worker_loop() {
    for (;;) {
        Job job;
        std::unique_lock lock(mutex_);
        if (!take_job_locked(lock, job)) return;
        MainThreadDispatcher::Activity activity(main_thread_.load(std::memory_order_acquire));
        lock.unlock();
        const auto start = Clock::now();
        const auto destination = job.request.download_path;
        const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(job.deadline - start);
        NetResponse response;
        try {
            if (!activity.accepting() || remaining.count() <= 0) {
                response.error = "timeout";
            } else {
                job.request.total_timeout_ms = static_cast<uint32_t>(remaining.count());
                response = execute_job(job);
            }
        } catch (...) {
            response.error = job.credential_key.empty() ? "network transport failed" : "credential_store_failed";
        }
        response.attempts = job.attempt;
        const auto now = Clock::now();
        const auto elapsed = std::chrono::duration<double, std::milli>(now - start);
        lock.lock();
        --busy_workers_;
        if (!job.credential_key.empty()) credential_active_ = false;
        wake_.notify_all();
        const auto pending = pending_.find(job.ticket.id());
        if (!stopping_ && activity.accepting() && job.attempt <= job.request.max_retries &&
            job.ticket.live() && pending != pending_.end() && !job.request.cancel_flag->load()) {
            const auto delay = retry_delay(response, job.attempt);
            if (delay && now + *delay < job.deadline) {
                // Backoff releases the worker and download slot. Each attempt
                // gets a fresh staging file, using the original absolute deadline.
                auto& entry = pending->second;
                entry.progress.state = "retrying";
                entry.progress.bytes_received = 0;
                entry.progress.total_bytes = job.request.expected_bytes
                                                 ? static_cast<int64_t>(job.request.expected_bytes) : -1;
                job.ready_at = entry.retry_at = now + *delay;
                ++job.attempt;
                job.request.download_path = destination;
                jobs_.push_back(std::move(job));
                continue;
            }
        }
        complete_locked(job.ticket, job.request, std::move(response), elapsed.count(), false);
    }
}

} // namespace ark::runtime
