#if defined(__APPLE__) && defined(__MACH__)

#include "ios_http.hpp"

#import <Foundation/Foundation.h>
#import <Security/Security.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <string_view>

#include "ark/core/crypto.hpp"

@interface ArkIosHttpDelegate : NSObject <NSURLSessionTaskDelegate, NSURLSessionDataDelegate>
@end

namespace ark::ios {
namespace {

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

std::string extract_origin(std::string_view url) {
    const size_t scheme = url.find("://");
    if (scheme == std::string_view::npos) return {};
    const size_t auth_end = url.find_first_of("/?#", scheme + 3);
    std::string out(url.substr(0, auth_end));
    std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) {
        return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : static_cast<char>(c);
    });
    return out;
}

bool is_redirect_code(NSInteger code) noexcept {
    return code == 301 || code == 302 || code == 303 || code == 307 || code == 308;
}

bool is_cancelled(const runtime::NetRequest& req) noexcept {
    return req.cancel_flag && req.cancel_flag->load(std::memory_order_acquire);
}

runtime::NetResponse make_err_response(int32_t status, std::string error) {
    runtime::NetResponse resp{};
    resp.status = status;
    resp.error = std::move(error);
    return resp;
}

struct HopState {
    std::shared_ptr<std::atomic<bool>> cancel_flag;
    std::string download_path;
    runtime::NetResponse response{};
    std::string redirect_location;
    std::atomic<int64_t> content_length{-1};
    std::atomic<uint64_t> progress_bytes{0};
    std::atomic<bool> abandoned{false};
    bool streaming_to_disk = false;
    std::filesystem::path dst_path;
    std::filesystem::path tmp_path;
    std::ofstream ofs;
    core::crypto::Sha256 sha;
    size_t mem_limit = runtime::NetService::kMaxBodyBytes;
    uint64_t disk_limit = runtime::NetService::kMaxDownloadBytes;
    dispatch_semaphore_t done_sem = nullptr;
    std::atomic<bool> failed{false};

    ~HopState() { cleanup_tmp(); }

    bool cancelled() const noexcept {
        return abandoned.load(std::memory_order_acquire) ||
               (cancel_flag && cancel_flag->load(std::memory_order_acquire));
    }

    void cleanup_tmp() {
        if (tmp_path.empty()) return;
        if (ofs.is_open()) ofs.close();
        std::error_code ec;
        std::filesystem::remove(tmp_path, ec);
        tmp_path.clear();
    }
};

} // namespace
} // namespace ark::ios

@implementation ArkIosHttpDelegate {
    std::shared_ptr<ark::ios::HopState> _state;
}

- (instancetype)initWithState:(const std::shared_ptr<ark::ios::HopState>&)state {
    self = [super init];
    if (self) {
        _state = state;
    }
    return self;
}

- (void)URLSession:(NSURLSession*)session didBecomeInvalidWithError:(NSError*)error {
    (void)session;
    (void)error;
    _state.reset();
}

// Disable automatic NSURLSession redirects so we enforce official-domain isolation & auth stripping manually.
- (void)URLSession:(NSURLSession*)session
              task:(NSURLSessionTask*)task
willPerformHTTPRedirection:(NSHTTPURLResponse*)response
        newRequest:(NSURLRequest*)request
 completionHandler:(void (^)(NSURLRequest* _Nullable))completionHandler {
    (void)session;
    (void)task;
    if (_state && response) {
        _state->response.status = static_cast<int32_t>(response.statusCode);
        if (request && request.URL && request.URL.absoluteString) {
            const char* u = request.URL.absoluteString.UTF8String;
            if (u) _state->redirect_location = u;
        }
    }
    completionHandler(nil);
}

- (void)URLSession:(NSURLSession*)session
          dataTask:(NSURLSessionDataTask*)dataTask
didReceiveResponse:(NSURLResponse*)response
 completionHandler:(void (^)(NSURLSessionResponseDisposition))completionHandler {
    (void)session;
    if (!_state) {
        completionHandler(NSURLSessionResponseCancel);
        return;
    }
    if (_state->cancelled()) {
        _state->response.error = "HTTP request cancelled";
        _state->failed.store(true, std::memory_order_release);
        completionHandler(NSURLSessionResponseCancel);
        return;
    }
    if ([response isKindOfClass:[NSHTTPURLResponse class]]) {
        NSHTTPURLResponse* http = static_cast<NSHTTPURLResponse*>(response);
        _state->response.status = static_cast<int32_t>(http.statusCode);
        NSDictionary* hdrs = http.allHeaderFields;
        size_t count = 0;
        bool encoded = false;
        for (id keyObj in hdrs) {
            if (count >= 64) break;
            NSString* ks = [keyObj description];
            NSString* vs = [hdrs[keyObj] description];
            if (ks && vs && ks.UTF8String && vs.UTF8String) {
                std::string k(ks.UTF8String);
                std::string v(vs.UTF8String);
                if (ark::ios::equals_ascii_ci(k, "Content-Encoding") && !ark::ios::equals_ascii_ci(v, "identity"))
                    encoded = true;
                if (ark::ios::equals_ascii_ci(k, "Content-Length")) {
                    char* endp = nullptr;
                    const long long parsed = std::strtoll(v.c_str(), &endp, 10);
                    if (endp && endp != v.c_str() && parsed >= 0) {
                        _state->content_length = static_cast<int64_t>(parsed);
                    }
                } else if (ark::ios::equals_ascii_ci(k, "Location") && _state->redirect_location.empty()) {
                    _state->redirect_location = v;
                }
                _state->response.headers.emplace_back(std::move(k), std::move(v));
                ++count;
            }
        }
        if (encoded) _state->content_length = -1;
        if (ark::ios::is_redirect_code(http.statusCode)) {
            completionHandler(NSURLSessionResponseCancel);
            return;
        }
        if (!_state->download_path.empty() && http.statusCode >= 200 && http.statusCode < 300) {
            if (_state->content_length.load() > static_cast<int64_t>(_state->disk_limit)) {
                _state->response.error = "HTTP download exceeds size limit";
                _state->failed.store(true, std::memory_order_release);
                completionHandler(NSURLSessionResponseCancel);
                return;
            }
            _state->streaming_to_disk = true;
            _state->dst_path = std::filesystem::path(_state->download_path);
            std::error_code ec;
            if (_state->dst_path.has_parent_path()) {
                std::filesystem::create_directories(_state->dst_path.parent_path(), ec);
            }
            std::string temporary = _state->download_path + ".ark_tmp.XXXXXX";
            const int fd = mkstemp(temporary.data());
            if (fd >= 0) {
                close(fd);
                _state->tmp_path = temporary;
                _state->ofs.open(_state->tmp_path, std::ios::binary | std::ios::trunc);
            }
            if (!_state->ofs.is_open()) {
                _state->response.error = "Failed to open temporary download file";
                _state->failed.store(true, std::memory_order_release);
                completionHandler(NSURLSessionResponseCancel);
                return;
            }
        }
    }
    completionHandler(NSURLSessionResponseAllow);
}

- (void)URLSession:(NSURLSession*)session
          dataTask:(NSURLSessionDataTask*)dataTask
    didReceiveData:(NSData*)data {
    (void)session;
    if (!_state || _state->failed.load(std::memory_order_acquire)) return;
    if (_state->cancelled()) {
        _state->cleanup_tmp();
        _state->response.error = "HTTP request cancelled";
        _state->failed.store(true, std::memory_order_release);
        [dataTask cancel];
        return;
    }

    const uint8_t* ptr = static_cast<const uint8_t*>(data.bytes);
    const size_t len = static_cast<size_t>(data.length);
    if (!ptr || len == 0) return;

    if (_state->streaming_to_disk) {
        if (_state->response.bytes_received + len > _state->disk_limit) {
            _state->cleanup_tmp();
            _state->response.error = "HTTP download exceeds size limit";
            _state->failed.store(true, std::memory_order_release);
            [dataTask cancel];
            return;
        }
        _state->ofs.write(reinterpret_cast<const char*>(ptr), static_cast<std::streamsize>(len));
        if (!_state->ofs.good()) {
            _state->cleanup_tmp();
            _state->response.error = "Failed writing downloaded bytes to disk";
            _state->failed.store(true, std::memory_order_release);
            [dataTask cancel];
            return;
        }
        _state->sha.update(ptr, len);
    } else {
        if (len > _state->mem_limit - _state->response.body.size()) {
            _state->response.error = "HTTP response exceeds body size limit";
            _state->failed.store(true, std::memory_order_release);
            [dataTask cancel];
            return;
        }
        _state->response.body.append(reinterpret_cast<const char*>(ptr), len);
    }

    _state->response.bytes_received += len;
    _state->progress_bytes.store(_state->response.bytes_received, std::memory_order_release);
}

- (void)URLSession:(NSURLSession*)session
              task:(NSURLSessionTask*)task
didCompleteWithError:(NSError*)error {
    (void)session;
    (void)task;
    if (_state) {
        if (error && !_state->failed.load(std::memory_order_acquire) &&
            !ark::ios::is_redirect_code(_state->response.status)) {
            _state->cleanup_tmp();
            if (_state->cancelled()) {
                _state->response.error = "HTTP request cancelled";
            } else {
                const char* desc = error.localizedDescription.UTF8String;
                _state->response.error = desc ? std::string(desc) : "iOS HTTP request failed";
                _state->response.transient_error = [error.domain isEqualToString:NSURLErrorDomain] &&
                    (error.code == NSURLErrorTimedOut || error.code == NSURLErrorNetworkConnectionLost ||
                     error.code == NSURLErrorCannotFindHost || error.code == NSURLErrorCannotConnectToHost ||
                     error.code == NSURLErrorNotConnectedToInternet);
            }
            _state->failed.store(true, std::memory_order_release);
        }
        if (_state->done_sem) {
            dispatch_semaphore_signal(_state->done_sem);
        }
    }
}

@end

namespace ark::ios {
namespace {

runtime::NetResponse send_http_ios(const std::string& initial_url, const runtime::NetRequest& request) {
    if (is_cancelled(request)) {
        return make_err_response(0, "HTTP request cancelled");
    }

    @autoreleasepool {
        std::string current_url = initial_url;
        std::string current_method = request.method.empty() ? "GET" : request.method;
        bool send_body = !request.body.empty();
        bool strip_auth = false;
        const std::string initial_origin = extract_origin(initial_url);
        const uint32_t max_hops = request.follow_redirects
                                      ? std::min<uint32_t>(request.max_redirects, 10u)
                                      : 0u;
        const uint32_t timeout_ms = std::clamp<uint32_t>(
            request.total_timeout_ms == 0 ? 120000u : request.total_timeout_ms, 1u, runtime::NetService::kMaxTotalTimeoutMs);
        const uint32_t req_timeout_ms = std::clamp<uint32_t>(
            request.read_timeout_ms == 0 ? 30000u : request.read_timeout_ms, 1u, timeout_ms);
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);

        for (uint32_t hop = 0; hop <= max_hops; ++hop) {
            if (is_cancelled(request)) {
                return make_err_response(0, "HTTP request cancelled");
            }
            const auto remaining_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                          deadline - std::chrono::steady_clock::now())
                                          .count();
            if (remaining_ms <= 0) {
                return make_err_response(0, "HTTP request timed out");
            }

            NSString* urlStr = [NSString stringWithUTF8String:current_url.c_str()];
            NSURL* nsUrl = urlStr ? [NSURL URLWithString:urlStr] : nil;
            if (!nsUrl) {
                return make_err_response(0, "Invalid HTTP URL");
            }

            NSMutableURLRequest* nsReq = [NSMutableURLRequest requestWithURL:nsUrl];
            nsReq.HTTPMethod = [NSString stringWithUTF8String:current_method.c_str()] ?: @"GET";
            nsReq.cachePolicy = NSURLRequestReloadIgnoringLocalCacheData;
            nsReq.HTTPShouldHandleCookies = NO;
            nsReq.timeoutInterval = static_cast<NSTimeInterval>(remaining_ms) / 1000.0;

            for (const auto& [k, v] : request.headers) {
                if (strip_auth && !runtime::NetService::may_forward_header(k)) continue;
                NSString* nk = [NSString stringWithUTF8String:k.c_str()];
                NSString* nv = [NSString stringWithUTF8String:v.c_str()];
                if (nk && nv) {
                    [nsReq setValue:nv forHTTPHeaderField:nk];
                }
            }
            if (send_body && current_method != "GET" && current_method != "HEAD") {
                nsReq.HTTPBody = [NSData dataWithBytes:request.body.data() length:request.body.size()];
            }

            const auto hop_state = std::make_shared<HopState>();
            auto& state = *hop_state;
            state.cancel_flag = request.cancel_flag;
            state.download_path = request.download_path;
            state.mem_limit = std::clamp<size_t>(
                request.max_body_bytes == 0 || !request.download_path.empty() ? runtime::NetService::kMaxBodyBytes : request.max_body_bytes,
                1u, 64u << 20);
            state.disk_limit = runtime::NetService::download_limit(request.max_body_bytes);
            state.done_sem = dispatch_semaphore_create(0);

            NSURLSessionConfiguration* cfg = [NSURLSessionConfiguration ephemeralSessionConfiguration];
            cfg.timeoutIntervalForRequest = static_cast<NSTimeInterval>(
                std::min<int64_t>(remaining_ms, static_cast<int64_t>(req_timeout_ms))) / 1000.0;
            cfg.timeoutIntervalForResource = static_cast<NSTimeInterval>(remaining_ms) / 1000.0;
            cfg.URLCache = nil;
            cfg.HTTPCookieStorage = nil;
            cfg.HTTPShouldSetCookies = NO;
            cfg.URLCredentialStorage = nil;
            cfg.requestCachePolicy = NSURLRequestReloadIgnoringLocalCacheData;

            ArkIosHttpDelegate* delegate = [[ArkIosHttpDelegate alloc] initWithState:hop_state];
            NSURLSession* session = [NSURLSession sessionWithConfiguration:cfg delegate:delegate delegateQueue:nil];
            NSURLSessionDataTask* task = [session dataTaskWithRequest:nsReq];
            [task resume];

            uint64_t reported = 0;
            for (;;) {
                const auto wait_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
                    deadline - std::chrono::steady_clock::now()).count();
                if (is_cancelled(request)) {
                    state.abandoned.store(true, std::memory_order_release);
                    [session invalidateAndCancel];
                    return make_err_response(0, "HTTP request cancelled");
                }
                if (wait_ns <= 0) {
                    state.abandoned.store(true, std::memory_order_release);
                    [session invalidateAndCancel];
                    return make_err_response(0, "HTTP request timed out");
                }
                const auto interval_ns = request.on_progress ? std::min<int64_t>(wait_ns, 50 * NSEC_PER_MSEC)
                                                             : wait_ns;
                const auto wake = dispatch_time(DISPATCH_TIME_NOW, interval_ns);
                if (dispatch_semaphore_wait(state.done_sem, wake) == 0) break;
                if (request.on_progress && std::chrono::steady_clock::now() < deadline) {
                    // On timeout, the delegate retains the transfer state but never calls back into the request owner.
                    const auto bytes = state.progress_bytes.load(std::memory_order_acquire);
                    if (bytes != reported) {
                        reported = bytes;
                        request.on_progress(bytes, state.content_length.load(std::memory_order_relaxed));
                    }
                }
            }
            [session finishTasksAndInvalidate];

            const int32_t code = state.response.status;
            if (request.follow_redirects && is_redirect_code(code)) {
                state.cleanup_tmp();
                if (hop == max_hops) {
                    return make_err_response(code, "HTTP redirect limit exceeded");
                }
                if (state.redirect_location.empty()) {
                    return make_err_response(code, "HTTP redirect missing Location header");
                }
                NSString* rawLoc = [NSString stringWithUTF8String:state.redirect_location.c_str()];
                NSURL* resolved = rawLoc ? [NSURL URLWithString:rawLoc relativeToURL:nsUrl].absoluteURL : nil;
                if (!resolved || !resolved.absoluteString || !resolved.absoluteString.UTF8String) {
                    return make_err_response(code, "HTTP redirect Location URL invalid");
                }
                const std::string next_url(resolved.absoluteString.UTF8String);
                if (!runtime::NetService::is_allowed_redirect(initial_url, next_url) ||
                    (current_url.starts_with("https://") && !next_url.starts_with("https://"))) {
                    return make_err_response(code, "HTTP redirect target blocked by security policy");
                }
                const auto next_origin = extract_origin(next_url);
                if (send_body && code != 303 && !((code == 301 || code == 302) && current_method == "POST") &&
                    next_origin != extract_origin(current_url)) {
                    return make_err_response(code, "Cross-origin redirect cannot replay request body");
                }
                strip_auth = strip_auth || next_origin != initial_origin;
                if (code == 303 || ((code == 301 || code == 302) && current_method == "POST")) {
                    current_method = "GET";
                    send_body = false;
                }
                current_url = next_url;
                continue;
            }

            if (state.failed.load(std::memory_order_acquire)) {
                state.cleanup_tmp();
                return std::move(state.response);
            }

            state.response.final_url = current_url;
            if (state.streaming_to_disk) {
                state.ofs.flush();
                const bool good = state.ofs.good();
                state.ofs.close();
                if (!good || state.ofs.fail()) {
                    state.cleanup_tmp();
                    state.response.error = "Failed flushing downloaded file";
                    return std::move(state.response);
                }
                state.response.sha256 = state.sha.final_hex();
                if (!request.expected_sha256.empty() &&
                    !equals_ascii_ci(state.response.sha256, request.expected_sha256)) {
                    state.cleanup_tmp();
                    state.response.error = "Downloaded file SHA-256 verification failed";
                    return std::move(state.response);
                }
                std::error_code ec;
                std::filesystem::rename(state.tmp_path, state.dst_path, ec);
                if (ec) {
                    state.cleanup_tmp();
                    state.response.error = "Failed finalizing downloaded file: " + ec.message();
                    return std::move(state.response);
                }
                state.response.downloaded_path = state.dst_path.generic_string();
                state.tmp_path.clear();
            }

            if (request.on_progress) {
                request.on_progress(state.response.bytes_received, state.content_length.load(std::memory_order_relaxed));
            }
            return std::move(state.response);
        }

        return make_err_response(0, "HTTP redirect limit exceeded");
    }
}

} // namespace

runtime::NetService::Transport make_ios_http_transport() {
    return [](const std::string& url, const runtime::NetRequest& request) {
        return send_http_ios(url, request);
    };
}

runtime::NetCredentialStore make_ios_credential_store() {
    return [](const std::string& key, const std::string& op, const std::string& value) -> runtime::NetResponse {
        @autoreleasepool {
            NSString* account = [NSString stringWithUTF8String:key.c_str()];
            if (!account) return make_err_response(0, "credential_store_unavailable");
            NSMutableDictionary* query = [@{
                (__bridge id)kSecClass: (__bridge id)kSecClassGenericPassword,
                (__bridge id)kSecAttrService: @"org.arkmodloader.net.v1",
                (__bridge id)kSecAttrAccount: account
            } mutableCopy];
            OSStatus status = errSecParam;
            if (op == "load") {
                query[(__bridge id)kSecReturnData] = @YES;
                query[(__bridge id)kSecMatchLimit] = (__bridge id)kSecMatchLimitOne;
                CFTypeRef item = nullptr;
                status = SecItemCopyMatching((__bridge CFDictionaryRef)query, &item);
                NSData* data = CFBridgingRelease(item);
                if (status == errSecItemNotFound) return make_err_response(404, {});
                if (status == errSecSuccess && data.length && data.length <= runtime::kMaxCredentialBytes) {
                    runtime::NetResponse response{};
                    response.status = 200;
                    response.body.assign(static_cast<const char*>(data.bytes), data.length);
                    return response;
                }
                return make_err_response(0, "credential_store_failed");
            }
            if (op == "clear") {
                status = SecItemDelete((__bridge CFDictionaryRef)query);
                if (status == errSecItemNotFound) status = errSecSuccess;
            } else if (op == "save") {
                NSDictionary* attributes = @{
                    (__bridge id)kSecValueData: [NSData dataWithBytes:value.data() length:value.size()],
                    (__bridge id)kSecAttrAccessible: (__bridge id)kSecAttrAccessibleWhenUnlockedThisDeviceOnly
                };
                status = SecItemUpdate((__bridge CFDictionaryRef)query, (__bridge CFDictionaryRef)attributes);
                if (status == errSecItemNotFound) {
                    [query addEntriesFromDictionary:attributes];
                    status = SecItemAdd((__bridge CFDictionaryRef)query, nullptr);
                }
            }
            return status == errSecSuccess ? make_err_response(204, {})
                                           : make_err_response(0, "credential_store_failed");
        }
    };
}

} // namespace ark::ios

#endif // __APPLE__ && __MACH__
