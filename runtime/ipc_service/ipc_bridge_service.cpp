#include "ark/core/owned_callback.hpp"
#include "ipc_service/ipc_bridge_service.hpp"

#include "ark/core/crypto.hpp"
#include "ark/core/fs_utf8.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <random>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <cerrno>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace ark::runtime {

namespace {

uint64_t next_ipc_instance_seq() noexcept {
    static std::atomic<uint64_t> seq{1};
    return seq.fetch_add(1, std::memory_order_relaxed);
}

struct AtomicCounterGuard {
    std::shared_ptr<std::atomic<size_t>> counter;
    size_t amount = 1u;
    explicit AtomicCounterGuard(std::shared_ptr<std::atomic<size_t>> c, size_t n = 1u)
        : counter(std::move(c)), amount(n) {}
    AtomicCounterGuard(const AtomicCounterGuard&) = delete;
    AtomicCounterGuard& operator=(const AtomicCounterGuard&) = delete;
    ~AtomicCounterGuard() {
        if (counter && amount > 0u) {
            counter->fetch_sub(amount, std::memory_order_acq_rel);
        }
    }
};

#ifdef _WIN32
using NativeSocket = SOCKET;
constexpr NativeSocket kInvalidNativeSocket = INVALID_SOCKET;

class WinsockGuard {
public:
    WinsockGuard() {
        WSADATA data{};
        ok_ = (WSAStartup(MAKEWORD(2, 2), &data) == 0);
    }
    ~WinsockGuard() {
        if (ok_) WSACleanup();
    }
    [[nodiscard]] bool ok() const noexcept { return ok_; }
private:
    bool ok_ = false;
};

bool ensure_sockets_initialized() {
    static WinsockGuard guard;
    return guard.ok();
}

void close_native_socket(NativeSocket s) noexcept {
    if (s != kInvalidNativeSocket) closesocket(s);
}

bool set_nonblocking(NativeSocket s) noexcept {
    u_long mode = 1;
    return ioctlsocket(s, FIONBIO, &mode) == 0;
}

bool is_would_block() noexcept {
    const int e = WSAGetLastError();
    return e == WSAEWOULDBLOCK || e == WSAEINTR;
}

int send_raw(NativeSocket s, const char* data, size_t len) noexcept {
    return ::send(s, data, static_cast<int>(len), 0);
}

int recv_raw(NativeSocket s, char* buf, size_t len) noexcept {
    return ::recv(s, buf, static_cast<int>(len), 0);
}
#else
using NativeSocket = int;
constexpr NativeSocket kInvalidNativeSocket = -1;

bool ensure_sockets_initialized() { return true; }

void close_native_socket(NativeSocket s) noexcept {
    if (s >= 0) ::close(s);
}

bool set_nonblocking(NativeSocket s) noexcept {
    const int flags = ::fcntl(s, F_GETFL, 0);
    if (flags < 0) return false;
    return ::fcntl(s, F_SETFL, flags | O_NONBLOCK) == 0;
}

bool is_would_block() noexcept {
    return errno == EWOULDBLOCK || errno == EAGAIN || errno == EINTR;
}

int send_raw(NativeSocket s, const char* data, size_t len) noexcept {
#ifdef MSG_NOSIGNAL
    constexpr int flags = MSG_NOSIGNAL;
#else
    constexpr int flags = 0;
#endif
    return static_cast<int>(::send(s, data, len, flags));
}

int recv_raw(NativeSocket s, char* buf, size_t len) noexcept {
    return static_cast<int>(::recv(s, buf, len, 0));
}
#endif

// Compact, dependency-free SHA-1 (RFC 3174) strictly for RFC 6455 Sec-WebSocket-Accept
std::array<uint8_t, 20> sha1_digest(std::string_view input) {
    uint32_t h0 = 0x67452301u;
    uint32_t h1 = 0xEFCDAB89u;
    uint32_t h2 = 0x98BADCFEu;
    uint32_t h3 = 0x10325476u;
    uint32_t h4 = 0xC3D2E1F0u;

    std::vector<uint8_t> msg(input.begin(), input.end());
    const uint64_t bit_len = static_cast<uint64_t>(msg.size()) * 8u;
    msg.push_back(0x80u);
    while ((msg.size() % 64u) != 56u) {
        msg.push_back(0x00u);
    }
    for (int i = 7; i >= 0; --i) {
        msg.push_back(static_cast<uint8_t>((bit_len >> (i * 8)) & 0xFFu));
    }

    auto rol = [](uint32_t v, unsigned s) noexcept -> uint32_t {
        return (v << s) | (v >> (32u - s));
    };

    for (size_t off = 0; off < msg.size(); off += 64u) {
        uint32_t w[80]{};
        for (size_t i = 0; i < 16u; ++i) {
            w[i] = (static_cast<uint32_t>(msg[off + i * 4 + 0]) << 24) |
                   (static_cast<uint32_t>(msg[off + i * 4 + 1]) << 16) |
                   (static_cast<uint32_t>(msg[off + i * 4 + 2]) << 8) |
                   static_cast<uint32_t>(msg[off + i * 4 + 3]);
        }
        for (size_t i = 16u; i < 80u; ++i) {
            w[i] = rol(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1u);
        }

        uint32_t a = h0, b = h1, c = h2, d = h3, e = h4;
        for (size_t i = 0; i < 80u; ++i) {
            uint32_t f = 0, k = 0;
            if (i < 20u) {
                f = (b & c) | ((~b) & d);
                k = 0x5A827999u;
            } else if (i < 40u) {
                f = b ^ c ^ d;
                k = 0x6ED9EBA1u;
            } else if (i < 60u) {
                f = (b & c) | (b & d) | (c & d);
                k = 0x8F1BBCDCu;
            } else {
                f = b ^ c ^ d;
                k = 0xCA62C1D6u;
            }
            const uint32_t temp = rol(a, 5u) + f + e + k + w[i];
            e = d;
            d = c;
            c = rol(b, 30u);
            b = a;
            a = temp;
        }
        h0 += a; h1 += b; h2 += c; h3 += d; h4 += e;
    }

    std::array<uint8_t, 20> out{};
    const uint32_t hs[5] = {h0, h1, h2, h3, h4};
    for (size_t i = 0; i < 5u; ++i) {
        out[i * 4 + 0] = static_cast<uint8_t>((hs[i] >> 24) & 0xFFu);
        out[i * 4 + 1] = static_cast<uint8_t>((hs[i] >> 16) & 0xFFu);
        out[i * 4 + 2] = static_cast<uint8_t>((hs[i] >> 8) & 0xFFu);
        out[i * 4 + 3] = static_cast<uint8_t>(hs[i] & 0xFFu);
    }
    return out;
}

std::string base64_encode(const uint8_t* data, size_t len) {
    static constexpr char kTab[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve(((len + 2u) / 3u) * 4u);
    for (size_t i = 0; i < len; i += 3u) {
        const uint32_t b0 = data[i];
        const uint32_t b1 = (i + 1u < len) ? data[i + 1u] : 0u;
        const uint32_t b2 = (i + 2u < len) ? data[i + 2u] : 0u;
        const uint32_t triple = (b0 << 16) | (b1 << 8) | b2;
        out.push_back(kTab[(triple >> 18) & 0x3Fu]);
        out.push_back(kTab[(triple >> 12) & 0x3Fu]);
        out.push_back((i + 1u < len) ? kTab[(triple >> 6) & 0x3Fu] : '=');
        out.push_back((i + 2u < len) ? kTab[triple & 0x3Fu] : '=');
    }
    return out;
}

std::string to_lower_ascii(std::string_view s) {
    std::string out(s.size(), '\0');
    for (size_t i = 0; i < s.size(); ++i) {
        out[i] = static_cast<char>(std::tolower(static_cast<unsigned char>(s[i])));
    }
    return out;
}

std::string trim_ascii(std::string_view s) {
    size_t b = 0;
    while (b < s.size() && (s[b] == ' ' || s[b] == '\t' || s[b] == '\r' || s[b] == '\n')) ++b;
    size_t e = s.size();
    while (e > b && (s[e - 1] == ' ' || s[e - 1] == '\t' || s[e - 1] == '\r' || s[e - 1] == '\n')) --e;
    return std::string(s.substr(b, e - b));
}

} // namespace

struct IpcBridgeService::ClientState {
    uint64_t id = 0;
    NativeSocket fd = kInvalidNativeSocket;
    enum class Mode : uint8_t { Detecting, RawLine, WebSocket } mode = Mode::Detecting;
    std::string rx_buf;
    std::string tx_buf;
    std::string ws_frag_buf;
    uint8_t ws_frag_opcode = 0;
    bool close_after_flush = false;
};

IpcBridgeService::IpcBridgeService(core::ILogger* logger, MainThreadDispatcher* main_thread)
    : logger_(logger),
      dispatcher_owner_("ark:ipc#" + std::to_string(next_ipc_instance_seq())),
      alive_(std::make_shared<std::atomic<bool>>(true)),
      pending_inbound_(std::make_shared<std::atomic<size_t>>(0)),
      pending_inbound_bytes_(std::make_shared<std::atomic<size_t>>(0)),
      pending_unauth_inbound_(std::make_shared<std::atomic<size_t>>(0)) {
    if (main_thread) {
        dispatcher_.store(main_thread, std::memory_order_release);
    } else {
        owned_dispatcher_ = std::make_unique<MainThreadDispatcher>(kMaxInboxMessages * 2u, logger_);
        dispatcher_.store(owned_dispatcher_.get(), std::memory_order_release);
    }
}

IpcBridgeService::~IpcBridgeService() {
    core::OwnerScope host({});
    rpc_router_.bind_script_host(nullptr, nullptr);
    (void)stop_server();
    alive_->store(false, std::memory_order_release);
    if (auto* d = active_dispatcher()) {
        d->cancel_for_owner(dispatcher_owner_);
    }
}

void IpcBridgeService::bind_script_host(IScriptDebugPort* host) {
    rpc_router_.bind_script_host(host, host ? this : nullptr);
}

size_t IpcBridgeService::send_rpc_notification(std::string_view method,
                                               core::json::JsonVal params,
                                               uint64_t client_id) {
    const std::string wire = IpcJsonRpcRouter::build_notification(method, std::move(params));
    if (client_id != 0) {
        if (!rpc_router_.is_client_authenticated(client_id)) return 0u;
        return send_to_client(client_id, wire) ? 1u : 0u;
    }
    const auto auth_ids = rpc_router_.authenticated_client_ids();
    size_t sent = 0u;
    for (const uint64_t cid : auth_ids) {
        if (send_to_client(cid, wire)) ++sent;
    }
    return sent;
}

void IpcBridgeService::set_token_file_path(std::string path) {
    std::string active_tok;
    {
        std::lock_guard lock(state_mutex_);
        token_file_path_ = std::move(path);
        if (running_.load(std::memory_order_acquire)) {
            active_tok = rpc_router_.session_token();
        }
    }
    if (!active_tok.empty()) {
        (void)persist_pairing_token_file(active_tok);
    }
}

std::string IpcBridgeService::token_file_path() const {
    std::lock_guard lock(state_mutex_);
    return token_file_path_;
}

std::string IpcBridgeService::pairing_token() const {
    return rpc_router_.session_token();
}

std::string IpcBridgeService::rotate_pairing_token() {
    if (!running_.load(std::memory_order_acquire)) {
        return {};
    }
    std::string tok = generate_random_pairing_token();
    rpc_router_.set_session_token(tok);
    (void)persist_pairing_token_file(tok);
    return tok;
}

void IpcBridgeService::set_developer_mode(bool enabled) {
    rpc_router_.set_developer_mode(enabled);
}

bool IpcBridgeService::is_developer_mode() const {
    return rpc_router_.is_developer_mode();
}

void IpcBridgeService::set_allowed_dev_mod_scopes(std::vector<std::string> mod_ids) {
    rpc_router_.set_allowed_dev_mod_scopes(std::move(mod_ids));
}

void IpcBridgeService::authorize_dev_mod_scope(std::string mod_id) {
    rpc_router_.authorize_dev_mod_scope(std::move(mod_id));
}

std::vector<std::string> IpcBridgeService::allowed_dev_mod_scopes() const {
    return rpc_router_.allowed_dev_mod_scopes();
}

size_t IpcBridgeService::authenticated_client_count() const {
    return rpc_router_.authenticated_client_count();
}

std::string IpcBridgeService::generate_random_pairing_token() {
    static std::atomic<uint64_t> token_seq{1};
    std::array<uint8_t, 96> entropy{};
    size_t filled = 0;

#ifndef _WIN32
    const int urand = ::open("/dev/urandom", O_RDONLY);
    if (urand >= 0) {
        while (filled < 64u) {
            const ssize_t n = ::read(urand, entropy.data() + filled, 64u - filled);
            if (n <= 0) break;
            filled += static_cast<size_t>(n);
        }
        ::close(urand);
    }
#endif
    if (filled < 64u) {
        std::random_device rd;
        for (size_t i = filled; i < 64u; i += sizeof(uint32_t)) {
            const uint32_t v = rd();
            const size_t n = std::min(sizeof(uint32_t), 64u - i);
            std::memcpy(entropy.data() + i, &v, n);
        }
    }

    const uint64_t seq = token_seq.fetch_add(1, std::memory_order_relaxed);
    const uint64_t ts_steady = static_cast<uint64_t>(
        std::chrono::steady_clock::now().time_since_epoch().count());
    const uint64_t ts_sys = static_cast<uint64_t>(
        std::chrono::system_clock::now().time_since_epoch().count());
    const uint64_t tid_hash = static_cast<uint64_t>(
        std::hash<std::thread::id>{}(std::this_thread::get_id()));
    std::memcpy(entropy.data() + 64u, &seq, sizeof(seq));
    std::memcpy(entropy.data() + 72u, &ts_steady, sizeof(ts_steady));
    std::memcpy(entropy.data() + 80u, &ts_sys, sizeof(ts_sys));
    std::memcpy(entropy.data() + 88u, &tid_hash, sizeof(tid_hash));

    return core::crypto::sha256_hex(entropy.data(), entropy.size());
}

bool IpcBridgeService::persist_pairing_token_file(std::string_view token) const {
    std::string path;
    {
        std::lock_guard lock(state_mutex_);
        path = token_file_path_;
    }
    if (path.empty() || token.empty()) return false;

    std::error_code ec;
    const std::filesystem::path target = core::path_from_utf8(path);
    if (target.has_parent_path()) {
        std::filesystem::create_directories(target.parent_path(), ec);
    }
    const uint64_t tmp_seq = next_ipc_instance_seq();
    const std::filesystem::path tmp_path = core::path_from_utf8(path + ".tmp." + std::to_string(tmp_seq));
    const std::string content = std::string(token) + "\n";

#ifndef _WIN32
    const int fd = ::open(tmp_path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, 0600);
    if (fd < 0) return false;
    (void)::fchmod(fd, 0600);
    size_t written = 0;
    while (written < content.size()) {
        const ssize_t n = ::write(fd, content.data() + written, content.size() - written);
        if (n <= 0) {
            ::close(fd);
            std::filesystem::remove(tmp_path, ec);
            return false;
        }
        written += static_cast<size_t>(n);
    }
    (void)::fsync(fd);
    ::close(fd);
    if (::rename(tmp_path.c_str(), target.c_str()) != 0) {
        std::filesystem::remove(tmp_path, ec);
        return false;
    }
    (void)::chmod(target.c_str(), 0600);
    return true;
#else
    {
        std::ofstream ofs(tmp_path, std::ios::binary | std::ios::trunc);
        if (!ofs.is_open()) return false;
        ofs.write(content.data(), static_cast<std::streamsize>(content.size()));
        ofs.flush();
        if (!ofs.good()) {
            ofs.close();
            std::filesystem::remove(tmp_path, ec);
            return false;
        }
    }
    std::filesystem::permissions(
        tmp_path,
        std::filesystem::perms::owner_read | std::filesystem::perms::owner_write,
        std::filesystem::perm_options::replace,
        ec);
    if (!MoveFileExW(tmp_path.c_str(), target.c_str(),
                     MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        std::filesystem::remove(tmp_path, ec);
        return false;
    }
    return true;
#endif
}

void IpcBridgeService::remove_pairing_token_file() const {
    std::string path;
    {
        std::lock_guard lock(state_mutex_);
        path = token_file_path_;
    }
    if (path.empty()) return;
    std::error_code ec;
    std::filesystem::remove(core::path_from_utf8(path), ec);
}

void IpcBridgeService::bind_main_thread(MainThreadDispatcher* main_thread) {
    if (auto* prev = active_dispatcher(); prev && prev != main_thread) {
        prev->cancel_for_owner(dispatcher_owner_);
    }
    if (main_thread) {
        dispatcher_.store(main_thread, std::memory_order_release);
    } else {
        if (!owned_dispatcher_) {
            owned_dispatcher_ = std::make_unique<MainThreadDispatcher>(kMaxInboxMessages * 2u, logger_);
        }
        dispatcher_.store(owned_dispatcher_.get(), std::memory_order_release);
    }
}

MainThreadDispatcher* IpcBridgeService::active_dispatcher() noexcept {
    return dispatcher_.load(std::memory_order_acquire);
}

std::string IpcBridgeService::build_ws_accept_key(std::string_view client_key) {
    std::string combined;
    combined.reserve(client_key.size() + 36u);
    combined.append(client_key);
    combined.append("258EAFA5-E914-47DA-95CA-C5AB0DC85B11");
    const auto digest = sha1_digest(combined);
    return base64_encode(digest.data(), digest.size());
}

std::string IpcBridgeService::encode_ws_frame(uint8_t opcode, std::string_view payload) {
    std::string frame;
    frame.reserve(payload.size() + 10u);
    frame.push_back(static_cast<char>(0x80u | (opcode & 0x0Fu))); // FIN=1, unmasked server frame
    const size_t n = payload.size();
    if (n <= 125u) {
        frame.push_back(static_cast<char>(n));
    } else if (n <= 65535u) {
        frame.push_back(static_cast<char>(126u));
        frame.push_back(static_cast<char>((n >> 8) & 0xFFu));
        frame.push_back(static_cast<char>(n & 0xFFu));
    } else {
        frame.push_back(static_cast<char>(127u));
        const uint64_t len64 = static_cast<uint64_t>(n);
        for (int shift = 56; shift >= 0; shift -= 8) {
            frame.push_back(static_cast<char>((len64 >> shift) & 0xFFu));
        }
    }
    frame.append(payload.data(), payload.size());
    return frame;
}

bool IpcBridgeService::start_server(uint16_t port,
                                    std::string_view owner_mod_id,
                                    std::string* out_error) {
    std::lock_guard lifecycle_lock(lifecycle_mutex_);
    if (!active_dispatcher()->accepting()) {
        if (out_error) *out_error = "Host is stopping";
        return false;
    }
    if (!track_owner(owner_mod_id)) return false;
    if (!ensure_sockets_initialized()) {
        if (out_error) *out_error = "Socket subsystem initialization failed";
        return false;
    }

    {
        std::lock_guard lock(state_mutex_);
        if (running_.load(std::memory_order_acquire)) {
            if (!owner_mod_id_.empty() && !owner_mod_id.empty() && owner_mod_id_ != owner_mod_id) {
                if (out_error) {
                    *out_error = "IPC loopback server already owned by mod '" + owner_mod_id_ + "'";
                }
                return false;
            }
            return true;
        }
    }

    // Reap a previously exited I/O thread before assigning a new thread handle.
    if (io_thread_.joinable()) {
        stop_requested_.store(true, std::memory_order_release);
        io_thread_.join();
        std::lock_guard lock(state_mutex_);
        if (listen_fd_ != static_cast<intptr_t>(kInvalidNativeSocket)) {
            close_native_socket(static_cast<NativeSocket>(listen_fd_));
            listen_fd_ = static_cast<intptr_t>(kInvalidNativeSocket);
        }
    }

    NativeSocket fd = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (fd == kInvalidNativeSocket) {
        if (out_error) *out_error = "Failed to create loopback TCP socket";
        return false;
    }

    int reuse = 1;
    (void)::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&reuse), sizeof(reuse));

    // STRICTLY bind 127.0.0.1 loopback (never 0.0.0.0!)
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = htons(port);

    if (::bind(fd, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) != 0) {
        close_native_socket(fd);
        if (out_error) *out_error = "Failed to bind 127.0.0.1:" + std::to_string(port);
        return false;
    }

    if (::listen(fd, 8) != 0) {
        close_native_socket(fd);
        if (out_error) *out_error = "Failed to listen on loopback TCP socket";
        return false;
    }

    if (!set_nonblocking(fd)) {
        close_native_socket(fd);
        if (out_error) *out_error = "Failed to configure non-blocking mode";
        return false;
    }

    sockaddr_in bound{};
    socklen_t bound_len = sizeof(bound);
    uint16_t actual_port = port;
    if (::getsockname(fd, reinterpret_cast<sockaddr*>(&bound), &bound_len) == 0) {
        actual_port = ntohs(bound.sin_port);
    }

    const std::string session_token = generate_random_pairing_token();
    rpc_router_.set_session_token(session_token);
    rpc_router_.authorize_dev_mod_scope("ark.repl");
    if (!owner_mod_id.empty()) {
        rpc_router_.authorize_dev_mod_scope(std::string(owner_mod_id));
    }

    {
        std::lock_guard lock(state_mutex_);
        listen_fd_ = static_cast<intptr_t>(fd);
        owner_mod_id_ = std::string(owner_mod_id);
        server_owner_ = core::current_owner();
        outbound_queues_.clear();
        active_clients_.clear();
        stop_requested_.store(false, std::memory_order_release);
        bound_port_.store(actual_port, std::memory_order_release);
        running_.store(true, std::memory_order_release);
    }

    (void)persist_pairing_token_file(session_token);

    io_thread_ = std::thread(&IpcBridgeService::io_thread_main, this);
    if (logger_) {
        const std::string tok_hint = (session_token.size() >= 12u)
                                         ? (session_token.substr(0, 6) + "..." +
                                            session_token.substr(session_token.size() - 4))
                                         : std::string("redacted");
        const std::string tok_file = token_file_path();
        logger_->log(ARK_LOG_INFO, "IpcBridge",
                     "Listening on 127.0.0.1:" + std::to_string(actual_port) +
                     " (loopback TCP JSON-lines + WebSocket; pairing token=" + tok_hint +
                     (tok_file.empty() ? "" : (", file=" + tok_file)) + ")");
    }
    return true;
}

bool IpcBridgeService::stop_server(std::string_view requester_mod_id) {
    std::lock_guard lifecycle_lock(lifecycle_mutex_);
    {
        std::lock_guard lock(state_mutex_);
        if (!running_.load(std::memory_order_acquire) && !io_thread_.joinable()) {
            return true;
        }
        if (core::current_owner() && server_owner_ != core::current_owner()) return false;
        if (!requester_mod_id.empty() && !owner_mod_id_.empty() && owner_mod_id_ != requester_mod_id) {
            return false;
        }
        stop_requested_.store(true, std::memory_order_release);
    }

    if (io_thread_.joinable()) {
        io_thread_.join();
    }

    // The IO thread cannot enqueue more messages now. Old socket events
    // must never be consumed by the next server or a reloaded subscriber.
    {
        core::OwnerScope host({});
        active_dispatcher()->cancel_for_owner(dispatcher_owner_);
    }
    rpc_router_.set_session_token({});
    rpc_router_.set_developer_mode(false);
    rpc_router_.set_allowed_dev_mod_scopes({});
    remove_pairing_token_file();

    {
        std::lock_guard lock(state_mutex_);
        if (listen_fd_ != static_cast<intptr_t>(kInvalidNativeSocket)) {
            close_native_socket(static_cast<NativeSocket>(listen_fd_));
            listen_fd_ = static_cast<intptr_t>(kInvalidNativeSocket);
        }
        outbound_queues_.clear();
        active_clients_.clear();
        owner_mod_id_.clear();
        server_owner_.reset();
        bound_port_.store(0, std::memory_order_release);
        running_.store(false, std::memory_order_release);
    }
    return true;
}

bool IpcBridgeService::owns_server() const {
    std::lock_guard lock(state_mutex_);
    return server_owner_ && core::same_owner(server_owner_);
}

std::string IpcBridgeService::owner_mod_id() const {
    std::lock_guard lock(state_mutex_);
    return owner_mod_id_;
}

size_t IpcBridgeService::client_count() const {
    std::lock_guard lock(state_mutex_);
    return active_clients_.size();
}

bool IpcBridgeService::send_to_client(uint64_t client_id, std::string_view payload) {
    if (payload.size() > kMaxFrameBytes) return false;
    std::lock_guard lock(state_mutex_);
    auto it = active_clients_.find(client_id);
    if (it == active_clients_.end()) return false;
    auto& q = outbound_queues_[client_id];
    if (q.size() >= kMaxInboxMessages) return false;
    if (it->second) {
        q.push_back(encode_ws_frame(0x1u, payload));
    } else {
        std::string line(payload);
        if (line.empty() || line.back() != '\n') line.push_back('\n');
        q.push_back(std::move(line));
    }
    return true;
}

size_t IpcBridgeService::broadcast(std::string_view payload) {
    if (payload.size() > kMaxFrameBytes) return 0;
    std::lock_guard lock(state_mutex_);
    size_t sent = 0;
    for (const auto& [cid, is_ws] : active_clients_) {
        auto& q = outbound_queues_[cid];
        if (q.size() >= kMaxInboxMessages) continue;
        if (is_ws) {
            q.push_back(encode_ws_frame(0x1u, payload));
        } else {
            std::string line(payload);
            if (line.empty() || line.back() != '\n') line.push_back('\n');
            q.push_back(std::move(line));
        }
        ++sent;
    }
    return sent;
}

uint64_t IpcBridgeService::subscribe_message(std::string mod_id, MessageCallback cb) {
    if (!track_owner(mod_id)) return 0;
    if (!cb) return 0;
    std::lock_guard lock(sub_mutex_);
    const uint64_t h = next_sub_handle_++;
    msg_subs_.push_back(MessageSub{h, std::move(mod_id), core::owned_callback(std::move(cb))});
    return h;
}

uint64_t IpcBridgeService::subscribe_client_event(std::string mod_id, ClientEventCallback cb) {
    if (!track_owner(mod_id)) return 0;
    if (!cb) return 0;
    std::lock_guard lock(sub_mutex_);
    const uint64_t h = next_sub_handle_++;
    client_subs_.push_back(ClientSub{h, std::move(mod_id), core::owned_callback(std::move(cb))});
    return h;
}

bool IpcBridgeService::unsubscribe(uint64_t handle) {
    std::lock_guard lock(sub_mutex_);
    auto erase_from = [&](auto& vec) -> bool {
        const size_t before = vec.size();
        vec.erase(std::remove_if(vec.begin(), vec.end(),
                                 [handle](const auto& s) { return core::same_owner(s.activation) && s.handle == handle; }),
                  vec.end());
        return vec.size() != before;
    };
    return erase_from(msg_subs_) || erase_from(client_subs_);
}

void IpcBridgeService::unregister_mod(std::string_view mod_id) {
    if (mod_id.empty()) return;
    {
        std::lock_guard lock(sub_mutex_);
        msg_subs_.erase(std::remove_if(msg_subs_.begin(), msg_subs_.end(),
                                       [mod_id](const auto& s) { return s.activation == core::current_owner() && s.mod_id == mod_id; }),
                        msg_subs_.end());
        client_subs_.erase(std::remove_if(client_subs_.begin(), client_subs_.end(),
                                          [mod_id](const auto& s) { return s.activation == core::current_owner() && s.mod_id == mod_id; }),
                           client_subs_.end());
    }
    bool should_stop = false;
    {
        std::lock_guard lock(state_mutex_);
        should_stop = server_owner_ == core::current_owner() && owner_mod_id_ == mod_id;
    }
    if (should_stop) {
        (void)stop_server();
    }
}

bool IpcBridgeService::is_allowed_ws_origin(std::string_view origin) noexcept {
    if (origin.empty()) return false;
    std::string lower = to_lower_ascii(trim_ascii(origin));
    if (lower.empty() || lower == "null") return false;
    if (lower.starts_with("vscode-webview://")) return true;
    std::string_view rest;
    if (lower.starts_with("http://")) {
        rest = std::string_view(lower).substr(7u);
    } else if (lower.starts_with("https://")) {
        rest = std::string_view(lower).substr(8u);
    } else {
        return false;
    }
    if (rest.empty() || rest.find_first_of("/?#@\\ \r\n\t") != std::string_view::npos) {
        return false;
    }
    std::string_view host;
    std::string_view port;
    if (rest.front() == '[') {
        const size_t close = rest.find(']');
        if (close == std::string_view::npos || close <= 1u) return false;
        host = rest.substr(1u, close - 1u);
        if (close + 1u < rest.size()) {
            if (rest[close + 1u] != ':') return false;
            port = rest.substr(close + 2u);
        }
    } else {
        const size_t colon = rest.rfind(':');
        if (colon != std::string_view::npos) {
            if (rest.find(':') != colon) return false;
            host = rest.substr(0, colon);
            port = rest.substr(colon + 1u);
        } else {
            host = rest;
        }
    }
    if (!port.empty()) {
        if (port.size() > 5u) return false;
        for (char c : port) {
            if (c < '0' || c > '9') return false;
        }
    }
    return host == "127.0.0.1" || host == "localhost" || host == "::1";
}

bool IpcBridgeService::enqueue_inbound(IpcInboundMessage msg, bool authenticated) {
    auto* d = active_dispatcher();
    if (!d) return false;
    const size_t payload_bytes = msg.payload.size();
    const size_t max_frame = authenticated ? kMaxFrameBytes : kMaxUnauthFrameBytes;
    if (payload_bytes > max_frame) {
        return false;
    }
    if (!authenticated) {
        const size_t prev_unauth = pending_unauth_inbound_->fetch_add(1u, std::memory_order_acq_rel);
        if (prev_unauth >= kMaxUnauthInboxMessages) {
            pending_unauth_inbound_->fetch_sub(1u, std::memory_order_acq_rel);
            return false;
        }
    }
    const size_t prev = pending_inbound_->fetch_add(1u, std::memory_order_acq_rel);
    if (prev >= kMaxInboxMessages) {
        pending_inbound_->fetch_sub(1u, std::memory_order_acq_rel);
        if (!authenticated) pending_unauth_inbound_->fetch_sub(1u, std::memory_order_acq_rel);
        return false;
    }
    const size_t prev_bytes = pending_inbound_bytes_->fetch_add(payload_bytes, std::memory_order_acq_rel);
    if (prev_bytes + payload_bytes > kMaxInboxBytes) {
        pending_inbound_bytes_->fetch_sub(payload_bytes, std::memory_order_acq_rel);
        pending_inbound_->fetch_sub(1u, std::memory_order_acq_rel);
        if (!authenticated) pending_unauth_inbound_->fetch_sub(1u, std::memory_order_acq_rel);
        return false;
    }
    auto guard = std::make_shared<AtomicCounterGuard>(pending_inbound_, 1u);
    auto byte_guard = std::make_shared<AtomicCounterGuard>(pending_inbound_bytes_, payload_bytes);
    auto unauth_guard = authenticated
                            ? std::shared_ptr<AtomicCounterGuard>{}
                            : std::make_shared<AtomicCounterGuard>(pending_unauth_inbound_, 1u);
    auto alive = alive_;
    const uint64_t tid = d->post(
        [this, alive = std::move(alive), guard = std::move(guard), byte_guard = std::move(byte_guard),
         unauth_guard = std::move(unauth_guard), msg = std::move(msg)]() {
            if (!alive->load(std::memory_order_acquire)) return;
            deliver_inbound(msg);
        },
        dispatcher_owner_);
    (void)tid;
    return true;
}

void IpcBridgeService::enqueue_client_event(IpcClientEvent ev) {
    auto* d = active_dispatcher();
    if (!d) return;
    auto alive = alive_;
    (void)d->post(
        [this, alive = std::move(alive), ev]() {
            if (!alive->load(std::memory_order_acquire)) return;
            deliver_client_event(ev);
        },
        dispatcher_owner_);
}

void IpcBridgeService::deliver_inbound(const IpcInboundMessage& msg) {
    if (rpc_router_.try_handle_message(msg, *this)) {
        return;
    }
    // Fail-closed: legacy non-JSON-RPC messages MUST also come from an authenticated session.
    if (!rpc_router_.is_client_authenticated(msg.client_id)) {
        (void)send_to_client(
            msg.client_id,
            R"({"ok":false,"error":"Unauthorized: call ark.handshake with the session pairing token first","code":-32004})");
        return;
    }
    std::vector<MessageSub> msubs;
    {
        std::lock_guard lock(sub_mutex_);
        msubs = msg_subs_;
    }
    for (const auto& sub : msubs) {
        if (!sub.cb) continue;
        if (!sub.mod_id.empty() && !rpc_router_.client_authorized_for_mod(msg.client_id, sub.mod_id)) {
            continue;
        }
        sub.cb(msg);
    }
}

void IpcBridgeService::deliver_client_event(const IpcClientEvent& ev) {
    if (!ev.connected) {
        rpc_router_.revoke_client_session(ev.client_id);
    }
    std::vector<ClientSub> csubs;
    {
        std::lock_guard lock(sub_mutex_);
        csubs = client_subs_;
    }
    for (const auto& sub : csubs) {
        if (sub.cb) sub.cb(ev);
    }
}

size_t IpcBridgeService::drain_on_main_thread(size_t max_per_tick) {
    auto* d = active_dispatcher();
    return d ? d->drain(max_per_tick) : 0;
}

void IpcBridgeService::io_thread_main() {
    struct RunningResetGuard {
        IpcBridgeService* self;
        ~RunningResetGuard() {
            self->running_.store(false, std::memory_order_release);
            self->bound_port_.store(0, std::memory_order_release);
        }
    } running_guard{this};

    MainThreadDispatcher::Activity activity(active_dispatcher());
    NativeSocket listen_fd = kInvalidNativeSocket;
    core::OwnerToken owner;
    {
        std::lock_guard lock(state_mutex_);
        listen_fd = static_cast<NativeSocket>(listen_fd_);
        owner = server_owner_;
    }
    // The socket loop must exit on retirement before the owner releases its
    // server. Inbound messages keep their original host dispatch authority.
    core::OwnerScope lease(owner);
    if (!lease.entered()) return;
    core::OwnerScope host({});

    std::vector<ClientState> clients;
    std::array<char, 8192> buf{};
#ifdef _WIN32
    using PollFd = WSAPOLLFD;
    auto do_poll = [](PollFd* fds, size_t count, int timeout_ms) -> int {
        return ::WSAPoll(fds, static_cast<ULONG>(count), timeout_ms);
    };
#else
    using PollFd = struct pollfd;
    auto do_poll = [](PollFd* fds, size_t count, int timeout_ms) -> int {
        return ::poll(fds, static_cast<nfds_t>(count), timeout_ms);
    };
#endif

    std::vector<PollFd> poll_fds;
    auto append_tx = [](ClientState& c, std::string_view data, bool& dead) {
        if (data.size() > kMaxClientTxBytes || c.tx_buf.size() > kMaxClientTxBytes - data.size()) {
            dead = true;
            return;
        }
        c.tx_buf.append(data.data(), data.size());
    };

    while (activity.accepting() && (!owner || owner->active()) &&
           !stop_requested_.load(std::memory_order_acquire)) {
        // Pull queued outbound payloads from main thread into client tx buffers
        {
            std::lock_guard lock(state_mutex_);
            for (auto& c : clients) {
                auto it = outbound_queues_.find(c.id);
                if (it != outbound_queues_.end()) {
                    while (!it->second.empty()) {
                        const auto& front = it->second.front();
                        if (front.size() > kMaxClientTxBytes ||
                            c.tx_buf.size() > kMaxClientTxBytes - front.size()) {
                            c.close_after_flush = true;
                            it->second.clear();
                            break;
                        }
                        c.tx_buf.append(front);
                        it->second.pop_front();
                    }
                }
            }
        }

        poll_fds.clear();
        poll_fds.reserve(clients.size() + 1u);
        PollFd listen_pfd{};
        listen_pfd.fd = listen_fd;
        listen_pfd.events = POLLIN;
        poll_fds.push_back(listen_pfd);

        for (const auto& c : clients) {
            PollFd cpfd{};
            cpfd.fd = c.fd;
            cpfd.events = POLLIN;
            if (!c.tx_buf.empty()) {
                cpfd.events = static_cast<short>(cpfd.events | POLLOUT);
            }
            poll_fds.push_back(cpfd);
        }

        const int ready = do_poll(poll_fds.data(), poll_fds.size(), 15);
        if (!activity.accepting() || (owner && !owner->active())) break;
        if (ready < 0) {
            if (is_would_block()) continue;
            break;
        }
        if (ready == 0) continue;

        const short listen_revents = poll_fds[0].revents;
        const size_t existing_count = clients.size();

        // 1. Service existing clients (read / protocol parse / write) using indices matching poll_fds[1..]
        std::vector<size_t> dead_indices;
        for (size_t i = 0; i < existing_count; ++i) {
            auto& c = clients[i];
            const short revents = poll_fds[i + 1u].revents;
            bool dead = (revents & (POLLERR | POLLNVAL)) != 0;

            const bool client_authed = rpc_router_.is_client_authenticated(c.id);
            const size_t client_max_frame = client_authed ? kMaxFrameBytes : kMaxUnauthFrameBytes;

            if (!dead && (revents & (POLLIN | POLLHUP)) != 0) {
                const int n = recv_raw(c.fd, buf.data(), buf.size());
                if (n > 0) {
                    c.rx_buf.append(buf.data(), static_cast<size_t>(n));
                    const size_t max_rx = client_max_frame + (client_authed ? 65536u : 4096u);
                    if (c.rx_buf.size() > max_rx) {
                        dead = true;
                    }
                } else if (n == 0 || !is_would_block()) {
                    dead = true;
                }
            }

            // Detect protocol: RFC 6455 HTTP WebSocket Upgrade vs Raw TCP JSON-lines
            if (!dead && c.mode == ClientState::Mode::Detecting && !c.rx_buf.empty()) {
                if (c.rx_buf.size() >= 4u && c.rx_buf.compare(0, 4, "GET ") == 0) {
                    const size_t hdr_end = c.rx_buf.find("\r\n\r\n");
                    if (hdr_end != std::string::npos) {
                        const std::string_view hdr(c.rx_buf.data(), hdr_end);
                        std::string ws_key;
                        std::string ws_upgrade;
                        std::string ws_connection;
                        std::string ws_version;
                        std::string ws_origin;
                        bool has_origin = false;
                        size_t pos = 0;
                        while (pos < hdr.size()) {
                            const size_t eol = hdr.find("\r\n", pos);
                            const std::string_view line = (eol == std::string_view::npos)
                                                              ? hdr.substr(pos)
                                                              : hdr.substr(pos, eol - pos);
                            const size_t colon = line.find(':');
                            if (colon != std::string_view::npos) {
                                const std::string hname = to_lower_ascii(trim_ascii(line.substr(0, colon)));
                                const std::string hval = trim_ascii(line.substr(colon + 1));
                                if (hname == "sec-websocket-key") {
                                    ws_key = hval;
                                } else if (hname == "upgrade") {
                                    ws_upgrade = to_lower_ascii(hval);
                                } else if (hname == "connection") {
                                    ws_connection = to_lower_ascii(hval);
                                } else if (hname == "sec-websocket-version") {
                                    ws_version = hval;
                                } else if (hname == "origin") {
                                    ws_origin = hval;
                                    has_origin = true;
                                }
                            }
                            if (eol == std::string_view::npos) break;
                            pos = eol + 2;
                        }
                        const bool valid_ws_headers =
                            !ws_key.empty() &&
                            ws_upgrade == "websocket" &&
                            ws_connection.find("upgrade") != std::string::npos &&
                            ws_version == "13";
                        const bool valid_origin = !has_origin || is_allowed_ws_origin(ws_origin);
                        if (valid_ws_headers && valid_origin) {
                            const std::string accept = build_ws_accept_key(ws_key);
                            std::string resp =
                                "HTTP/1.1 101 Switching Protocols\r\n"
                                "Upgrade: websocket\r\n"
                                "Connection: Upgrade\r\n"
                                "Sec-WebSocket-Accept: " + accept + "\r\n\r\n";
                            append_tx(c, resp, dead);
                            c.rx_buf.erase(0, hdr_end + 4u);
                            c.mode = ClientState::Mode::WebSocket;
                            {
                                std::lock_guard lock(state_mutex_);
                                active_clients_[c.id] = true;
                            }
                        } else {
                            append_tx(c, valid_origin
                                             ? "HTTP/1.1 400 Bad Request\r\nConnection: close\r\n\r\n"
                                             : "HTTP/1.1 403 Forbidden\r\nConnection: close\r\n\r\n",
                                      dead);
                            c.close_after_flush = true;
                            c.rx_buf.clear();
                        }
                    } else if (c.rx_buf.size() > 8192u) {
                        dead = true;
                    }
                } else if (c.rx_buf.size() >= 4u || c.rx_buf.find('\n') != std::string::npos) {
                    c.mode = ClientState::Mode::RawLine;
                }
            }

            // Parse complete frames
            if (!dead && !c.close_after_flush && c.mode == ClientState::Mode::RawLine) {
                while (true) {
                    const size_t nl = c.rx_buf.find('\n');
                    if (nl == std::string::npos) break;
                    std::string line = c.rx_buf.substr(0, nl);
                    c.rx_buf.erase(0, nl + 1u);
                    if (!line.empty() && line.back() == '\r') line.pop_back();
                    if (!line.empty()) {
                        if (line.size() > client_max_frame) {
                            dead = true;
                            break;
                        }
                        (void)enqueue_inbound({c.id, std::move(line), false}, client_authed);
                    }
                }
            } else if (!dead && !c.close_after_flush && c.mode == ClientState::Mode::WebSocket) {
                while (c.rx_buf.size() >= 2u) {
                    const auto b0 = static_cast<uint8_t>(c.rx_buf[0]);
                    const auto b1 = static_cast<uint8_t>(c.rx_buf[1]);
                    const bool fin = (b0 & 0x80u) != 0;
                    if ((b0 & 0x70u) != 0) { // RSV1..3 must be 0 when no extension negotiated
                        dead = true;
                        break;
                    }
                    const uint8_t opcode = b0 & 0x0Fu;
                    const bool masked = (b1 & 0x80u) != 0;
                    // RFC 6455 section 5.1: client-to-server frames MUST be masked.
                    if (!masked) {
                        dead = true;
                        break;
                    }
                    uint64_t plen = b1 & 0x7Fu;
                    size_t hdr_len = 2u;
                    if (plen == 126u) {
                        if (c.rx_buf.size() < 4u) break;
                        plen = (static_cast<uint64_t>(static_cast<uint8_t>(c.rx_buf[2])) << 8) |
                               static_cast<uint64_t>(static_cast<uint8_t>(c.rx_buf[3]));
                        hdr_len = 4u;
                    } else if (plen == 127u) {
                        if (c.rx_buf.size() < 10u) break;
                        plen = 0;
                        for (size_t k = 0; k < 8u; ++k) {
                            plen = (plen << 8) | static_cast<uint8_t>(c.rx_buf[2 + k]);
                        }
                        hdr_len = 10u;
                    }
                    const bool is_control = (opcode & 0x08u) != 0;
                    if (is_control && (!fin || plen > 125u)) {
                        dead = true;
                        break;
                    }
                    if (plen > client_max_frame) {
                        dead = true;
                        break;
                    }
                    const size_t mask_len = 4u;
                    const size_t total = hdr_len + mask_len + static_cast<size_t>(plen);
                    if (c.rx_buf.size() < total) break;

                    std::string payload(static_cast<size_t>(plen), '\0');
                    const size_t data_off = hdr_len + mask_len;
                    const uint8_t mask[4] = {
                        static_cast<uint8_t>(c.rx_buf[hdr_len + 0]),
                        static_cast<uint8_t>(c.rx_buf[hdr_len + 1]),
                        static_cast<uint8_t>(c.rx_buf[hdr_len + 2]),
                        static_cast<uint8_t>(c.rx_buf[hdr_len + 3]),
                    };
                    for (size_t k = 0; k < static_cast<size_t>(plen); ++k) {
                        payload[k] = static_cast<char>(
                            static_cast<uint8_t>(c.rx_buf[data_off + k]) ^ mask[k & 3u]);
                    }
                    c.rx_buf.erase(0, total);

                    if (opcode == 0x8u) { // Close
                        append_tx(c, encode_ws_frame(0x8u, {}), dead);
                        c.close_after_flush = true;
                        break;
                    } else if (opcode == 0x9u) { // Ping -> Pong
                        append_tx(c, encode_ws_frame(0xAu, payload), dead);
                        if (dead) break;
                    } else if (opcode == 0xAu) { // Pong
                        continue;
                    } else if (opcode == 0x1u || opcode == 0x2u) { // Text / Binary
                        if (c.ws_frag_opcode != 0) {
                            dead = true;
                            break;
                        }
                        if (fin) {
                            (void)enqueue_inbound({c.id, std::move(payload), true}, client_authed);
                        } else {
                            c.ws_frag_opcode = opcode;
                            c.ws_frag_buf = std::move(payload);
                        }
                    } else if (opcode == 0x0u) { // Continuation frame
                        if (c.ws_frag_opcode == 0 ||
                            payload.size() > client_max_frame - c.ws_frag_buf.size()) {
                            dead = true;
                            break;
                        }
                        c.ws_frag_buf.append(payload);
                        if (fin) {
                            std::string full = std::move(c.ws_frag_buf);
                            c.ws_frag_buf.clear();
                            c.ws_frag_opcode = 0;
                            (void)enqueue_inbound({c.id, std::move(full), true}, client_authed);
                        }
                    } else {
                        dead = true;
                        break;
                    }
                }
            }

            // Flush outbound bytes immediately on non-blocking socket (avoids waiting an extra poll tick for 101/Pong)
            if (!dead && !c.tx_buf.empty()) {
                const int sent = send_raw(c.fd, c.tx_buf.data(), c.tx_buf.size());
                if (sent > 0) {
                    c.tx_buf.erase(0, static_cast<size_t>(sent));
                } else if (sent < 0 && !is_would_block()) {
                    dead = true;
                }
                if (c.close_after_flush && c.tx_buf.empty()) {
                    dead = true;
                }
            }

            if (dead) {
                dead_indices.push_back(i);
            }
        }

        // Remove dead clients from back to front so indices stay valid.
        for (auto it = dead_indices.rbegin(); it != dead_indices.rend(); ++it) {
            auto& c = clients[*it];
            const uint64_t cid = c.id;
            const bool was_ws = (c.mode == ClientState::Mode::WebSocket);
            close_native_socket(c.fd);
            {
                std::lock_guard lock(state_mutex_);
                active_clients_.erase(cid);
                outbound_queues_.erase(cid);
            }
            enqueue_client_event({cid, false, was_ws});
            clients.erase(clients.begin() + static_cast<std::ptrdiff_t>(*it));
        }

        // 2. Accept new loopback client connections (bounded to kMaxClients)
        if ((listen_revents & POLLIN) != 0) {
            sockaddr_in peer{};
            socklen_t peer_len = sizeof(peer);
            NativeSocket cfd = ::accept(listen_fd, reinterpret_cast<sockaddr*>(&peer), &peer_len);
            if (cfd != kInvalidNativeSocket) {
                if (clients.size() >= kMaxClients) {
                    close_native_socket(cfd);
                } else {
                    (void)set_nonblocking(cfd);
                    int nodelay = 1;
                    (void)::setsockopt(cfd, IPPROTO_TCP, TCP_NODELAY,
                                       reinterpret_cast<const char*>(&nodelay), sizeof(nodelay));
                    uint64_t cid = 0;
                    {
                        std::lock_guard lock(state_mutex_);
                        cid = next_client_id_++;
                        active_clients_[cid] = false;
                    }
                    ClientState cs;
                    cs.id = cid;
                    cs.fd = cfd;
                    clients.push_back(std::move(cs));
                    enqueue_client_event({cid, true, false});
                }
            }
        }
    }

    // Tear down all active client sockets cleanly on stop
    for (auto& c : clients) {
        close_native_socket(c.fd);
    }
    clients.clear();
}

} // namespace ark::runtime
