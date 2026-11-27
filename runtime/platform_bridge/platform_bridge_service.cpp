#include "platform_bridge/platform_bridge_service.hpp"
#include "host/generated/ark_platform_bridge_api.generated.hpp"
#include "ark/core/json.hpp"
#include "ark/core/trampoline_slot_pool.hpp"
#include "data/zip_archive.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <set>
#include <sstream>

namespace ark::runtime {

namespace {

namespace fs = std::filesystem;

uint64_t next_platform_bridge_seq() noexcept {
    static std::atomic<uint64_t> seq{1};
    return seq.fetch_add(1, std::memory_order_relaxed);
}

void copy_cstr(const std::string& src, char* dst, size_t cap) {
    if (!dst || cap == 0) return;
    const size_t n = std::min(src.size(), cap - 1);
    if (n > 0) std::memcpy(dst, src.data(), n);
    dst[n] = '\0';
}

/* ==================== Pure-C++ RFC 6234 SHA-256 ==================== */
class Sha256Ctx {
public:
    Sha256Ctx() { reset(); }

    void reset() {
        h_[0] = 0x6a09e667u; h_[1] = 0xbb67ae85u; h_[2] = 0x3c6ef372u; h_[3] = 0xa54ff53au;
        h_[4] = 0x510e527fu; h_[5] = 0x9b05688cu; h_[6] = 0x1f83d9abu; h_[7] = 0x5be0cd19u;
        total_bytes_ = 0;
        buf_len_ = 0;
    }

    void update(const uint8_t* data, size_t len) {
        total_bytes_ += static_cast<uint64_t>(len);
        size_t offset = 0;
        if (buf_len_ > 0) {
            const size_t take = std::min(64u - buf_len_, len);
            std::memcpy(buf_ + buf_len_, data, take);
            buf_len_ += take;
            offset += take;
            if (buf_len_ == 64) {
                compress(buf_);
                buf_len_ = 0;
            }
        }
        while (offset + 64 <= len) {
            compress(data + offset);
            offset += 64;
        }
        if (offset < len) {
            buf_len_ = len - offset;
            std::memcpy(buf_, data + offset, buf_len_);
        }
    }

    std::string final_hex() {
        const uint64_t total_bits = total_bytes_ * 8ull;
        uint8_t pad[72]{};
        pad[0] = 0x80u;
        const size_t pad_len = (buf_len_ < 56) ? (56u - buf_len_) : (120u - buf_len_);
        update(pad, pad_len);
        uint8_t len_be[8]{};
        for (int i = 0; i < 8; ++i) {
            len_be[i] = static_cast<uint8_t>((total_bits >> (56 - 8 * i)) & 0xFFu);
        }
        update(len_be, 8);

        static constexpr char kHex[] = "0123456789abcdef";
        std::string out(64, '0');
        for (int i = 0; i < 8; ++i) {
            for (int b = 0; b < 4; ++b) {
                const uint8_t v = static_cast<uint8_t>((h_[i] >> (24 - 8 * b)) & 0xFFu);
                out[static_cast<size_t>(i * 8 + b * 2)]     = kHex[v >> 4];
                out[static_cast<size_t>(i * 8 + b * 2 + 1)] = kHex[v & 0x0Fu];
            }
        }
        return out;
    }

private:
    static inline uint32_t rotr(uint32_t x, uint32_t n) { return (x >> n) | (x << (32u - n)); }

    void compress(const uint8_t block[64]) {
        static constexpr uint32_t kK[64] = {
            0x428a2f98u,0x71374491u,0xb5c0fbcfu,0xe9b5dba5u,0x3956c25bu,0x59f111f1u,0x923f82a4u,0xab1c5ed5u,
            0xd807aa98u,0x12835b01u,0x243185beu,0x550c7dc3u,0x72be5d74u,0x80deb1feu,0x9bdc06a7u,0xc19bf174u,
            0xe49b69c1u,0xefbe4786u,0x0fc19dc6u,0x240ca1ccu,0x2de92c6fu,0x4a7484aau,0x5cb0a9dcu,0x76f988dau,
            0x983e5152u,0xa831c66du,0xb00327c8u,0xbf597fc7u,0xc6e00bf3u,0xd5a79147u,0x06ca6351u,0x14292967u,
            0x27b70a85u,0x2e1b2138u,0x4d2c6dfcu,0x53380d13u,0x650a7354u,0x766a0abbu,0x81c2c92eu,0x92722c85u,
            0xa2bfe8a1u,0xa81a664bu,0xc24b8b70u,0xc76c51a3u,0xd192e819u,0xd6990624u,0xf40e3585u,0x106aa070u,
            0x19a4c116u,0x1e376c08u,0x2748774cu,0x34b0bcb5u,0x391c0cb3u,0x4ed8aa4au,0x5b9cca4fu,0x682e6ff3u,
            0x748f82eeu,0x78a5636fu,0x84c87814u,0x8cc70208u,0x90befffau,0xa4506cebu,0xbef9a3f7u,0xc67178f2u
        };
        uint32_t w[64];
        for (int i = 0; i < 16; ++i) {
            w[i] = (static_cast<uint32_t>(block[i * 4]) << 24) |
                   (static_cast<uint32_t>(block[i * 4 + 1]) << 16) |
                   (static_cast<uint32_t>(block[i * 4 + 2]) << 8) |
                   static_cast<uint32_t>(block[i * 4 + 3]);
        }
        for (int i = 16; i < 64; ++i) {
            const uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
            const uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }
        uint32_t a = h_[0], b = h_[1], c = h_[2], d = h_[3];
        uint32_t e = h_[4], f = h_[5], g = h_[6], h = h_[7];
        for (int i = 0; i < 64; ++i) {
            const uint32_t S1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
            const uint32_t ch = (e & f) ^ ((~e) & g);
            const uint32_t t1 = h + S1 + ch + kK[i] + w[i];
            const uint32_t S0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
            const uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
            const uint32_t t2 = S0 + maj;
            h = g; g = f; f = e; e = d + t1;
            d = c; c = b; b = a; a = t1 + t2;
        }
        h_[0] += a; h_[1] += b; h_[2] += c; h_[3] += d;
        h_[4] += e; h_[5] += f; h_[6] += g; h_[7] += h;
    }

    uint32_t h_[8]{};
    uint64_t total_bytes_ = 0;
    uint8_t buf_[64]{};
    size_t buf_len_ = 0;
};

bool path_is_inside_root(const fs::path& candidate, const fs::path& canonical_root) {
    std::error_code ec;
    const fs::path norm = fs::weakly_canonical(candidate, ec);
    if (ec) return false;
    auto rit = canonical_root.begin();
    auto cit = norm.begin();
    for (; rit != canonical_root.end(); ++rit, ++cit) {
        if (cit == norm.end() || *rit != *cit) return false;
    }
    return true;
}

/* C-ABI trampolines */
void capi_get_status(ArkPlatformBridgeStatus* out) {
    if (!out) return;
    std::memset(out, 0, sizeof(*out));
    auto* svc = core::ServiceInstanceSlot<PlatformBridgeService>::get();
    if (!svc) return;
    const auto st = svc->status();
    out->jni_bridge_available = st.jni_bridge_available ? 1 : 0;
    out->zlib_deflate_available = st.zlib_deflate_available ? 1 : 0;
    out->pending_requests = st.pending_requests;
    copy_cstr(st.store_root, out->store_root, sizeof(out->store_root));
    copy_cstr(st.staging_root, out->staging_root, sizeof(out->staging_root));
}

uint64_t capi_show_alert(const char* mod, const char* title, const char* msg, const char* ok_lbl,
                         ArkDialogResultFn cb, void* ud) {
    auto* svc = core::ServiceInstanceSlot<PlatformBridgeService>::get();
    if (!svc) return 0;
    return svc->show_alert(mod ? mod : "", title ? title : "", msg ? msg : "", ok_lbl ? ok_lbl : "OK",
                           [cb, ud](uint64_t id, bool acc, const std::string& txt) {
                               if (cb) cb(id, acc ? 1 : 0, txt.c_str(), ud);
                           });
}

uint64_t capi_show_confirm(const char* mod, const char* title, const char* msg,
                           const char* ok_lbl, const char* cancel_lbl,
                           ArkDialogResultFn cb, void* ud) {
    auto* svc = core::ServiceInstanceSlot<PlatformBridgeService>::get();
    if (!svc) return 0;
    return svc->show_confirm(mod ? mod : "", title ? title : "", msg ? msg : "",
                             ok_lbl ? ok_lbl : "OK", cancel_lbl ? cancel_lbl : "Cancel",
                             [cb, ud](uint64_t id, bool acc, const std::string& txt) {
                                 if (cb) cb(id, acc ? 1 : 0, txt.c_str(), ud);
                             });
}

uint64_t capi_show_text_input(const char* mod, const char* title, const char* hint, const char* init,
                              const char* ok_lbl, const char* cancel_lbl,
                              ArkDialogResultFn cb, void* ud) {
    auto* svc = core::ServiceInstanceSlot<PlatformBridgeService>::get();
    if (!svc) return 0;
    return svc->show_text_input(mod ? mod : "", title ? title : "", hint ? hint : "", init ? init : "",
                                ok_lbl ? ok_lbl : "OK", cancel_lbl ? cancel_lbl : "Cancel",
                                [cb, ud](uint64_t id, bool acc, const std::string& txt) {
                                    if (cb) cb(id, acc ? 1 : 0, txt.c_str(), ud);
                                });
}

uint64_t capi_pick_directory(const char* mod, ArkPickerResultFn cb, void* ud) {
    auto* svc = core::ServiceInstanceSlot<PlatformBridgeService>::get();
    if (!svc) return 0;
    return svc->pick_directory(mod ? mod : "",
                               [cb, ud](uint64_t id, bool ok, const std::string& p, const std::string& e) {
                                   if (cb) cb(id, ok ? 1 : 0, p.c_str(), e.c_str(), ud);
                               });
}

uint64_t capi_pick_file(const char* mod, const char* mime, ArkPickerResultFn cb, void* ud) {
    auto* svc = core::ServiceInstanceSlot<PlatformBridgeService>::get();
    if (!svc) return 0;
    return svc->pick_file(mod ? mod : "", mime ? mime : "*/*",
                          [cb, ud](uint64_t id, bool ok, const std::string& p, const std::string& e) {
                              if (cb) cb(id, ok ? 1 : 0, p.c_str(), e.c_str(), ud);
                          });
}

int32_t capi_extract_zip_secure(const char* zip_path, const char* dest_dir,
                                uint32_t* out_files, uint64_t* out_bytes,
                                char* out_err, size_t out_err_cap) {
    if (!zip_path || !dest_dir) {
        copy_cstr("invalid path", out_err, out_err_cap);
        return 0;
    }
    const auto r = PlatformBridgeService::extract_zip_secure(zip_path, dest_dir);
    if (out_files) *out_files = r.file_count;
    if (out_bytes) *out_bytes = r.total_bytes;
    if (!r.ok) copy_cstr(r.error, out_err, out_err_cap);
    return r.ok ? 1 : 0;
}

int32_t capi_sha256_file(const char* path, char out_hex[65], char* out_err, size_t out_err_cap) {
    if (!path || !out_hex) return 0;
    std::string err;
    auto h = PlatformBridgeService::sha256_file(path, &err);
    if (!h) {
        copy_cstr(err, out_err, out_err_cap);
        return 0;
    }
    std::memcpy(out_hex, h->c_str(), 65);
    return 1;
}

void fill_c_record(const AssetStoreRecord& src, ArkAssetStoreRecord* dst) {
    if (!dst) return;
    std::memset(dst, 0, sizeof(*dst));
    copy_cstr(src.ns, dst->ns, sizeof(dst->ns));
    copy_cstr(src.item_id, dst->item_id, sizeof(dst->item_id));
    copy_cstr(src.revision, dst->revision, sizeof(dst->revision));
    copy_cstr(src.sha256, dst->sha256, sizeof(dst->sha256));
    copy_cstr(src.root_dir, dst->root_dir, sizeof(dst->root_dir));
    dst->file_count = src.file_count;
    dst->total_bytes = src.total_bytes;
}

int32_t capi_store_commit(const char* ns, const char* item_id, const char* staged_dir,
                          ArkAssetStoreRecord* out_rec, char* out_err, size_t out_err_cap) {
    auto* svc = core::ServiceInstanceSlot<PlatformBridgeService>::get();
    if (!svc || !ns || !item_id || !staged_dir) return 0;
    std::string err;
    auto rec = svc->store_commit(ns, item_id, staged_dir, &err);
    if (!rec) {
        copy_cstr(err, out_err, out_err_cap);
        return 0;
    }
    fill_c_record(*rec, out_rec);
    return 1;
}

int32_t capi_store_get(const char* ns, const char* item_id, ArkAssetStoreRecord* out_rec) {
    auto* svc = core::ServiceInstanceSlot<PlatformBridgeService>::get();
    if (!svc || !ns || !item_id) return 0;
    auto rec = svc->store_get(ns, item_id);
    if (!rec) return 0;
    fill_c_record(*rec, out_rec);
    return 1;
}

int32_t capi_store_delete(const char* ns, const char* item_id, char* out_err, size_t out_err_cap) {
    auto* svc = core::ServiceInstanceSlot<PlatformBridgeService>::get();
    if (!svc || !ns || !item_id) return 0;
    std::string err;
    const bool ok = svc->store_delete(ns, item_id, &err);
    if (!ok) copy_cstr(err, out_err, out_err_cap);
    return ok ? 1 : 0;
}

uint32_t capi_store_gc(const char* ns, const char* item_id) {
    auto* svc = core::ServiceInstanceSlot<PlatformBridgeService>::get();
    return (svc && ns && item_id) ? svc->store_gc(ns, item_id) : 0;
}

void capi_unregister_mod(const char* mod) {
    auto* svc = core::ServiceInstanceSlot<PlatformBridgeService>::get();
    if (svc && mod) svc->unregister_mod(mod);
}

uint64_t capi_show_form(const char* mod, const char* title, const char* message,
                        const ArkFormFieldSpec* fields, size_t field_count,
                        const char* ok_lbl, const char* cancel_lbl,
                        ArkDialogResultFn cb, void* ud) {
    auto* svc = core::ServiceInstanceSlot<PlatformBridgeService>::get();
    if (!svc) return 0;
    std::vector<FormFieldSpec> vec;
    const size_t n = std::min<size_t>(field_count, 16u);
    if (fields && n > 0) {
        vec.reserve(n);
        for (size_t i = 0; i < n; ++i) {
            FormFieldSpec f;
            f.key = fields[i].key ? fields[i].key : "";
            f.label = fields[i].label ? fields[i].label : f.key;
            f.hint = fields[i].hint ? fields[i].hint : "";
            f.initial_value = fields[i].initial_value ? fields[i].initial_value : "";
            f.is_password = (fields[i].is_password != 0);
            if (!f.key.empty()) vec.push_back(std::move(f));
        }
    }
    return svc->show_form(mod ? mod : "", title ? title : "", message ? message : "", vec,
                          ok_lbl ? ok_lbl : "OK", cancel_lbl ? cancel_lbl : "Cancel",
                          [cb, ud](uint64_t id, bool acc, const std::string& txt) {
                              if (cb) cb(id, acc ? 1 : 0, txt.c_str(), ud);
                          });
}

} // namespace

PlatformBridgeService::PlatformBridgeService(std::string store_root,
                                             std::string staging_root,
                                             core::ILogger* logger,
                                             MainThreadDispatcher* main_thread)
    : store_root_(std::move(store_root)),
      staging_root_(std::move(staging_root)),
      logger_(logger),
      dispatcher_owner_("ark:platform_bridge#" + std::to_string(next_platform_bridge_seq())),
      alive_(std::make_shared<std::atomic<bool>>(true)) {
    if (main_thread) {
        dispatcher_.store(main_thread, std::memory_order_release);
    } else {
        owned_dispatcher_ = std::make_unique<MainThreadDispatcher>(
            MainThreadDispatcher::kDefaultMaxQueueSize, logger_);
        dispatcher_.store(owned_dispatcher_.get(), std::memory_order_release);
    }
    c_api_ = idl::make_ArkPlatformBridgeAPI(
        &capi_get_status,
        &capi_show_alert,
        &capi_show_confirm,
        &capi_show_text_input,
        &capi_pick_directory,
        &capi_pick_file,
        &capi_extract_zip_secure,
        &capi_sha256_file,
        &capi_store_commit,
        &capi_store_get,
        &capi_store_delete,
        &capi_store_gc,
        &capi_unregister_mod,
        &capi_show_form);
}

PlatformBridgeService::~PlatformBridgeService() {
    alive_->store(false, std::memory_order_release);
    if (auto* d = active_dispatcher()) {
        d->cancel_for_owner(dispatcher_owner_);
    }
    active_guard_.reset();
}

void PlatformBridgeService::bind_main_thread(MainThreadDispatcher* main_thread) {
    if (auto* prev = active_dispatcher(); prev && prev != main_thread) {
        prev->cancel_for_owner(dispatcher_owner_);
    }
    if (main_thread) {
        dispatcher_.store(main_thread, std::memory_order_release);
    } else {
        if (!owned_dispatcher_) {
            owned_dispatcher_ = std::make_unique<MainThreadDispatcher>(
                MainThreadDispatcher::kDefaultMaxQueueSize, logger_);
        }
        dispatcher_.store(owned_dispatcher_.get(), std::memory_order_release);
    }
}

MainThreadDispatcher* PlatformBridgeService::active_dispatcher() noexcept {
    return dispatcher_.load(std::memory_order_acquire);
}

void PlatformBridgeService::log(ArkLogLevel level, std::string_view msg) const {
    if (logger_) logger_->log(level, "PlatformBridge", msg);
}

void PlatformBridgeService::bind_jni_dispatch(JniDispatch dispatch) {
    std::lock_guard lock(mutex_);
    jni_ = std::move(dispatch);
    jni_available_ = static_cast<bool>(jni_.show_alert || jni_.pick_directory || jni_.pick_file);
}

bool PlatformBridgeService::export_to_mod_bus(core::ModBus& bus) {
    active_guard_.bind(this);
    return idl::export_api(bus, c_api_);
}

bool PlatformBridgeService::is_valid_store_token(std::string_view token) noexcept {
    if (token.empty() || token.size() > 96) return false;
    for (unsigned char c : token) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                        (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.';
        if (!ok) return false;
    }
    if (token == "." || token == ".." || token.find("..") != std::string_view::npos) return false;
    return true;
}

bool PlatformBridgeService::is_safe_relative_entry_path(std::string_view rel_path) noexcept {
    return SecureZipExtractor::is_safe_relative_entry_path(rel_path);
}

bool PlatformBridgeService::is_blocked_executable_filename(std::string_view name) noexcept {
    return SecureZipExtractor::is_blocked_executable_filename(name);
}

bool PlatformBridgeService::has_blocked_binary_magic(const uint8_t* data, size_t len) noexcept {
    return SecureZipExtractor::has_blocked_binary_magic(data, len);
}

std::string PlatformBridgeService::sha256_bytes(const void* data, size_t len) {
    Sha256Ctx ctx;
    if (data && len > 0) ctx.update(static_cast<const uint8_t*>(data), len);
    return ctx.final_hex();
}

std::optional<std::string> PlatformBridgeService::sha256_file(const std::string& path, std::string* out_error) {
    std::ifstream ifs(path, std::ios::binary);
    if (!ifs.is_open()) {
        if (out_error) *out_error = "Failed to open file for SHA-256: " + path;
        return std::nullopt;
    }
    Sha256Ctx ctx;
    std::vector<uint8_t> buf(65536);
    while (ifs) {
        ifs.read(reinterpret_cast<char*>(buf.data()), static_cast<std::streamsize>(buf.size()));
        const auto got = static_cast<size_t>(ifs.gcount());
        if (got > 0) ctx.update(buf.data(), got);
    }
    if (ifs.bad()) {
        if (out_error) *out_error = "I/O error hashing file: " + path;
        return std::nullopt;
    }
    return ctx.final_hex();
}

ZipExtractResult PlatformBridgeService::extract_zip_secure(const std::string& zip_path,
                                                           const std::string& dest_dir) {
    const auto r = SecureZipExtractor::extract(zip_path, dest_dir);
    return ZipExtractResult{r.ok, r.file_count, r.total_bytes, r.error};
}

std::optional<AssetStoreRecord> PlatformBridgeService::store_commit(std::string_view ns,
                                                                    std::string_view item_id,
                                                                    const std::string& staged_dir,
                                                                    std::string* out_error) {
    if (!is_valid_store_token(ns) || !is_valid_store_token(item_id)) {
        if (out_error) *out_error = "Invalid asset store namespace or item_id";
        return std::nullopt;
    }
    std::error_code ec;
    if (store_root_.empty() || !fs::is_directory(staged_dir, ec)) {
        if (out_error) *out_error = "Invalid store root or staged directory";
        return std::nullopt;
    }

    /* 1. Walk staged_dir safely, reject symlinks/executables/ELF/DEX, compute per-file SHA-256 */
    struct StagedFile {
        std::string rel;
        fs::path src;
        std::string sha256;
        uint64_t size = 0;
    };
    std::vector<StagedFile> files;
    const fs::path src_root = fs::weakly_canonical(staged_dir, ec);
    if (ec) {
        if (out_error) *out_error = "Cannot canonicalize staged directory";
        return std::nullopt;
    }

    for (auto it = fs::recursive_directory_iterator(src_root, fs::directory_options::none, ec);
         !ec && it != fs::recursive_directory_iterator(); ++it) {
        if (it.depth() > 10) {
            if (out_error) *out_error = "Staged directory exceeds max depth";
            return std::nullopt;
        }
        const auto st = it->symlink_status(ec);
        if (ec || fs::is_symlink(st)) {
            if (out_error) *out_error = "Symlinks are forbidden in staged assets";
            return std::nullopt;
        }
        if (!fs::is_regular_file(st)) continue;
        if (files.size() >= 4096) {
            if (out_error) *out_error = "Staged asset exceeds 4096 file limit";
            return std::nullopt;
        }

        const std::string rel = fs::relative(it->path(), src_root, ec).generic_string();
        if (ec || rel == ".ark_manifest.sha256" || !is_safe_relative_entry_path(rel) ||
            is_blocked_executable_filename(rel)) {
            if (out_error) *out_error = "Blocked or unsafe file in staged assets: " + rel;
            return std::nullopt;
        }

        uint8_t head[4]{};
        {
            std::ifstream hfs(it->path(), std::ios::binary);
            hfs.read(reinterpret_cast<char*>(head), 4);
            const auto got = static_cast<size_t>(hfs.gcount());
            if (has_blocked_binary_magic(head, got)) {
                if (out_error) *out_error = "Blocked ELF/DEX binary payload: " + rel;
                return std::nullopt;
            }
        }

        std::string herr;
        auto digest = sha256_file(it->path().string(), &herr);
        if (!digest) {
            if (out_error) *out_error = herr;
            return std::nullopt;
        }
        const uint64_t fsz = fs::file_size(it->path(), ec);
        files.push_back(StagedFile{rel, it->path(), *digest, fsz});
    }

    if (ec || files.empty()) {
        if (out_error) *out_error = "Staged directory contains no regular files";
        return std::nullopt;
    }

    std::sort(files.begin(), files.end(),
              [](const StagedFile& a, const StagedFile& b) { return a.rel < b.rel; });

    std::ostringstream manifest;
    uint64_t total_bytes = 0;
    for (const auto& f : files) {
        manifest << f.sha256 << "  " << f.size << "  " << f.rel << '\n';
        total_bytes += f.size;
    }
    const std::string manifest_str = manifest.str();
    const std::string bundle_sha = sha256_bytes(manifest_str.data(), manifest_str.size());
    const std::string rev = bundle_sha.substr(0, 16);

    /* 2. Materialize into <store_root>/<ns>/<item_id>/rev_<rev>/ */
    fs::create_directories(store_root_, ec);
    const fs::path item_root = fs::path(store_root_) / std::string(ns) / std::string(item_id);
    const fs::path rev_dir   = item_root / ("rev_" + rev);
    fs::create_directories(rev_dir, ec);
    if (ec) {
        if (out_error) *out_error = "Failed to create revision directory";
        return std::nullopt;
    }

    for (const auto& f : files) {
        const fs::path dst = rev_dir / fs::path(f.rel);
        fs::create_directories(dst.parent_path(), ec);
        fs::copy_file(f.src, dst, fs::copy_options::overwrite_existing, ec);
        if (ec) {
            if (out_error) *out_error = "Failed to store file: " + f.rel;
            return std::nullopt;
        }
    }

    /* 3. Write revision manifest & atomically switch current.rev */
    {
        std::ofstream mfs(rev_dir / ".ark_manifest.sha256", std::ios::binary | std::ios::trunc);
        mfs << manifest_str;
    }
    {
        const fs::path cur_tmp = item_root / "current.rev.tmp";
        const fs::path cur_dst = item_root / "current.rev";
        std::ofstream cfs(cur_tmp, std::ios::binary | std::ios::trunc);
        cfs << rev << '\n' << bundle_sha << '\n' << files.size() << '\n' << total_bytes << '\n';
        cfs.close();
        fs::rename(cur_tmp, cur_dst, ec);
        if (ec) {
            fs::copy_file(cur_tmp, cur_dst, fs::copy_options::overwrite_existing, ec);
            fs::remove(cur_tmp, ec);
        }
    }

    AssetStoreRecord rec;
    rec.ns = std::string(ns);
    rec.item_id = std::string(item_id);
    rec.revision = rev;
    rec.sha256 = bundle_sha;
    rec.root_dir = rev_dir.string();
    rec.file_count = static_cast<uint32_t>(files.size());
    rec.total_bytes = total_bytes;
    return rec;
}

std::optional<AssetStoreRecord> PlatformBridgeService::store_get(std::string_view ns,
                                                                 std::string_view item_id) const {
    if (!is_valid_store_token(ns) || !is_valid_store_token(item_id) || store_root_.empty()) {
        return std::nullopt;
    }
    const fs::path item_root = fs::path(store_root_) / std::string(ns) / std::string(item_id);
    std::ifstream ifs(item_root / "current.rev", std::ios::binary);
    if (!ifs.is_open()) return std::nullopt;

    AssetStoreRecord rec;
    rec.ns = std::string(ns);
    rec.item_id = std::string(item_id);
    std::getline(ifs, rec.revision);
    std::getline(ifs, rec.sha256);
    ifs >> rec.file_count >> rec.total_bytes;
    if (!rec.revision.empty() && rec.revision.back() == '\r') rec.revision.pop_back();
    if (!rec.sha256.empty() && rec.sha256.back() == '\r') rec.sha256.pop_back();
    const auto is_hex = [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); };
    if (!ifs || rec.revision.size() != 16 || rec.sha256.size() != 64 || !rec.sha256.starts_with(rec.revision) ||
        !std::all_of(rec.sha256.begin(), rec.sha256.end(), is_hex) ||
        rec.file_count == 0 || rec.file_count > 4096) return std::nullopt;
    const fs::path rev_dir = item_root / ("rev_" + rec.revision);
    std::error_code ec;
    if (!fs::is_directory(rev_dir, ec)) return std::nullopt;
    rec.root_dir = rev_dir.string();
    return rec;
}

bool PlatformBridgeService::store_verify(std::string_view ns, std::string_view item_id,
                                         std::string* out_error) const {
    const auto fail = [&](std::string_view message) {
        if (out_error) *out_error = message;
        return false;
    };
    const auto record = store_get(ns, item_id);
    if (!record) return fail("Asset revision is unavailable");
    const fs::path root(record->root_dir);
    std::error_code ec;
    const auto canonical_root = fs::canonical(root, ec);
    const auto canonical_store = fs::canonical(store_root_, ec);
    if (ec || !path_is_inside_root(canonical_root, canonical_store)) return fail("Invalid asset revision root");
    const auto manifest_path = root / ".ark_manifest.sha256";
    const auto manifest_size = fs::file_size(manifest_path, ec);
    if (ec || manifest_size > 16 * 1024 * 1024) return fail("Invalid asset manifest size");
    std::ifstream in(manifest_path, std::ios::binary);
    std::string manifest(static_cast<size_t>(manifest_size), '\0');
    if (!in || !in.read(manifest.data(), static_cast<std::streamsize>(manifest.size())) ||
        sha256_bytes(manifest.data(), manifest.size()) != record->sha256) return fail("Asset manifest checksum failed");

    std::istringstream rows(manifest);
    std::string line;
    uint32_t count = 0;
    uint64_t total = 0;
    while (std::getline(rows, line)) {
        constexpr size_t kSizeStart = 66;
        const auto separator = line.find("  ", kSizeStart);
        if (line.size() < kSizeStart || line.compare(64, 2, "  ") != 0 || separator == std::string::npos) {
            return fail("Invalid asset manifest entry");
        }
        const std::string_view rel(line.data() + separator + 2, line.size() - separator - 2);
        if (!is_safe_relative_entry_path(rel) || is_blocked_executable_filename(rel)) return fail("Invalid asset name");
        const fs::path path = root / fs::path(rel);
        if (!path_is_inside_root(path, canonical_root)) return fail("Asset escapes revision root");
        const auto size = fs::file_size(path, ec);
        if (ec || std::to_string(size) != std::string_view(line).substr(kSizeStart, separator - kSizeStart) ||
            size > UINT64_MAX - total) return fail("Asset size mismatch: " + std::string(rel));
        const auto sha = sha256_file(path.string());
        if (!sha || *sha != std::string_view(line).substr(0, 64)) return fail("Asset checksum failed: " + std::string(rel));
        ++count;
        total += size;
    }
    if (count != record->file_count || total != record->total_bytes) return fail("Asset manifest totals mismatch");
    return true;
}

std::vector<AssetStoreRecord> PlatformBridgeService::store_list(std::string_view ns) const {
    std::vector<AssetStoreRecord> out;
    if (!is_valid_store_token(ns) || store_root_.empty()) return out;
    std::error_code ec;
    const fs::path ns_dir = fs::path(store_root_) / std::string(ns);
    if (!fs::is_directory(ns_dir, ec)) return out;
    for (const auto& ent : fs::directory_iterator(ns_dir, ec)) {
        if (ec || !ent.is_directory()) continue;
        const std::string item_id = ent.path().filename().string();
        if (auto rec = store_get(ns, item_id)) {
            out.push_back(std::move(*rec));
        }
    }
    std::sort(out.begin(), out.end(),
              [](const AssetStoreRecord& a, const AssetStoreRecord& b) { return a.item_id < b.item_id; });
    return out;
}

bool PlatformBridgeService::store_delete(std::string_view ns, std::string_view item_id, std::string* out_error) {
    if (!is_valid_store_token(ns) || !is_valid_store_token(item_id) || store_root_.empty()) {
        if (out_error) *out_error = "Invalid namespace or item_id";
        return false;
    }
    std::error_code ec;
    const fs::path canon_store = fs::weakly_canonical(store_root_, ec);
    const fs::path item_root = fs::path(store_root_) / std::string(ns) / std::string(item_id);
    if (!path_is_inside_root(item_root, canon_store)) {
        if (out_error) *out_error = "Store path escapes store_root";
        return false;
    }
    fs::remove_all(item_root, ec);
    if (ec) {
        if (out_error) *out_error = ec.message();
        return false;
    }
    return true;
}

uint32_t PlatformBridgeService::store_gc(std::string_view ns, std::string_view item_id) {
    const auto cur = store_get(ns, item_id);
    if (!cur) return 0;
    const std::string keep_name = "rev_" + cur->revision;
    const fs::path item_root = fs::path(store_root_) / std::string(ns) / std::string(item_id);
    std::error_code ec;
    uint32_t removed = 0;
    for (const auto& ent : fs::directory_iterator(item_root, ec)) {
        if (ec || !ent.is_directory()) continue;
        const std::string name = ent.path().filename().string();
        if (name.rfind("rev_", 0) == 0 && name != keep_name) {
            fs::remove_all(ent.path(), ec);
            if (!ec) ++removed;
        }
    }
    return removed;
}

uint64_t PlatformBridgeService::show_alert(std::string owner_mod_id,
                                           const std::string& title,
                                           const std::string& message,
                                           const std::string& ok_label,
                                           DialogCallback cb) {
    uint64_t req_id = 0;
    std::function<void(uint64_t, const std::string&, const std::string&, const std::string&)> fn;
    {
        std::lock_guard lock(mutex_);
        req_id = next_req_id_++;
        if (cb) pending_dialogs_[req_id] = PendingDialog{std::move(owner_mod_id), std::move(cb)};
        fn = jni_.show_alert;
    }
    if (fn) {
        fn(req_id, title, message, ok_label);
    } else {
        post_dialog_result(req_id, false, "JNI platform bridge not installed");
    }
    return req_id;
}

uint64_t PlatformBridgeService::show_confirm(std::string owner_mod_id,
                                             const std::string& title,
                                             const std::string& message,
                                             const std::string& ok_label,
                                             const std::string& cancel_label,
                                             DialogCallback cb) {
    uint64_t req_id = 0;
    std::function<void(uint64_t, const std::string&, const std::string&, const std::string&, const std::string&)> fn;
    {
        std::lock_guard lock(mutex_);
        req_id = next_req_id_++;
        if (cb) pending_dialogs_[req_id] = PendingDialog{std::move(owner_mod_id), std::move(cb)};
        fn = jni_.show_confirm;
    }
    if (fn) {
        fn(req_id, title, message, ok_label, cancel_label);
    } else {
        post_dialog_result(req_id, false, "JNI platform bridge not installed");
    }
    return req_id;
}

uint64_t PlatformBridgeService::show_text_input(std::string owner_mod_id,
                                                const std::string& title,
                                                const std::string& hint,
                                                const std::string& initial_text,
                                                const std::string& ok_label,
                                                const std::string& cancel_label,
                                                DialogCallback cb) {
    uint64_t req_id = 0;
    std::function<void(uint64_t, const std::string&, const std::string&, const std::string&, const std::string&, const std::string&)> fn;
    {
        std::lock_guard lock(mutex_);
        req_id = next_req_id_++;
        if (cb) pending_dialogs_[req_id] = PendingDialog{std::move(owner_mod_id), std::move(cb)};
        fn = jni_.show_text_input;
    }
    if (fn) {
        fn(req_id, title, hint, initial_text, ok_label, cancel_label);
    } else {
        post_dialog_result(req_id, false, "");
    }
    return req_id;
}

uint64_t PlatformBridgeService::show_form(std::string owner_mod_id,
                                          const std::string& title,
                                          const std::string& message,
                                          const std::vector<FormFieldSpec>& fields,
                                          const std::string& ok_label,
                                          const std::string& cancel_label,
                                          DialogCallback cb) {
    core::json::JsonArray arr;
    const size_t count = std::min<size_t>(fields.size(), 16u);
    arr.reserve(count);
    for (size_t i = 0; i < count; ++i) {
        core::json::JsonObject obj;
        obj.emplace_back("key", core::json::JsonVal{fields[i].key});
        obj.emplace_back("label", core::json::JsonVal{fields[i].label});
        obj.emplace_back("hint", core::json::JsonVal{fields[i].hint});
        obj.emplace_back("initial", core::json::JsonVal{fields[i].initial_value});
        obj.emplace_back("password", core::json::JsonVal{fields[i].is_password});
        arr.emplace_back(core::json::JsonVal{std::move(obj)});
    }
    const std::string fields_json = core::json::serialize(core::json::JsonVal{std::move(arr)});

    uint64_t req_id = 0;
    std::function<void(uint64_t, const std::string&, const std::string&, const std::string&, const std::string&, const std::string&)> fn;
    {
        std::lock_guard lock(mutex_);
        req_id = next_req_id_++;
        if (cb) pending_dialogs_[req_id] = PendingDialog{std::move(owner_mod_id), std::move(cb)};
        fn = jni_.show_form;
    }
    if (fn) {
        fn(req_id, title, message, fields_json, ok_label, cancel_label);
    } else {
        post_dialog_result(req_id, false, "");
    }
    return req_id;
}

uint64_t PlatformBridgeService::pick_directory(std::string owner_mod_id, PickerCallback cb) {
    uint64_t req_id = 0;
    std::function<void(uint64_t)> fn;
    {
        std::lock_guard lock(mutex_);
        req_id = next_req_id_++;
        if (cb) pending_pickers_[req_id] = PendingPicker{std::move(owner_mod_id), std::move(cb)};
        fn = jni_.pick_directory;
    }
    if (fn) {
        fn(req_id);
    } else {
        post_picker_result(req_id, false, "", "Android SAF JNI bridge not installed (package ArkPlatformBridge DEX)");
    }
    return req_id;
}

uint64_t PlatformBridgeService::pick_file(std::string owner_mod_id,
                                          const std::string& mime_type,
                                          PickerCallback cb) {
    uint64_t req_id = 0;
    std::function<void(uint64_t, const std::string&)> fn;
    {
        std::lock_guard lock(mutex_);
        req_id = next_req_id_++;
        if (cb) pending_pickers_[req_id] = PendingPicker{std::move(owner_mod_id), std::move(cb)};
        fn = jni_.pick_file;
    }
    if (fn) {
        fn(req_id, mime_type);
    } else {
        post_picker_result(req_id, false, "", "Android SAF JNI bridge not installed (package ArkPlatformBridge DEX)");
    }
    return req_id;
}

void PlatformBridgeService::post_dialog_result(uint64_t req_id, bool accepted, std::string text) {
    std::string owner = dispatcher_owner_;
    {
        std::lock_guard lock(mutex_);
        if (auto it = pending_dialogs_.find(req_id);
            it != pending_dialogs_.end() && !it->second.owner_mod_id.empty()) {
            owner = it->second.owner_mod_id;
        }
    }
    auto* d = active_dispatcher();
    if (!d) return;
    CompletedEvent ev{false, req_id, accepted, std::move(text), ""};
    auto alive = alive_;
    (void)d->post(
        [this, alive = std::move(alive), ev = std::move(ev)]() {
            if (!alive->load(std::memory_order_acquire)) return;
            deliver_completed_event(ev);
        },
        owner);
}

void PlatformBridgeService::post_picker_result(uint64_t req_id, bool ok, std::string staged_path, std::string error) {
    std::string owner = dispatcher_owner_;
    {
        std::lock_guard lock(mutex_);
        if (auto it = pending_pickers_.find(req_id);
            it != pending_pickers_.end() && !it->second.owner_mod_id.empty()) {
            owner = it->second.owner_mod_id;
        }
    }
    auto* d = active_dispatcher();
    if (!d) return;
    CompletedEvent ev{true, req_id, ok, std::move(staged_path), std::move(error)};
    auto alive = alive_;
    (void)d->post(
        [this, alive = std::move(alive), ev = std::move(ev)]() {
            if (!alive->load(std::memory_order_acquire)) return;
            deliver_completed_event(ev);
        },
        owner);
}

void PlatformBridgeService::deliver_completed_event(const CompletedEvent& ev) {
    if (!ev.is_picker) {
        DialogCallback cb;
        {
            std::lock_guard lock(mutex_);
            auto it = pending_dialogs_.find(ev.req_id);
            if (it != pending_dialogs_.end()) {
                cb = std::move(it->second.cb);
                pending_dialogs_.erase(it);
            }
        }
        if (cb) cb(ev.req_id, ev.ok_or_accepted, ev.text_or_path);
    } else {
        PickerCallback cb;
        {
            std::lock_guard lock(mutex_);
            auto it = pending_pickers_.find(ev.req_id);
            if (it != pending_pickers_.end()) {
                cb = std::move(it->second.cb);
                pending_pickers_.erase(it);
            }
        }
        if (cb) cb(ev.req_id, ev.ok_or_accepted, ev.text_or_path, ev.error);
    }
}

void PlatformBridgeService::drain_on_main_thread() {
    if (auto* d = active_dispatcher()) {
        (void)d->drain(0);
    }
}

void PlatformBridgeService::unregister_mod(std::string_view mod_id) {
    if (mod_id.empty()) return;
    std::lock_guard lock(mutex_);
    for (auto it = pending_dialogs_.begin(); it != pending_dialogs_.end(); ) {
        if (it->second.owner_mod_id == mod_id) it = pending_dialogs_.erase(it);
        else ++it;
    }
    for (auto it = pending_pickers_.begin(); it != pending_pickers_.end(); ) {
        if (it->second.owner_mod_id == mod_id) it = pending_pickers_.erase(it);
        else ++it;
    }
}

PlatformBridgeStatus PlatformBridgeService::status() const {
    std::lock_guard lock(mutex_);
    PlatformBridgeStatus st;
    st.jni_bridge_available = jni_available_;
    st.zlib_deflate_available = SecureZipExtractor::has_zlib_deflate();
    st.pending_requests = static_cast<uint32_t>(pending_dialogs_.size() + pending_pickers_.size());
    st.store_root = store_root_;
    st.staging_root = staging_root_;
    return st;
}

} // namespace ark::runtime
