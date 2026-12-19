#include "net_service/net_service.hpp"
#include "net_service/net_service_internal.hpp"

#include <algorithm>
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

constexpr size_t kMaxRequests = 64;
constexpr size_t kMaxRequestsPerMod = 16;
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
        return NetService::is_valid_dynamic_url(request.url) && !NetService::is_official_url(request.url);
    }
    return is_valid_registry_local_name(request.endpoint) && valid_path(request.path, true);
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
        if (!validate_download_path_locked(request.download_path, error)) {
            return 0;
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

        auto admit = [&](bool routed) -> AsyncRequest {
            if (!track_owner(owner, error)) return {};
            const auto deadline = std::clamp(request.total_timeout_ms ? request.total_timeout_ms : 120000u,
                                             1000u, 600000u);
            auto ticket = dispatcher->accept_request(owner, "net.http", std::chrono::milliseconds(deadline));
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
            pending_.emplace(ticket.id(), Pending{mod_id, routed, ticket, subscription, std::move(on_complete),
                                                   std::move(on_progress), std::nullopt, request.cancel_flag});
            return ticket;
        };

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
            const auto ticket = admit(true);
            if (!ticket) return 0;
            if (pending_.at(ticket.id()).on_progress) {
                request.on_progress = [this, ticket, alive = alive_](uint64_t received, int64_t total) {
                    if (alive->load(std::memory_order_acquire)) enqueue_progress(ticket, received, total);
                };
            }
            jobs_.push_back({ticket, std::move(target_url), std::move(request)});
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
        if (entry) entry.mapped().cancel_flag->store(true, std::memory_order_release);
        std::erase_if(jobs_, [id](const Job& job) { return job.ticket.id() == id; });
    }
    // The legacy callback is silent on cancellation. Other subscribers
    // retain the terminal record and get their own cancellation notification.
    if (entry && entry.mapped().subscription) request.unsubscribe(entry.mapped().subscription);
    return true;
}

void NetService::retire(PendingMap& retired) {
    for (auto& [_, pending] : retired) {
        pending.cancel_flag->store(true, std::memory_order_release);
        pending.request.retire();
    }
}

void NetService::detach_routes_locked(bool routed, PendingMap& retired) {
    for (auto it = pending_.begin(); it != pending_.end();) {
        if (it->second.routed == routed) retired.insert(pending_.extract(it++));
        else ++it;
    }
    if (routed) jobs_.clear();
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
    // Unloading a caller leaves the host responsible for submitted writes.
    // Only interrupt a transport whose pre-commit cancellation actually won.
    for (auto& [_, pending] : retired) {
        pending.request.retire();
        if (pending.request.phase() == RequestPhase::Cancelled)
            pending.cancel_flag->store(true, std::memory_order_release);
    }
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
    core::OwnerScope scope(ticket.owner());
    auto& events = diagnostics_[core::resource_key(pending->second.owner)];
    if (events.size() == kMaxDiagnosticsPerMod) events.pop_front();
    const std::string diag_ep = request.url.empty() ? request.endpoint : std::string("url");
    const std::string diag_path = request.url.empty()
                                      ? request.path.substr(0, request.path.find('?'))
                                      : redact_url(request.url);
    events.push_back({id, diag_ep, request.method, diag_path, response.status, elapsed_ms, mocked});
    auto error = response.error;
    pending->second.response = std::move(response);
    if (pending->second.on_complete) {
        ticket.complete(phase, std::move(error), events.back());
    } else {
        // The polling API has no mandatory frame pump. Offline mocks are
        // readable immediately and live results are consumed exactly once.
        ticket.finish(phase, std::move(error), events.back());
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
    if (receipt.phase == RequestPhase::Cancelled) {
        pending.cancel_flag->store(true, std::memory_order_release);
        return;
    }
    if (!core::same_owner(pending.request.owner())) return;
    // Only the accepted transport proposal carries its diagnostic. A GL
    // deadline can replace a queued 200 with a timeout or unconfirmed write.
    if (pending.response && std::any_cast<NetDiagnostic>(&receipt.result)) {
        pending.on_complete(receipt.id, *pending.response);
    } else {
        pending.cancel_flag->store(true, std::memory_order_release);
        pending.on_complete(receipt.id, NetResponse{0, {}, receipt.error});
    }
}

void NetService::enqueue_progress(const AsyncRequest& ticket, uint64_t received, int64_t total) {
    ticket.progress([this, alive = alive_, id = ticket.id(), received, total] {
        if (!alive->load(std::memory_order_acquire)) return;
        ProgressCallback callback;
        {
            std::lock_guard lock(mutex_);
            const auto it = pending_.find(id);
            if (it == pending_.end() || !core::same_owner(it->second.request.owner())) return;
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
    if (!response.bytes_received) response.bytes_received = response.body.size();
    if (!downloading || !response.error.empty() || response.status < 200 || response.status >= 300) return response;

    if (cancelled()) return NetResponse{response.status, {}, "HTTP download cancelled"};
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
    if (!request.expected_sha256.empty()) {
        if (response.sha256.empty()) response.sha256 = core::crypto::sha256_file(request.download_path).value_or("");
        if (!equals_ascii_ci(response.sha256, request.expected_sha256))
            return failure("Downloaded file SHA-256 verification failed");
    }
    if (cancelled() || (!remote_write && !ticket.commit()))
        return NetResponse{response.status, {}, "HTTP download cancelled"};
    fs::rename(temporary, destination, ec);
    if (ec) return failure("Failed finalizing downloaded file: " + ec.message());
    response.downloaded_path = core::path_to_generic_utf8(destination);
    return response;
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
        try {
            response = execute_job(job);
        } catch (...) {
            response.error = "network transport failed";
        }
        const auto elapsed = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start);
        std::lock_guard lock(mutex_);
        complete_locked(job.ticket, job.request, std::move(response), elapsed.count(), false);
    }
}

} // namespace ark::runtime
