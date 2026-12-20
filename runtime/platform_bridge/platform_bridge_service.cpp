#include "platform_bridge/platform_bridge_service.hpp"
#include "host/generated/ark_platform_bridge_api.generated.hpp"
#include "ark/core/crc32.hpp"
#include "ark/core/crypto.hpp"
#include "ark/core/fs_utf8.hpp"
#include "ark/core/json.hpp"
#include "ark/core/trampoline_slot_pool.hpp"
#include "data/atomic_document_store.hpp"
#include "data/package_repackager.hpp"
#include "data/zip_archive.hpp"

#include <algorithm>
#include <type_traits>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <set>
#include <sstream>
#include <thread>
#include <utility>
#if defined(_WIN32)
#include <process.h>
#else
#include <unistd.h>
#endif

namespace ark::runtime {

namespace {

namespace fs = std::filesystem;

// Local namespace for bridge labels and temporary file names only.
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
    core::OwnerScope executor(core::native_resource_owner(mod ? mod : ""));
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
    core::OwnerScope executor(core::native_resource_owner(mod ? mod : ""));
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
    core::OwnerScope executor(core::native_resource_owner(mod ? mod : ""));
    auto* svc = core::ServiceInstanceSlot<PlatformBridgeService>::get();
    if (!svc) return 0;
    return svc->show_text_input(mod ? mod : "", title ? title : "", hint ? hint : "", init ? init : "",
                                ok_lbl ? ok_lbl : "OK", cancel_lbl ? cancel_lbl : "Cancel",
                                [cb, ud](uint64_t id, bool acc, const std::string& txt) {
                                    if (cb) cb(id, acc ? 1 : 0, txt.c_str(), ud);
                                });
}

uint64_t capi_pick_directory(const char* mod, ArkPickerResultFn cb, void* ud) {
    core::OwnerScope executor(core::native_resource_owner(mod ? mod : ""));
    auto* svc = core::ServiceInstanceSlot<PlatformBridgeService>::get();
    if (!svc) return 0;
    return svc->pick_directory(mod ? mod : "",
                               [cb, ud](uint64_t id, bool ok, const std::string& p, const std::string& e) {
                                   if (cb) cb(id, ok ? 1 : 0, p.c_str(), e.c_str(), ud);
                               });
}

uint64_t capi_pick_file(const char* mod, const char* mime, ArkPickerResultFn cb, void* ud) {
    core::OwnerScope executor(core::native_resource_owner(mod ? mod : ""));
    auto* svc = core::ServiceInstanceSlot<PlatformBridgeService>::get();
    if (!svc) return 0;
    return svc->pick_file(mod ? mod : "", mime ? mime : "*/*",
                          [cb, ud](uint64_t id, bool ok, const std::string& p, const std::string& e) {
                              if (cb) cb(id, ok ? 1 : 0, p.c_str(), e.c_str(), ud);
                          });
}

uint64_t capi_export_file_to_directory(const char* mod, const char* src_path,
                                       const char* suggested_name, const char* mime_type,
                                       ArkPickerResultFn cb, void* ud) {
    core::OwnerScope executor(core::native_resource_owner(mod ? mod : ""));
    auto* svc = core::ServiceInstanceSlot<PlatformBridgeService>::get();
    if (!svc) return 0;
    return svc->export_file_to_directory(
        mod ? mod : "",
        src_path ? src_path : "",
        suggested_name ? suggested_name : "",
        mime_type ? mime_type : "application/octet-stream",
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
    core::OwnerScope executor(core::native_resource_owner(mod ? mod : ""));
    auto* svc = core::ServiceInstanceSlot<PlatformBridgeService>::get();
    if (svc && mod) svc->unregister_mod(mod);
}

uint64_t capi_show_form(const char* mod, const char* title, const char* message,
                        const ArkFormFieldSpec* fields, size_t field_count,
                        const char* ok_lbl, const char* cancel_lbl,
                        ArkDialogResultFn cb, void* ud) {
    core::OwnerScope executor(core::native_resource_owner(mod ? mod : ""));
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

int32_t capi_show_toast(const char* message, int32_t long_duration) {
    auto* svc = core::ServiceInstanceSlot<PlatformBridgeService>::get();
    if (!svc || !message) return 0;
    return svc->show_toast(message, long_duration != 0) ? 1 : 0;
}

uint64_t capi_process_image(const char* mod,
                            const ArkImageProcessSpec* spec,
                            ArkImageResultFn cb,
                            void* ud) {
    core::OwnerScope executor(core::native_resource_owner(mod ? mod : ""));
    auto* svc = core::ServiceInstanceSlot<PlatformBridgeService>::get();
    if (!svc || !spec || spec->struct_size < sizeof(ArkImageProcessSpec) ||
        !spec->src_path || !spec->dst_path) {
        return 0;
    }
    ImageProcessSpec s;
    s.src_path = spec->src_path;
    s.dst_path = spec->dst_path;
    s.width = spec->width;
    s.height = spec->height;
    if (spec->fit && spec->fit[0]) s.fit = spec->fit;
    if (spec->format && spec->format[0]) s.format = spec->format;
    if (spec->quality > 0) s.quality = spec->quality;
    if (spec->bg_color && spec->bg_color[0]) s.bg_color = spec->bg_color;
    if (spec->max_input_pixels > 0) s.max_input_pixels = spec->max_input_pixels;
    return svc->process_image(mod ? mod : "", s, [cb, ud](uint64_t id, const ImageProcessResult& r) {
        if (cb) cb(id, r.ok ? 1 : 0, r.width, r.height, r.bytes, r.error.c_str(), ud);
    });
}

uint64_t capi_render_placeholder_cover(const char* mod,
                                       const ArkPlaceholderCoverSpec* spec,
                                       ArkImageResultFn cb,
                                       void* ud) {
    core::OwnerScope executor(core::native_resource_owner(mod ? mod : ""));
    auto* svc = core::ServiceInstanceSlot<PlatformBridgeService>::get();
    if (!svc || !spec || spec->struct_size < sizeof(ArkPlaceholderCoverSpec) || !spec->dst_path) {
        return 0;
    }
    PlaceholderCoverSpec s;
    s.dst_path = spec->dst_path;
    if (spec->title) s.title = spec->title;
    if (spec->subtitle) s.subtitle = spec->subtitle;
    if (spec->width > 0) s.width = spec->width;
    if (spec->height > 0) s.height = spec->height;
    if (spec->bg_top_color && spec->bg_top_color[0]) s.bg_top_color = spec->bg_top_color;
    if (spec->bg_bottom_color && spec->bg_bottom_color[0]) s.bg_bottom_color = spec->bg_bottom_color;
    if (spec->accent_color && spec->accent_color[0]) s.accent_color = spec->accent_color;
    if (spec->style && spec->style[0]) s.style = spec->style;
    return svc->render_placeholder_cover(mod ? mod : "", s, [cb, ud](uint64_t id, const ImageProcessResult& r) {
        if (cb) cb(id, r.ok ? 1 : 0, r.width, r.height, r.bytes, r.error.c_str(), ud);
    });
}

int32_t capi_ed25519_verify_hex(const char* sig_hex, const char* msg, size_t msg_len, const char* pubkey_hex) {
    if (!sig_hex || !pubkey_hex || (!msg && msg_len > 0)) return 0;
    return PlatformBridgeService::ed25519_verify_hex(
               sig_hex, std::string_view(msg ? msg : "", msg_len), pubkey_hex)
               ? 1
               : 0;
}

int32_t capi_get_host_app_info(ArkHostAppInfo* out_info) {
    auto* svc = core::ServiceInstanceSlot<PlatformBridgeService>::get();
    if (!svc || !out_info) return 0;
    return svc->get_host_app_info(*out_info) ? 1 : 0;
}

int32_t capi_copy_text_to_clipboard(const char* text, size_t len, char* out_err, size_t out_err_cap) {
    auto* svc = core::ServiceInstanceSlot<PlatformBridgeService>::get();
    if (!svc || (!text && len > 0)) {
        copy_cstr("Clipboard bridge unavailable", out_err, out_err_cap);
        return 0;
    }
    std::string err;
    const bool ok = svc->copy_text_to_clipboard(std::string(text ? text : "", len), &err);
    if (!ok) copy_cstr(err, out_err, out_err_cap);
    return ok ? 1 : 0;
}

int32_t capi_share_file(const char* file_path, const char* mime_type, const char* title,
                        char* out_err, size_t out_err_cap) {
    auto* svc = core::ServiceInstanceSlot<PlatformBridgeService>::get();
    if (!svc || !file_path || !file_path[0]) {
        copy_cstr("Invalid share file path", out_err, out_err_cap);
        return 0;
    }
    std::string err;
    const bool ok = svc->share_file(file_path, mime_type ? mime_type : "*/*", title ? title : "", &err);
    if (!ok) copy_cstr(err, out_err, out_err_cap);
    return ok ? 1 : 0;
}

int32_t capi_open_url(const char* url, char* out_err, size_t out_err_cap) {
    auto* svc = core::ServiceInstanceSlot<PlatformBridgeService>::get();
    if (!svc || !url || !url[0]) {
        copy_cstr("Invalid URL", out_err, out_err_cap);
        return 0;
    }
    std::string err;
    const bool ok = svc->open_url(url, &err);
    if (!ok) copy_cstr(err, out_err, out_err_cap);
    return ok ? 1 : 0;
}

int32_t capi_collect_platform_diagnostics(const char* session_dir, int64_t prev_pid,
                                          int64_t prev_start_ms, int64_t cur_start_ms,
                                          int32_t* out_prev_crash, char* out_err, size_t out_err_cap) {
    auto* svc = core::ServiceInstanceSlot<PlatformBridgeService>::get();
    if (!svc || !session_dir || !session_dir[0]) {
        copy_cstr("Invalid diagnostics session directory", out_err, out_err_cap);
        return 0;
    }
    bool prev_crash = false;
    std::string err;
    const bool ok = svc->collect_platform_diagnostics(session_dir, prev_pid, prev_start_ms,
                                                      cur_start_ms, prev_crash, &err);
    if (out_prev_crash) *out_prev_crash = prev_crash ? 1 : 0;
    if (!ok) copy_cstr(err, out_err, out_err_cap);
    return ok ? 1 : 0;
}

uint64_t capi_repackage_and_install_update(const char* owner_mod_id,
                                           const char* spec_json,
                                           ArkPackageUpdateProgressFn on_progress,
                                           ArkPackageUpdateResultFn on_complete,
                                           void* user_data) {
    core::OwnerScope executor(core::native_resource_owner(owner_mod_id ? owner_mod_id : ""));
    auto* svc = core::ServiceInstanceSlot<PlatformBridgeService>::get();
    if (!svc || !spec_json || !spec_json[0]) return 0;
    return svc->repackage_and_install_update(
        owner_mod_id ? owner_mod_id : "",
        spec_json,
        [on_progress, user_data](uint64_t id, uint32_t pct, const std::string& stage) {
            if (on_progress) on_progress(id, pct, stage.c_str(), user_data);
        },
        [on_complete, user_data](uint64_t id, bool ok, const std::string& path, const std::string& msg) {
            if (on_complete) on_complete(id, ok ? 1 : 0, path.c_str(), msg.c_str(), user_data);
        });
}

int32_t capi_get_safe_area_insets(ArkSafeAreaInsets* out_insets) {
    if (!out_insets) return 0;
    std::memset(out_insets, 0, sizeof(*out_insets));
    auto* svc = core::ServiceInstanceSlot<PlatformBridgeService>::get();
    if (!svc) return 0;
    const auto insets = svc->get_safe_area_insets();
    out_insets->top = insets.top;
    out_insets->bottom = insets.bottom;
    out_insets->left = insets.left;
    out_insets->right = insets.right;
    return 1;
}

struct RgbaColor {
    uint8_t r = 0, g = 0, b = 0, a = 255;
};

RgbaColor parse_hex_color(std::string_view hex, RgbaColor fallback) noexcept {
    if (!hex.empty() && hex.front() == '#') hex.remove_prefix(1);
    auto nib = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
        if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
        return -1;
    };
    auto byte_at = [&](size_t pos, uint8_t& out) -> bool {
        int hi = nib(hex[pos]);
        int lo = nib(hex[pos + 1]);
        if (hi < 0 || lo < 0) return false;
        out = static_cast<uint8_t>((hi << 4) | lo);
        return true;
    };
    RgbaColor c = fallback;
    if (hex.size() == 6 || hex.size() == 8) {
        if (!byte_at(0, c.r) || !byte_at(2, c.g) || !byte_at(4, c.b)) return fallback;
        c.a = 255;
        if (hex.size() == 8 && !byte_at(6, c.a)) return fallback;
        return c;
    }
    return fallback;
}

void push_be32(std::vector<uint8_t>& out, uint32_t v) {
    out.push_back(static_cast<uint8_t>((v >> 24) & 0xFFu));
    out.push_back(static_cast<uint8_t>((v >> 16) & 0xFFu));
    out.push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
    out.push_back(static_cast<uint8_t>(v & 0xFFu));
}

void write_png_chunk(std::vector<uint8_t>& out, const char type[4], const uint8_t* data, size_t len) {
    push_be32(out, static_cast<uint32_t>(len));
    const size_t type_pos = out.size();
    out.insert(out.end(), type, type + 4);
    if (data && len > 0) out.insert(out.end(), data, data + len);
    const uint32_t crc = core::crc32_compute(out.data() + type_pos, 4 + len);
    push_be32(out, crc);
}

bool write_uncompressed_rgba_png(const std::string& dst_path,
                                 int32_t width,
                                 int32_t height,
                                 const std::vector<uint8_t>& rgba,
                                 uint64_t* out_bytes,
                                 std::string* out_error) {
    if (width <= 0 || height <= 0 ||
        rgba.size() != static_cast<size_t>(width) * static_cast<size_t>(height) * 4u) {
        if (out_error) *out_error = "Invalid RGBA buffer dimensions";
        return false;
    }
    const size_t row_bytes = static_cast<size_t>(width) * 4u;
    std::vector<uint8_t> raw;
    raw.reserve(static_cast<size_t>(height) * (row_bytes + 1u));
    for (int32_t y = 0; y < height; ++y) {
        raw.push_back(0u); /* filter type 0 (None) */
        const size_t off = static_cast<size_t>(y) * row_bytes;
        raw.insert(raw.end(), rgba.begin() + static_cast<ptrdiff_t>(off),
                   rgba.begin() + static_cast<ptrdiff_t>(off + row_bytes));
    }

    /* Adler-32 over unfiltered scanlines */
    uint32_t s1 = 1u, s2 = 0u;
    for (uint8_t b : raw) {
        s1 = (s1 + b) % 65521u;
        s2 = (s2 + s1) % 65521u;
    }
    const uint32_t adler = (s2 << 16) | s1;

    /* Valid zlib stream using stored deflate blocks (0..65535B per block) */
    std::vector<uint8_t> zstream;
    zstream.reserve(raw.size() + (raw.size() / 65535u + 1u) * 5u + 6u);
    zstream.push_back(0x78u);
    zstream.push_back(0x01u);
    size_t pos = 0;
    while (pos < raw.size()) {
        const size_t chunk = std::min<size_t>(65535u, raw.size() - pos);
        const bool is_final = (pos + chunk == raw.size());
        zstream.push_back(is_final ? 0x01u : 0x00u);
        const uint16_t len16 = static_cast<uint16_t>(chunk);
        const uint16_t nlen16 = static_cast<uint16_t>(~len16);
        zstream.push_back(static_cast<uint8_t>(len16 & 0xFFu));
        zstream.push_back(static_cast<uint8_t>((len16 >> 8) & 0xFFu));
        zstream.push_back(static_cast<uint8_t>(nlen16 & 0xFFu));
        zstream.push_back(static_cast<uint8_t>((nlen16 >> 8) & 0xFFu));
        zstream.insert(zstream.end(), raw.begin() + static_cast<ptrdiff_t>(pos),
                       raw.begin() + static_cast<ptrdiff_t>(pos + chunk));
        pos += chunk;
    }
    push_be32(zstream, adler);

    static constexpr uint8_t kSig[8] = {0x89u, 'P', 'N', 'G', 0x0Du, 0x0Au, 0x1Au, 0x0Au};
    std::vector<uint8_t> png(kSig, kSig + 8);
    std::vector<uint8_t> ihdr;
    push_be32(ihdr, static_cast<uint32_t>(width));
    push_be32(ihdr, static_cast<uint32_t>(height));
    ihdr.push_back(8u); /* bit depth */
    ihdr.push_back(6u); /* RGBA */
    ihdr.push_back(0u); /* compression */
    ihdr.push_back(0u); /* filter */
    ihdr.push_back(0u); /* interlace */
    write_png_chunk(png, "IHDR", ihdr.data(), ihdr.size());
    write_png_chunk(png, "IDAT", zstream.data(), zstream.size());
    write_png_chunk(png, "IEND", nullptr, 0);

    std::error_code ec;
    const fs::path dst = core::path_from_utf8(dst_path);
    if (dst.has_parent_path()) fs::create_directories(dst.parent_path(), ec);
    const fs::path tmp = core::path_from_utf8(dst_path + ".tmp");
    {
        std::ofstream ofs(tmp, std::ios::binary | std::ios::trunc);
        if (!ofs || !ofs.write(reinterpret_cast<const char*>(png.data()),
                               static_cast<std::streamsize>(png.size()))) {
            fs::remove(tmp, ec);
            if (out_error) *out_error = "Failed to write output PNG file";
            return false;
        }
    }
    fs::rename(tmp, dst, ec);
    if (ec) {
        fs::copy_file(tmp, dst, fs::copy_options::overwrite_existing, ec);
        fs::remove(tmp, ec);
        if (ec) {
            if (out_error) *out_error = "Failed to finalize output PNG file";
            return false;
        }
    }
    if (out_bytes) *out_bytes = static_cast<uint64_t>(png.size());
    return true;
}

ImageProcessResult render_placeholder_cover_host(const PlaceholderCoverSpec& spec) {
    ImageProcessResult res;
    const int32_t w = std::clamp(spec.width > 0 ? spec.width : 272, 16, 4096);
    const int32_t h = std::clamp(spec.height > 0 ? spec.height : 360, 16, 4096);
    const RgbaColor top = parse_hex_color(spec.bg_top_color, {42, 36, 64, 255});
    const RgbaColor bot = parse_hex_color(spec.bg_bottom_color, {20, 17, 36, 255});
    const RgbaColor acc = parse_hex_color(spec.accent_color, {154, 124, 255, 255});

    std::vector<uint8_t> rgba(static_cast<size_t>(w) * static_cast<size_t>(h) * 4u, 255u);
    const int32_t inset = std::max<int32_t>(4, std::min(w, h) / 24);
    const int32_t stroke = std::max<int32_t>(2, std::min(w, h) / 90);
    for (int32_t y = 0; y < h; ++y) {
        const float t = (h > 1) ? (static_cast<float>(y) / static_cast<float>(h - 1)) : 0.0f;
        const uint8_t gr = static_cast<uint8_t>(top.r + (bot.r - top.r) * t);
        const uint8_t gg = static_cast<uint8_t>(top.g + (bot.g - top.g) * t);
        const uint8_t gb = static_cast<uint8_t>(top.b + (bot.b - top.b) * t);
        for (int32_t x = 0; x < w; ++x) {
            const bool in_border =
                (x >= inset && x < w - inset && y >= inset && y < h - inset) &&
                (x < inset + stroke || x >= w - inset - stroke ||
                 y < inset + stroke || y >= h - inset - stroke);
            const size_t idx = (static_cast<size_t>(y) * static_cast<size_t>(w) + static_cast<size_t>(x)) * 4u;
            rgba[idx + 0] = in_border ? acc.r : gr;
            rgba[idx + 1] = in_border ? acc.g : gg;
            rgba[idx + 2] = in_border ? acc.b : gb;
            rgba[idx + 3] = 255u;
        }
    }

    uint64_t bytes = 0;
    std::string err;
    if (!write_uncompressed_rgba_png(spec.dst_path, w, h, rgba, &bytes, &err)) {
        res.error = std::move(err);
        return res;
    }
    res.ok = true;
    res.width = w;
    res.height = h;
    res.bytes = bytes;
    return res;
}

PlatformBridgeService::UpdateResult build_portable_update(
    const std::string& spec_json, const PlatformBridgeService::UpdateProgress& progress) {
    auto parsed = core::json::parse(spec_json);
    if (!parsed || !parsed->is_obj()) {
        return {false, {}, "Invalid repackage spec JSON"};
    }
    const auto* mode_v = parsed->find("mode");
    const std::string mode = mode_v ? mode_v->as_str() : "";
    if (mode == "ios_ipa") {
        data::IosIpaRepackageRequest req;
        if (const auto* v = parsed->find("source_path")) req.bundle_dir = v->as_str();
        if (const auto* v = parsed->find("app_dir_name")) req.app_dir_name = v->as_str();
        if (const auto* v = parsed->find("executable_name")) req.executable_name = v->as_str();
        if (const auto* v = parsed->find("output_path")) req.output_ipa_path = v->as_str();
        if (const auto* rep = parsed->find("replacements"); rep && rep->is_arr()) {
            for (const auto& item : *rep->as_arr()) {
                if (!item.is_obj()) continue;
                const auto* ap = item.find("arc_path");
                const auto* sp = item.find("src_path");
                if (ap && sp && !ap->as_str().empty() && !sp->as_str().empty()) {
                    req.replacements[ap->as_str()] = sp->as_str();
                }
            }
        }
        const auto result = data::repackage_ios_app_bundle_to_ipa(req, progress);
        return {result.ok, result.output_path, result.ok ? "Unsigned IPA generated" : result.error};
    }
    return {false, {}, "Native package updater bridge unavailable on this host"};
}

} // namespace

PlatformBridgeService::PlatformBridgeService(std::string store_root,
                                             std::string staging_root,
                                             core::ILogger* logger,
                                             MainThreadDispatcher* main_thread,
                                             std::string data_root,
                                             UpdateBuilder build_update,
                                             std::function<void(bool)> readiness_sink)
    : store_root_(std::move(store_root)),
      staging_root_(std::move(staging_root)),
      data_root_(std::move(data_root)),
      logger_(logger),
      dispatcher_owner_("ark:platform_bridge#" + std::to_string(next_platform_bridge_seq())),
      alive_(std::make_shared<std::atomic<bool>>(true)),
      build_update_(build_update ? std::move(build_update) : build_portable_update),
      readiness_sink_(std::move(readiness_sink)) {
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
        &capi_show_form,
        &capi_show_toast,
        &capi_process_image,
        &capi_render_placeholder_cover,
        &capi_ed25519_verify_hex,
        &capi_get_host_app_info,
        &capi_copy_text_to_clipboard,
        &capi_share_file,
        &capi_open_url,
        &capi_collect_platform_diagnostics,
        &capi_repackage_and_install_update,
        &capi_get_safe_area_insets,
        &capi_export_file_to_directory);
    (void)sweep_uncommitted_staging();
}

PlatformBridgeService::~PlatformBridgeService() {
    shutdown();
}

void PlatformBridgeService::shutdown() {
    if (!alive_->exchange(false, std::memory_order_acq_rel)) return;
    if (mod_bus_) {
        idl::unexport_api(*mod_bus_, c_api_);
        mod_bus_ = nullptr;
    }
    active_guard_.reset();
    JniDispatch retired;
    decltype(pending_) retired_requests;
    decltype(work_) queued;
    decltype(store_watches_) watches;
    {
        std::lock_guard lock(mutex_);
        retired = std::exchange(jni_, JniDispatch{});
        queued.swap(work_);
        retired_requests.swap(pending_);
        window_focus_ = -1;
        watches.swap(store_watches_);
        store_watch_count_.store(0, std::memory_order_release);
    }
    // Do not wait for a platform callback while holding the service mutex.
    callback_guard_.reset();
    if (retired.available() && readiness_sink_) readiness_sink_(false);
    // Release captured script references on the main thread, outside mutex_.
    for (auto& [_, pending] : retired_requests) {
        pending.request.retire();
    }
    retired_requests.clear();
    watches.clear();
    queued.clear();
    wake_worker_.notify_one();
    if (worker_.joinable()) worker_.join();
    if (auto* d = active_dispatcher()) {
        d->cancel_for_owner(dispatcher_owner_);
    }
}

void PlatformBridgeService::bind_main_thread(MainThreadDispatcher* main_thread) {
    if (auto* prev = active_dispatcher(); prev && prev != main_thread) {
        decltype(pending_) retired;
        {
            std::lock_guard lock(mutex_);
            retired.swap(pending_);
        }
        for (auto& [_, pending] : retired) {
            pending.request.retire();
        }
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
    const bool available = dispatch.available();
    JniDispatch retired;
    bool bt = false, bb = false, bk = false;
    bool has_key_handler = false;
    std::function<void(bool, bool, bool)> block_fn;
    std::function<void(bool)> fwd_fn;
    {
        std::lock_guard lock(mutex_);
        if (!alive_->load(std::memory_order_acquire)) return;
        callback_guard_.bind(this);
        retired = std::exchange(jni_, std::move(dispatch));
        bt = window_block_touch_;
        bb = window_block_back_;
        bk = window_block_keyboard_;
        has_key_handler = static_cast<bool>(key_event_handler_);
        block_fn = jni_.set_window_input_block;
        fwd_fn = jni_.set_key_forwarding_enabled;
    }
    if (retired.available() != available && readiness_sink_) readiness_sink_(available);
    if (block_fn && (bt || bb || bk)) block_fn(bt, bb, bk);
    if (fwd_fn && has_key_handler) fwd_fn(true);
}

bool PlatformBridgeService::export_to_mod_bus(core::ModBus& bus) {
    if (!alive_->load(std::memory_order_acquire)) return false;
    if (mod_bus_ && mod_bus_ != &bus) return false;
    active_guard_.bind(this);
    if (!idl::export_api(bus, c_api_)) {
        if (!mod_bus_) active_guard_.reset();
        return false;
    }
    mod_bus_ = &bus;
    return true;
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
    std::ifstream ifs(core::path_from_utf8(path), std::ios::binary);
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

ZipExtractResult PlatformBridgeService::extract_zip_secure(const std::string& zip_path,
                                                           const std::string& dest_dir,
                                                           uint32_t max_entries) {
    ZipExtractOptions opts;
    if (max_entries > 0) {
        opts.max_entries = std::clamp<uint32_t>(max_entries, 1u, 32768u);
    }
    const auto r = SecureZipExtractor::extract(zip_path, dest_dir, opts);
    return ZipExtractResult{r.ok, r.file_count, r.total_bytes, r.error};
}

bool PlatformBridgeService::copy_import_file(const std::string& src_path,
                                             const std::string& dst_path,
                                             std::string* out_error, const AsyncRequest& request) const {
    constexpr uint64_t kMaxImportCopyBytes = 256ull * 1024ull * 1024ull;
    auto fail = [&](std::string_view msg) {
        if (out_error) *out_error = msg;
        return false;
    };
    if (src_path.empty() || dst_path.empty() ||
        src_path.find('\0') != std::string::npos || dst_path.find('\0') != std::string::npos) {
        return fail("Invalid source or destination path");
    }
    const fs::path src_fs = core::path_from_utf8(src_path);
    const fs::path dst_fs = core::path_from_utf8(dst_path);
    const std::string src_name = core::path_to_generic_utf8(src_fs.filename());
    const std::string dst_name = core::path_to_generic_utf8(dst_fs.filename());
    if (src_name.empty() || dst_name.empty() ||
        is_blocked_executable_filename(src_name) || is_blocked_executable_filename(dst_name)) {
        return fail("Blocked executable filename in import copy");
    }

    std::error_code ec;
    const auto src_st = fs::symlink_status(src_fs, ec);
    if (ec || fs::is_symlink(src_st) || !fs::is_regular_file(src_st)) {
        return fail("Source file unavailable or symlink");
    }
    const uint64_t src_size = fs::file_size(src_fs, ec);
    if (ec || src_size > kMaxImportCopyBytes) {
        return fail("Source file exceeds 256 MiB import copy limit");
    }

    const auto dst_st = fs::symlink_status(dst_fs, ec);
    if (!ec && fs::exists(dst_st)) {
        if (fs::is_symlink(dst_st) || fs::is_directory(dst_st)) {
            return fail("Destination path must not be a symlink or directory");
        }
        std::error_code eq_ec;
        if (fs::equivalent(src_fs, dst_fs, eq_ec) && !eq_ec) {
            return true;
        }
    }

    std::ifstream ifs(src_fs, std::ios::binary);
    if (!ifs.is_open()) {
        return fail("Failed to open source file");
    }
    uint8_t head[4]{};
    ifs.read(reinterpret_cast<char*>(head), 4);
    const auto head_got = static_cast<size_t>(ifs.gcount());
    if (has_blocked_binary_magic(head, head_got)) {
        return fail("Blocked executable binary magic");
    }
    ifs.clear();
    ifs.seekg(0, std::ios::beg);

    ec.clear();
    if (dst_fs.has_parent_path()) {
        fs::create_directories(dst_fs.parent_path(), ec);
        if (ec) return fail("Failed to create destination parent directories");
    }

    const fs::path tmp_fs = core::path_from_utf8(
        dst_path + ".ark_copy_" + std::to_string(next_platform_bridge_seq()) + ".tmp");
    {
        std::ofstream ofs(tmp_fs, std::ios::binary | std::ios::trunc);
        if (!ofs.is_open()) {
            return fail("Failed to create temporary destination file");
        }
        std::vector<char> buf(65536);
        while (ifs) {
            if (request && !request.live()) break;
            ifs.read(buf.data(), static_cast<std::streamsize>(buf.size()));
            const auto got = ifs.gcount();
            if (got > 0) {
                ofs.write(buf.data(), got);
                if (!ofs) {
                    ofs.close();
                    fs::remove(tmp_fs, ec);
                    return fail("Write error during import file copy");
                }
            }
        }
        if (ifs.bad()) {
            ofs.close();
            fs::remove(tmp_fs, ec);
            return fail("Read error during import file copy");
        }
        ofs.flush();
        if (!ofs) {
            ofs.close();
            fs::remove(tmp_fs, ec);
            return fail("Flush error during import file copy");
        }
    }

    if (request && !request.commit()) {
        fs::remove(tmp_fs, ec);
        return fail("Import copy cancelled");
    }
    ec.clear();
    fs::rename(tmp_fs, dst_fs, ec);
    if (ec) {
        std::error_code cp_ec;
        fs::copy_file(tmp_fs, dst_fs, fs::copy_options::overwrite_existing, cp_ec);
        std::error_code rm_ec;
        fs::remove(tmp_fs, rm_ec);
        if (cp_ec) {
            return fail("Failed to finalize copied file: " + cp_ec.message());
        }
    }
    return true;
}

static bool can_access_store(std::string_view ns) noexcept {
    const auto& token = core::current_owner();
    return !token || (token->permits(ARK_CAP_FILE_IMPORT) && (token->mod_id == ns || core::is_manager()));
}

// A store item has one writer from admission through publication. Readers keep
// seeing the previous current.rev while the next revision is prepared.
struct PlatformBridgeService::StoreWrite {
    PlatformBridgeService* service = nullptr;
    std::string key;
    ~StoreWrite() {
        if (!service) return;
        std::lock_guard lock(service->writers_mutex_);
        service->store_writers_.erase(key);
    }
};

std::shared_ptr<PlatformBridgeService::StoreWrite> PlatformBridgeService::begin_store_write(
    std::string_view ns, std::string_view item_id, std::string* out_error) {
    if (!can_access_store(ns) || !is_valid_store_token(ns) || !is_valid_store_token(item_id) || store_root_.empty()) {
        if (out_error) *out_error = "Invalid asset store namespace, item_id, or root";
        return {};
    }
    // Store tokens are ASCII. Fold case to serialize aliases on case-insensitive filesystems.
    std::string key = std::string(ns) + "/" + std::string(item_id);
    for (char& c : key) if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
    auto writer = std::make_shared<StoreWrite>();
    writer->key = std::move(key);
    std::lock_guard lock(writers_mutex_);
    if (!store_writers_.insert(writer->key).second) {
        if (out_error) *out_error = "Asset store item busy";
        return {};
    }
    writer->service = this;
    return writer;
}

namespace {
struct AssetInput {
    std::string rel;
    fs::path src;
    std::string digest{};
};

struct UnpublishedDirectory {
    fs::path path;
    ~UnpublishedDirectory() {
        if (path.empty()) return;
        std::error_code ec;
        fs::remove_all(path, ec);
    }
};

// Full imports and single-file patches share one writer. Digest the exact
// bytes copied to a private directory so the revision identifies its content.
std::optional<AssetStoreRecord> publish_assets(
    const std::string& store_root, std::string_view ns, std::string_view item_id,
    std::vector<AssetInput> files, std::string* out_error, const AsyncRequest& request = {}) {
    using Bridge = PlatformBridgeService;
    auto fail = [&](std::string_view message) -> std::optional<AssetStoreRecord> {
        if (out_error) *out_error = message;
        return std::nullopt;
    };
    std::sort(files.begin(), files.end(), [](const auto& a, const auto& b) { return a.rel < b.rel; });
    std::error_code ec;
    const auto root = fs::weakly_canonical(core::path_from_utf8(store_root), ec);
    if (ec || root.empty()) return fail("Invalid asset store root");
    const auto item = root / core::path_from_utf8(ns) / core::path_from_utf8(item_id);
    if (!path_is_inside_root(item, root)) return fail("Store path escapes store_root");
    fs::create_directories(item, ec);
    if (ec) return fail("Cannot create store item directory");

    const auto tmp = item / (".incoming_" + std::to_string(next_platform_bridge_seq()));
    if (!fs::create_directory(tmp, ec)) return fail("Cannot create private asset directory");
    UnpublishedDirectory cleanup{tmp};
    std::ostringstream manifest;
    std::vector<uint8_t> buffer(65536);
    uint64_t total = 0;
    for (auto& file : files) {
        if (request && !request.live()) return fail("Asset import cancelled");
        const auto dst = tmp / core::path_from_utf8(file.rel);
        fs::create_directories(dst.parent_path(), ec);
        if (ec || fs::exists(dst, ec) || ec) return fail("Conflicting asset path: " + file.rel);
        const auto st = fs::symlink_status(file.src, ec);
        if (ec || !fs::is_regular_file(st)) return fail("Invalid source file: " + file.rel);
        std::ifstream in(file.src, std::ios::binary);
        std::ofstream out(dst, std::ios::binary);
        if (!in || !out) return fail("Cannot open asset file: " + file.rel);
        Sha256Ctx digest;
        uint64_t size = 0;
        while (in) {
            if (request && !request.live()) return fail("Asset import cancelled");
            in.read(reinterpret_cast<char*>(buffer.data()), static_cast<std::streamsize>(buffer.size()));
            const auto count = static_cast<size_t>(in.gcount());
            if (size == 0 && Bridge::has_blocked_binary_magic(buffer.data(), count))
                return fail("Blocked executable binary payload: " + file.rel);
            if (count == 0) break;
            out.write(reinterpret_cast<const char*>(buffer.data()), in.gcount());
            if (!out) return fail("Cannot write asset file: " + file.rel);
            digest.update(buffer.data(), count);
            size += count;
        }
        out.close();
        if (in.bad() || !out) return fail("Incomplete asset copy: " + file.rel);
        total += size;
        file.digest = digest.final_hex();
        manifest << file.digest << "  " << size << "  " << file.rel << '\n';
    }
    const auto contents = manifest.str();
    const auto sha = Bridge::sha256_bytes(contents.data(), contents.size());
    const auto rev = sha.substr(0, 16);
    const auto live = item / ("rev_" + rev);
    const auto marker = ".ark_manifest.sha256";
    const bool reuse = fs::exists(live, ec);
    if (ec) return fail("Cannot inspect asset revision");
    if (reuse) {
        if (!path_is_inside_root(live, root) || Bridge::sha256_file(core::path_to_utf8(live / marker)) != sha)
            return fail("Conflicting asset revision");
        for (const auto& file : files) {
            if (request && !request.live()) return fail("Asset import cancelled");
            const auto rel = core::path_from_utf8(file.rel);
            if (!path_is_inside_root(live / rel, live) ||
                Bridge::sha256_file(core::path_to_utf8(live / rel)) != file.digest)
                return fail("Existing revision differs: " + file.rel);
        }
    } else {
        std::ofstream out(tmp / marker, std::ios::binary);
        out << contents;
        out.close();
        if (!out) return fail("Cannot write asset manifest");
    }

    std::ostringstream pointer;
    pointer << rev << '\n' << sha << '\n' << files.size() << '\n' << total << '\n';
    AssetStoreRecord record{std::string(ns), std::string(item_id), rev, sha, core::path_to_utf8(live),
                            static_cast<uint32_t>(files.size()), total};
    // Once the final rename sequence begins the host owns its outcome.
    if (request && !request.commit()) return fail("Asset import cancelled");
    if (!reuse) {
        fs::rename(tmp, live, ec);
        if (ec) return fail("Cannot publish asset revision");
        cleanup.path.clear();
    }
    if (!data::atomic_write_file(item / "current.rev", pointer.str(), out_error)) return std::nullopt;
    return record;
}

std::optional<AssetStoreRecord> import_assets(
    const std::string& store_root, std::string_view ns, std::string_view item_id,
    const std::string& staged_dir, std::string* out_error, const AsyncRequest& request = {}) {
    auto fail = [&](std::string_view message) -> std::optional<AssetStoreRecord> {
        if (out_error) *out_error = message;
        return std::nullopt;
    };
    std::error_code ec;
    const fs::path source = fs::canonical(core::path_from_utf8(staged_dir), ec);
    if (ec || !fs::is_directory(source, ec)) return fail("Invalid staged directory");
    std::vector<AssetInput> files;
    for (fs::recursive_directory_iterator it(source, ec), end; !ec && it != end; it.increment(ec)) {
        if (request && !request.live()) return fail("Asset import cancelled");
        if (it.depth() > 10) return fail("Staged directory exceeds max depth");
        const auto st = it->symlink_status(ec);
        if (ec || fs::is_symlink(st)) return fail("Symlinks are forbidden in staged assets");
        if (!fs::is_regular_file(st)) continue;
        if (files.size() >= 4096) return fail("Staged asset exceeds 4096 file limit");
        const auto rel = core::path_to_generic_utf8(it->path().lexically_relative(source));
        if (rel == ".ark_manifest.sha256" || !PlatformBridgeService::is_safe_relative_entry_path(rel) ||
            PlatformBridgeService::is_blocked_executable_filename(rel))
            return fail("Blocked or unsafe file in staged assets: " + rel);
        files.push_back({rel, it->path()});
    }
    if (ec || files.empty()) return fail("Cannot read regular files from staged directory");
    return publish_assets(store_root, ns, item_id, std::move(files), out_error, request);
}
} // namespace

std::optional<AssetStoreRecord> PlatformBridgeService::store_commit(
    std::string_view ns, std::string_view item_id, const std::string& staged_dir, std::string* out_error) {
    auto writer = begin_store_write(ns, item_id, out_error);
    if (!writer) return std::nullopt;
    return import_assets(store_root_, ns, item_id, staged_dir, out_error);
}

uint64_t PlatformBridgeService::submit_import(const std::string& owner, ImportCallback callback,
                                               ImportWork work, std::string* out_error) {
    collect_released_requests();
    if (!callback || owner.empty()) {
        if (out_error) *out_error = "Invalid asset import request";
        return 0;
    }
    AsyncRequest request;
    {
        std::lock_guard lock(mutex_);
        request = begin_request_locked(owner, callback, ARK_CAP_FILE_IMPORT, false);
    }
    if (!request) {
        if (out_error) *out_error = "Asset import denied or queue full";
        return 0;
    }
    if (!enqueue_worker([request, work = std::move(work)]() mutable {
        if (!request.live()) return;
        try {
            std::string error;
            std::any result;
            {
                core::OwnerScope scope(request.owner());
                if (!scope.entered()) return;
                result = work(request, error);
            }
            work = {}; // Drop any per-item writer before the consumer can reenter.
            if (result.has_value()) request.complete(RequestPhase::Succeeded, {}, std::move(result));
            else request.complete(RequestPhase::Failed, std::move(error));
        } catch (...) {
            work = {};
            request.complete(request.phase() == RequestPhase::Committed
                                 ? RequestPhase::Unconfirmed : RequestPhase::Failed,
                             "Asset import interrupted");
        }
    })) {
        discard_request(request.id());
        if (out_error) *out_error = "Asset import queue full";
        return 0;
    }
    return request.id();
}

uint64_t PlatformBridgeService::store_commit_async(
    std::string owner, std::string ns, std::string item_id, std::string staged_dir, std::string mod_files_root,
    ImportCallback callback, std::string* out_error) {
    if (staged_dir.empty() || staged_dir.find('\0') != std::string::npos || (!core::is_manager() && owner != ns)) {
        if (out_error) *out_error = "Invalid asset import request";
        return 0;
    }
    auto writer = begin_store_write(ns, item_id, out_error);
    if (!writer) return 0;
    return submit_import(owner, std::move(callback),
        [this, owner, writer = std::move(writer), ns = std::move(ns), item = std::move(item_id),
         dir = std::move(staged_dir), root = std::move(mod_files_root)]
        (const AsyncRequest& request, std::string& error) -> std::any {
            if (!is_confined_import_path(owner, dir, root, true, false)) {
                error = "Staged directory outside import scope";
                return {};
            }
            auto record = import_assets(store_root_, ns, item, dir, &error, request);
            if (record) return std::move(*record);
            return {};
        }, out_error);
}

uint64_t PlatformBridgeService::stage_import_async(
    std::string owner, std::string src, std::string dst, std::optional<uint32_t> zip_limit,
    std::string mod_files_root, ImportCallback callback, std::string* out_error) {
    return submit_import(owner, std::move(callback),
        [this, owner, src = std::move(src), dst = std::move(dst), zip_limit, root = std::move(mod_files_root)]
        (const AsyncRequest& request, std::string& error) -> std::any {
            if (!is_confined_import_path(owner, src, root, true, false) ||
                !is_confined_import_path(owner, dst, root, false, true)) {
                error = "Paths outside import scope";
                return {};
            }
            if (zip_limit) {
                // Extraction can create several entries and has no rollback.
                if (!request.commit()) return {};
                auto result = extract_zip_secure(src, dst, *zip_limit);
                if (result.ok) return result.file_count;
                error = std::move(result.error);
            } else if (copy_import_file(src, dst, &error, request)) {
                return uint32_t{1};
            }
            return {};
        }, out_error);
}

std::optional<AssetStoreRecord> PlatformBridgeService::store_patch_file(std::string_view ns,
                                                                        std::string_view item_id,
                                                                        std::string_view rel_path,
                                                                        const std::string& src_path,
                                                                        std::string* out_error) {
    constexpr uint64_t kMaxPatchFileBytes = 256ull * 1024ull * 1024ull;
    auto fail = [&](std::string_view msg) -> std::optional<AssetStoreRecord> {
        if (out_error) *out_error = msg;
        return std::nullopt;
    };
    auto writer = begin_store_write(ns, item_id, out_error);
    if (!writer) return std::nullopt;
    if (rel_path.empty() || rel_path == ".ark_manifest.sha256" ||
        !is_safe_relative_entry_path(rel_path) || is_blocked_executable_filename(rel_path)) {
        return fail("Blocked or unsafe relative target path");
    }
    const auto cur = store_get(ns, item_id);
    if (!cur) {
        return fail("Asset store item not found");
    }

    std::error_code ec;
    const fs::path store_root_fs = core::path_from_utf8(store_root_);
    const fs::path canon_store = fs::canonical(store_root_fs, ec);
    if (ec) return fail("Cannot canonicalize store root");
    const fs::path cur_root_fs = fs::canonical(core::path_from_utf8(cur->root_dir), ec);
    if (ec || !fs::is_directory(cur_root_fs, ec) || !path_is_inside_root(cur_root_fs, canon_store)) {
        return fail("Current asset revision root is invalid");
    }

    const std::string target_rel = core::path_to_generic_utf8(core::path_from_utf8(rel_path).lexically_normal());
    if (target_rel.empty() || target_rel == ".ark_manifest.sha256" ||
        !is_safe_relative_entry_path(target_rel) || is_blocked_executable_filename(target_rel)) {
        return fail("Normalized target path is unsafe");
    }

    std::vector<AssetInput> files;

    // 1. Validate optional replacement/new source file first.
    std::optional<AssetInput> replacement;
    if (!src_path.empty()) {
        if (src_path.find('\0') != std::string::npos) return fail("Invalid source path");
        const fs::path src_fs = core::path_from_utf8(src_path);
        const std::string src_name = core::path_to_generic_utf8(src_fs.filename());
        if (src_name.empty() || is_blocked_executable_filename(src_name)) {
            return fail("Blocked executable source filename");
        }
        const auto st = fs::symlink_status(src_fs, ec);
        if (ec || fs::is_symlink(st) || !fs::is_regular_file(st)) {
            return fail("Replacement source file unavailable or symlink");
        }
        const uint64_t fsz = fs::file_size(src_fs, ec);
        if (ec || fsz > kMaxPatchFileBytes) {
            return fail("Replacement file exceeds 256 MiB limit");
        }
        replacement = AssetInput{target_rel, src_fs};
    }

    // 2. Collect existing revision files except target_rel and manifest.
    for (auto it = fs::recursive_directory_iterator(cur_root_fs, fs::directory_options::none, ec);
         !ec && it != fs::recursive_directory_iterator(); ++it) {
        if (it.depth() > 10) return fail("Asset revision exceeds max depth");
        const auto st = it->symlink_status(ec);
        if (ec || fs::is_symlink(st)) return fail("Symlinks are forbidden in asset store");
        if (!fs::is_regular_file(st)) continue;
        const std::string rel = core::path_to_generic_utf8(fs::relative(it->path(), cur_root_fs, ec));
        if (ec) return fail("Failed computing relative path");
        if (rel == ".ark_manifest.sha256" || rel == target_rel) continue;
        if (!is_safe_relative_entry_path(rel) || is_blocked_executable_filename(rel)) {
            return fail("Unsafe file in existing asset revision: " + rel);
        }
        if (files.size() >= 4096) return fail("Asset exceeds 4096 file limit");
        files.push_back({rel, it->path()});
    }
    if (ec) return fail("Failed scanning current asset revision");

    if (replacement) {
        if (files.size() >= 4096) return fail("Asset exceeds 4096 file limit");
        files.push_back(std::move(*replacement));
    }
    if (files.empty()) {
        return fail("Cannot remove the last file from an asset store item");
    }

    return publish_assets(store_root_, ns, item_id, std::move(files), out_error);
}

std::optional<AssetStoreRecord> PlatformBridgeService::store_get(std::string_view ns,
                                                                 std::string_view item_id) const {
    if (!can_access_store(ns) || !is_valid_store_token(ns) || !is_valid_store_token(item_id) || store_root_.empty()) {
        return std::nullopt;
    }
    const fs::path item_root = core::path_from_utf8(store_root_) / core::path_from_utf8(ns) / core::path_from_utf8(item_id);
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
    rec.root_dir = core::path_to_utf8(rev_dir);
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
    const fs::path root = core::path_from_utf8(record->root_dir);
    std::error_code ec;
    const auto canonical_root = fs::canonical(root, ec);
    const auto canonical_store = fs::canonical(core::path_from_utf8(store_root_), ec);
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
        const fs::path path = root / core::path_from_utf8(rel);
        if (!path_is_inside_root(path, canonical_root)) return fail("Asset escapes revision root");
        const auto size = fs::file_size(path, ec);
        if (ec || std::to_string(size) != std::string_view(line).substr(kSizeStart, separator - kSizeStart) ||
            size > UINT64_MAX - total) return fail("Asset size mismatch: " + std::string(rel));
        const auto sha = sha256_file(core::path_to_utf8(path));
        if (!sha || *sha != std::string_view(line).substr(0, 64)) return fail("Asset checksum failed: " + std::string(rel));
        ++count;
        total += size;
    }
    if (count != record->file_count || total != record->total_bytes) return fail("Asset manifest totals mismatch");
    return true;
}

std::vector<AssetStoreRecord> PlatformBridgeService::store_list(std::string_view ns) const {
    std::vector<AssetStoreRecord> out;
    if (!can_access_store(ns) || !is_valid_store_token(ns) || store_root_.empty()) return out;
    std::error_code ec;
    const fs::path ns_dir = core::path_from_utf8(store_root_) / core::path_from_utf8(ns);
    if (!fs::is_directory(ns_dir, ec)) return out;
    for (const auto& ent : fs::directory_iterator(ns_dir, ec)) {
        if (ec || !ent.is_directory()) continue;
        const std::string item_id = core::path_to_utf8(ent.path().filename());
        if (auto rec = store_get(ns, item_id)) {
            out.push_back(std::move(*rec));
        }
    }
    std::sort(out.begin(), out.end(),
              [](const AssetStoreRecord& a, const AssetStoreRecord& b) { return a.item_id < b.item_id; });
    return out;
}

bool PlatformBridgeService::is_store_path_pinned(const std::string& path) const {
    PathPinGuardFn guard;
    {
        std::lock_guard lock(pin_guard_mutex_);
        guard = path_pin_guard_;
    }
    return guard ? guard(path) : false;
}

void PlatformBridgeService::set_path_pin_guard(PathPinGuardFn guard) {
    std::lock_guard lock(pin_guard_mutex_);
    path_pin_guard_ = std::move(guard);
}

uint32_t PlatformBridgeService::sweep_uncommitted_staging() {
    uint32_t swept = 0;
    std::error_code ec;
    auto is_uncommitted_name = [](std::string_view name) noexcept {
        return name.rfind(".incoming_", 0) == 0 ||
               name.rfind(".staging_", 0) == 0 ||
               name.rfind(".tmp_", 0) == 0 ||
               (name.size() > 8 && name.ends_with(".rev.tmp"));
    };

    auto sweep_root = [&](const std::string& raw_root, int max_depth) {
        if (raw_root.empty()) return;
        const fs::path root_fs = core::path_from_utf8(raw_root);
        if (!fs::is_directory(root_fs, ec)) return;
        const fs::path canon_root = fs::weakly_canonical(root_fs, ec);
        if (ec) return;

        std::vector<std::pair<fs::path, int>> stack;
        stack.emplace_back(root_fs, 0);
        while (!stack.empty()) {
            auto [dir, depth] = std::move(stack.back());
            stack.pop_back();
            for (const auto& ent : fs::directory_iterator(dir, ec)) {
                if (ec) {
                    ec.clear();
                    break;
                }
                const fs::path p = ent.path();
                const std::string name = core::path_to_utf8(p.filename());
                if (is_uncommitted_name(name)) {
                    if (path_is_inside_root(p, canon_root)) {
                        fs::remove_all(p, ec);
                        if (!ec) ++swept;
                        ec.clear();
                    }
                    continue;
                }
                if (depth < max_depth && ent.is_directory(ec)) {
                    if (name.rfind("rev_", 0) == 0) continue; // Never descend into committed revision snapshots
                    stack.emplace_back(p, depth + 1);
                }
                ec.clear();
            }
        }
    };

    sweep_root(store_root_, 3);
    if (!staging_root_.empty() && staging_root_ != store_root_) {
        sweep_root(staging_root_, 1);
    }
    return swept;
}

uint32_t PlatformBridgeService::reclaim_deferred_deletes() {
    std::vector<std::string> candidates;
    {
        std::lock_guard lock(pin_guard_mutex_);
        candidates.assign(deferred_reclaim_dirs_.begin(), deferred_reclaim_dirs_.end());
    }
    if (candidates.empty() || store_root_.empty()) return 0;

    std::error_code ec;
    const fs::path store_root_fs = core::path_from_utf8(store_root_);
    const fs::path canon_store = fs::weakly_canonical(store_root_fs, ec);
    if (ec) return 0;

    uint32_t reclaimed = 0;
    std::vector<std::string> done;
    for (const auto& raw : candidates) {
        if (is_store_path_pinned(raw)) continue;
        const fs::path p = core::path_from_utf8(raw);
        if (!fs::exists(p, ec)) {
            done.push_back(raw);
            continue;
        }
        if (!path_is_inside_root(p, canon_store)) {
            done.push_back(raw);
            continue;
        }
        fs::remove_all(p, ec);
        if (!ec) {
            ++reclaimed;
            done.push_back(raw);
            // Clean up empty parent item directory if current.rev was already deleted.
            const fs::path parent = p.parent_path();
            if (parent != store_root_fs && path_is_inside_root(parent, canon_store) &&
                !fs::exists(parent / "current.rev", ec) && fs::is_directory(parent, ec) &&
                fs::is_empty(parent, ec)) {
                fs::remove(parent, ec);
            }
        }
        ec.clear();
    }
    if (!done.empty()) {
        std::lock_guard lock(pin_guard_mutex_);
        for (const auto& d : done) deferred_reclaim_dirs_.erase(d);
    }
    return reclaimed;
}

uint32_t PlatformBridgeService::pending_deferred_delete_count() const {
    std::lock_guard lock(pin_guard_mutex_);
    return static_cast<uint32_t>(deferred_reclaim_dirs_.size());
}

bool PlatformBridgeService::store_delete(std::string_view ns, std::string_view item_id, std::string* out_error) {
    auto writer = begin_store_write(ns, item_id, out_error);
    if (!writer) return false;
    std::error_code ec;
    const fs::path store_root_fs = core::path_from_utf8(store_root_);
    const fs::path canon_store = fs::weakly_canonical(store_root_fs, ec);
    const fs::path item_root = store_root_fs / core::path_from_utf8(ns) / core::path_from_utf8(item_id);
    if (!path_is_inside_root(item_root, canon_store)) {
        if (out_error) *out_error = "Store path escapes store_root";
        return false;
    }
    if (!fs::exists(item_root, ec)) return true;

    bool any_pinned = false;
    if (fs::is_directory(item_root, ec)) {
        for (const auto& ent : fs::directory_iterator(item_root, ec)) {
            if (ec) break;
            if (!ent.is_directory()) continue;
            const std::string pstr = core::path_to_utf8(ent.path());
            if (is_store_path_pinned(pstr)) {
                any_pinned = true;
                std::lock_guard lock(pin_guard_mutex_);
                deferred_reclaim_dirs_.insert(pstr);
            }
        }
    }
    if (!any_pinned && is_store_path_pinned(core::path_to_utf8(item_root))) {
        any_pinned = true;
        std::lock_guard lock(pin_guard_mutex_);
        deferred_reclaim_dirs_.insert(core::path_to_utf8(item_root));
    }

    if (any_pinned) {
        // Immediately unpublish current.rev & delete unpinned revisions, while keeping pinned revision dirs alive.
        fs::remove(item_root / "current.rev", ec);
        ec.clear();
        for (const auto& ent : fs::directory_iterator(item_root, ec)) {
            if (ec) break;
            const std::string pstr = core::path_to_utf8(ent.path());
            if (is_store_path_pinned(pstr)) continue;
            fs::remove_all(ent.path(), ec);
            ec.clear();
        }
        return true;
    }

    fs::remove_all(item_root, ec);
    if (ec) {
        if (out_error) *out_error = ec.message();
        return false;
    }
    return true;
}

uint32_t PlatformBridgeService::store_gc(std::string_view ns, std::string_view item_id) {
    auto writer = begin_store_write(ns, item_id, nullptr);
    if (!writer) return 0;
    const auto cur = store_get(ns, item_id);
    if (!cur) return 0;
    const std::string keep_name = "rev_" + cur->revision;
    const fs::path item_root = core::path_from_utf8(store_root_) / core::path_from_utf8(ns) / core::path_from_utf8(item_id);
    std::error_code ec;
    uint32_t removed = 0;
    for (const auto& ent : fs::directory_iterator(item_root, ec)) {
        if (ec || !ent.is_directory()) continue;
        const std::string name = core::path_to_utf8(ent.path().filename());
        if (name.rfind("rev_", 0) == 0 && name != keep_name) {
            const std::string pstr = core::path_to_utf8(ent.path());
            if (is_store_path_pinned(pstr)) {
                std::lock_guard lock(pin_guard_mutex_);
                deferred_reclaim_dirs_.insert(pstr);
                continue;
            }
            fs::remove_all(ent.path(), ec);
            if (!ec) ++removed;
        }
    }
    return removed;
}

bool PlatformBridgeService::enqueue_worker(std::function<void()> work) {
    std::lock_guard lock(mutex_);
    if (!alive_->load(std::memory_order_acquire) || work_.size() >= 32) return false;
    try {
        if (!worker_.joinable()) worker_ = std::thread(&PlatformBridgeService::worker_loop, this);
        work_.push_back(std::move(work));
    } catch (...) {
        return false;
    }
    wake_worker_.notify_one();
    return true;
}

void PlatformBridgeService::worker_loop() {
    for (;;) {
        std::function<void()> work;
        {
            std::unique_lock lock(mutex_);
            wake_worker_.wait(lock, [this] { return !alive_->load() || !work_.empty(); });
            if (!alive_->load()) return;
            work = std::move(work_.front());
            work_.pop_front();
        }
        MainThreadDispatcher::Activity activity(active_dispatcher());
        if (!activity.accepting()) return;
        try {
            work();
        } catch (...) {
            log(ARK_LOG_ERROR, "Platform worker failed");
        }
    }
}

template<class Callback>
AsyncRequest PlatformBridgeService::begin_request_locked(std::string_view owner, Callback& callback,
                                                        uint32_t required, bool submit) {
    if (!alive_->load(std::memory_order_acquire)) return {};
    if (const auto& token = core::current_owner(); token && (!token->permits(required) || token->mod_id != owner)) return {};
    if (!ownership_.track(owner, [this](std::string_view id) { unregister_mod(id); }, 700, core::ResourceThread::MainGl)) return {};
    constexpr auto domain = std::is_same_v<Callback, PickerCallback> ? "platform.picker" :
                            std::is_same_v<Callback, DialogCallback> ? "platform.dialog" :
                            std::is_same_v<Callback, ImageCallback> ? "platform.image" :
                            std::is_same_v<Callback, UpdateCallbacks> ? "platform.update" : "platform.import";
    auto request = active_dispatcher()->accept_request(owner, domain, std::chrono::minutes(10));
    if (!request) return {};
    if (!request.subscribe([this, alive = alive_](const RequestReceipt& result) {
            if (alive->load(std::memory_order_acquire)) deliver_result(result);
        }) || (submit && !request.commit())) {
        request.retire();
        return {};
    }
    // The native UI owns its dialog once submitted. Revocation detaches the
    // adapter and cannot promise to dismiss it or roll back an export.
    if (submit) request.await_confirmation();
    pending_.emplace(request.id(), Pending{std::string(owner), request, std::move(callback)});
    return request;
}

template<class Callback>
AsyncRequest PlatformBridgeService::pending_request(uint64_t id) {
    std::lock_guard lock(mutex_);
    const auto it = pending_.find(id);
    if (it == pending_.end() || !std::holds_alternative<Callback>(it->second.callback)) return {};
    return it->second.request;
}

bool PlatformBridgeService::has_pending_dialog() const {
    std::lock_guard lock(mutex_);
    // A terminal picker may be retained for collection after its owner retires.
    // An outstanding OS dialog still blocks input even if its listener detached.
    return std::any_of(pending_.begin(), pending_.end(), [](const auto& entry) {
        return entry.second.takes_focus() && !entry.second.request.terminal();
    });
}

void PlatformBridgeService::collect_released_requests() {
    std::vector<decltype(Pending::callback)> released;
    std::lock_guard lock(mutex_);
    for (auto it = pending_.begin(); it != pending_.end();) {
        auto& pending = it->second;
        if (!pending.request.released()) {
            ++it;
            continue;
        }
        // Keep the callback type and ticket until the platform response
        // arrives. Releasing a subscription cannot cancel a submitted write.
        std::visit([&](auto& callback) {
            if constexpr (std::is_same_v<std::decay_t<decltype(callback)>, UpdateCallbacks>) {
                if (!callback.on_progress && !callback.on_complete) return;
            } else if (!callback) return;
            released.emplace_back(std::exchange(callback, {}));
        }, pending.callback);
        if (pending.request.terminal()) {
            it = pending_.erase(it);
        }
        else ++it;
    }
}

void PlatformBridgeService::discard_request(uint64_t id) {
    decltype(pending_)::node_type entry;
    {
        std::lock_guard lock(mutex_);
        entry = pending_.extract(id);
    }
    if (entry) {
        entry.mapped().request.retire();
    }
}

uint64_t PlatformBridgeService::show_alert(std::string owner_mod_id,
                                           const std::string& title,
                                           const std::string& message,
                                           const std::string& ok_label,
                                           DialogCallback cb) {
    collect_released_requests();
    uint64_t req_id = 0;
    std::function<void(uint64_t, const std::string&, const std::string&, const std::string&)> fn;
    {
        std::lock_guard lock(mutex_);
        fn = jni_.show_alert;
        req_id = begin_request_locked(owner_mod_id, cb, ARK_CAP_PLATFORM_UI, bool(fn)).id();
        if (!req_id) return 0;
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
    collect_released_requests();
    uint64_t req_id = 0;
    std::function<void(uint64_t, const std::string&, const std::string&, const std::string&, const std::string&)> fn;
    {
        std::lock_guard lock(mutex_);
        fn = jni_.show_confirm;
        req_id = begin_request_locked(owner_mod_id, cb, ARK_CAP_PLATFORM_UI, bool(fn)).id();
        if (!req_id) return 0;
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
    collect_released_requests();
    uint64_t req_id = 0;
    std::function<void(uint64_t, const std::string&, const std::string&, const std::string&, const std::string&, const std::string&)> fn;
    {
        std::lock_guard lock(mutex_);
        fn = jni_.show_text_input;
        req_id = begin_request_locked(owner_mod_id, cb, ARK_CAP_PLATFORM_UI, bool(fn)).id();
        if (!req_id) return 0;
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

    collect_released_requests();
    uint64_t req_id = 0;
    std::function<void(uint64_t, const std::string&, const std::string&, const std::string&, const std::string&, const std::string&)> fn;
    {
        std::lock_guard lock(mutex_);
        fn = jni_.show_form;
        req_id = begin_request_locked(owner_mod_id, cb, ARK_CAP_PLATFORM_UI, bool(fn)).id();
        if (!req_id) return 0;
    }
    if (fn) {
        fn(req_id, title, message, fields_json, ok_label, cancel_label);
    } else {
        post_dialog_result(req_id, false, "");
    }
    return req_id;
}

uint64_t PlatformBridgeService::pick_directory(std::string owner_mod_id, PickerCallback cb) {
    collect_released_requests();
    uint64_t req_id = 0;
    std::function<void(uint64_t)> fn;
    {
        std::lock_guard lock(mutex_);
        fn = jni_.pick_directory;
        req_id = begin_request_locked(owner_mod_id, cb, ARK_CAP_FILE_IMPORT, bool(fn)).id();
        if (!req_id) return 0;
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
    collect_released_requests();
    uint64_t req_id = 0;
    std::function<void(uint64_t, const std::string&)> fn;
    {
        std::lock_guard lock(mutex_);
        fn = jni_.pick_file;
        req_id = begin_request_locked(owner_mod_id, cb, ARK_CAP_FILE_IMPORT, bool(fn)).id();
        if (!req_id) return 0;
    }
    if (fn) {
        fn(req_id, mime_type);
    } else {
        post_picker_result(req_id, false, "", "Android SAF JNI bridge not installed (package ArkPlatformBridge DEX)");
    }
    return req_id;
}

uint64_t PlatformBridgeService::export_file_to_directory(std::string owner_mod_id,
                                                         const std::string& src_path,
                                                         const std::string& suggested_name,
                                                         const std::string& mime_type,
                                                         PickerCallback cb) {
    collect_released_requests();
    uint64_t req_id = 0;
    std::function<void(uint64_t, const std::string&, const std::string&, const std::string&)> fn;
    {
        std::lock_guard lock(mutex_);
        // The native API exposes the user-selected export dialog under platform_ui.
        // Script file operations keep their file_import requirement.
        const auto& owner = core::current_owner();
        const auto required = owner && owner->backend == core::Backend::Native
            ? ARK_CAP_PLATFORM_UI : ARK_CAP_FILE_IMPORT;
        req_id = begin_request_locked(owner_mod_id, cb, required, false).id();
        if (!req_id) return 0;
        fn = jni_.export_file_to_directory;
    }
    if (src_path.empty() || src_path.find('\0') != std::string::npos) {
        post_picker_result(req_id, false, "", "Source file path is empty or invalid");
        return req_id;
    }
    std::error_code ec;
    const fs::path src_fs = core::path_from_utf8(src_path);
    if (!fs::is_regular_file(src_fs, ec) || ec) {
        post_picker_result(req_id, false, "", "Source file to export does not exist");
        return req_id;
    }
    std::string clean_name = suggested_name;
    if (clean_name.empty()) {
        clean_name = core::path_to_utf8(src_fs.filename());
    }
    for (char& c : clean_name) {
        if (c == '/' || c == '\\' || c == ':' || c == '\r' || c == '\n' || c == '\t' || c == '\0') {
            c = '_';
        }
    }
    if (clean_name.empty() || clean_name == "." || clean_name == "..") {
        clean_name = "ark_export.dat";
    }
    const std::string effective_mime = mime_type.empty() ? std::string("application/octet-stream") : mime_type;
    if (fn) {
        auto request = pending_request<PickerCallback>(req_id);
        if (!request.commit()) return req_id;
        request.await_confirmation();
        fn(req_id, src_path, clean_name, effective_mime);
    } else {
        post_picker_result(req_id, false, "", "System directory export picker unavailable on this host");
    }
    return req_id;
}

void PlatformBridgeService::post_dialog_result(uint64_t req_id, bool accepted, std::string text) {
    auto request = pending_request<DialogCallback>(req_id);
    if (request) request.complete(accepted ? RequestPhase::Succeeded : RequestPhase::Failed, {}, std::move(text));
}

void PlatformBridgeService::post_picker_result(uint64_t req_id, bool ok, std::string staged_path, std::string error) {
    auto request = pending_request<PickerCallback>(req_id);
    if (request) request.complete(ok ? RequestPhase::Succeeded : RequestPhase::Failed,
                                  std::move(error), std::move(staged_path));
}

void PlatformBridgeService::post_image_result(uint64_t req_id, ImageProcessResult result) {
    auto request = pending_request<ImageCallback>(req_id);
    const auto phase = result.ok ? RequestPhase::Succeeded : RequestPhase::Failed;
    auto error = result.error;
    if (request) request.complete(phase, std::move(error), std::move(result));
}

bool PlatformBridgeService::show_toast(const std::string& message, bool long_duration) {
    if (message.empty()) return false;
    std::function<void(const std::string&, bool)> fn;
    {
        std::lock_guard lock(mutex_);
        fn = jni_.show_toast;
    }
    if (fn) {
        fn(message, long_duration);
        return true;
    }
    log(ARK_LOG_INFO, "Toast: " + message);
    return true;
}

uint64_t PlatformBridgeService::process_image(std::string owner_mod_id,
                                              const ImageProcessSpec& spec,
                                              ImageCallback cb) {
    collect_released_requests();
    uint64_t req_id = 0;
    std::function<void(uint64_t, const std::string&)> fn;
    {
        std::lock_guard lock(mutex_);
        fn = jni_.process_image;
        req_id = begin_request_locked(owner_mod_id, cb, ARK_CAP_FILE_IMPORT, bool(fn)).id();
        if (!req_id) return 0;
    }
    if (fn) {
        core::json::JsonObject obj;
        obj.emplace_back("src_path", core::json::JsonVal{spec.src_path});
        obj.emplace_back("dst_path", core::json::JsonVal{spec.dst_path});
        obj.emplace_back("width", core::json::JsonVal{static_cast<double>(spec.width)});
        obj.emplace_back("height", core::json::JsonVal{static_cast<double>(spec.height)});
        obj.emplace_back("fit", core::json::JsonVal{spec.fit.empty() ? std::string("cover_crop") : spec.fit});
        obj.emplace_back("format", core::json::JsonVal{spec.format});
        obj.emplace_back("quality", core::json::JsonVal{static_cast<double>(std::clamp(spec.quality, 1, 100))});
        obj.emplace_back("bg_color", core::json::JsonVal{spec.bg_color});
        obj.emplace_back("max_input_pixels", core::json::JsonVal{static_cast<double>(spec.max_input_pixels)});
        fn(req_id, core::json::serialize(core::json::JsonVal{std::move(obj)}));
    } else {
        ImageProcessResult result;
        result.error = "UNSUPPORTED: image processing backend unavailable";
        post_image_result(req_id, std::move(result));
    }
    return req_id;
}

uint64_t PlatformBridgeService::render_placeholder_cover(std::string owner_mod_id,
                                                         const PlaceholderCoverSpec& spec,
                                                         ImageCallback cb) {
    collect_released_requests();
    uint64_t req_id = 0;
    std::function<void(uint64_t, const std::string&)> fn;
    {
        std::lock_guard lock(mutex_);
        fn = jni_.render_placeholder_cover;
        req_id = begin_request_locked(owner_mod_id, cb, ARK_CAP_FILE_IMPORT, bool(fn)).id();
        if (!req_id) return 0;
    }
    if (fn) {
        core::json::JsonObject obj;
        obj.emplace_back("dst_path", core::json::JsonVal{spec.dst_path});
        obj.emplace_back("title", core::json::JsonVal{spec.title});
        obj.emplace_back("subtitle", core::json::JsonVal{spec.subtitle});
        obj.emplace_back("width", core::json::JsonVal{static_cast<double>(std::clamp(spec.width, 16, 4096))});
        obj.emplace_back("height", core::json::JsonVal{static_cast<double>(std::clamp(spec.height, 16, 4096))});
        obj.emplace_back("bg_top_color", core::json::JsonVal{spec.bg_top_color});
        obj.emplace_back("bg_bottom_color", core::json::JsonVal{spec.bg_bottom_color});
        obj.emplace_back("accent_color", core::json::JsonVal{spec.accent_color});
        obj.emplace_back("style", core::json::JsonVal{spec.style.empty() ? std::string("pack_card") : spec.style});
        fn(req_id, core::json::serialize(core::json::JsonVal{std::move(obj)}));
    } else if (!enqueue_worker([this, req_id, spec] {
        auto request = pending_request<ImageCallback>(req_id);
        if (!request || !request.commit()) return;
        try {
            post_image_result(req_id, render_placeholder_cover_host(spec));
        } catch (...) {
            request.complete(RequestPhase::Failed, "Placeholder rendering failed");
        }
    })) {
        discard_request(req_id);
        return 0;
    }
    return req_id;
}

bool PlatformBridgeService::is_protected_system_key(int32_t android_key_code) noexcept {
    /* Hardware keys that MUST NEVER be intercepted or consumed by mods:
       24=VOLUME_UP, 25=VOLUME_DOWN, 26=POWER, 27=CAMERA, 79=HEADSETHOOK, 164=VOLUME_MUTE */
    return android_key_code == 24 || android_key_code == 25 || android_key_code == 26 ||
           android_key_code == 27 || android_key_code == 79 || android_key_code == 164;
}

bool PlatformBridgeService::set_window_input_block(bool block_touch, bool block_back_key, bool block_keyboard) {
    std::function<void(bool, bool, bool)> fn;
    {
        std::lock_guard lock(mutex_);
        window_block_touch_ = block_touch;
        window_block_back_ = block_back_key;
        window_block_keyboard_ = block_keyboard;
        fn = jni_.set_window_input_block;
    }
    if (fn) fn(block_touch, block_back_key, block_keyboard);
    return true;
}

void PlatformBridgeService::set_key_event_handler(KeyEventHandler handler) {
    std::function<void(bool)> fwd_fn;
    const bool enable = static_cast<bool>(handler);
    {
        std::lock_guard lock(mutex_);
        key_event_handler_.swap(handler);
        fwd_fn = jni_.set_key_forwarding_enabled;
    }
    if (fwd_fn) fwd_fn(enable);
}

bool PlatformBridgeService::dispatch_native_key_event(const PlatformKeyEvent& ev) {
    if (is_protected_system_key(ev.key_code)) return false;
    KeyEventHandler handler;
    {
        auto target = acquire_callback_target();
        if (!target || !target->active_dispatcher()->is_main_thread()) return false;
        std::lock_guard lock(target->mutex_);
        handler = target->key_event_handler_;
    }
    return handler && handler(ev);
}

bool PlatformBridgeService::post_native_key_event(PlatformKeyEvent ev, std::function<bool()> claim,
                                                  std::function<void(bool)> finish) {
    if (is_protected_system_key(ev.key_code) || !claim || !finish) return false;
    auto target = acquire_callback_target();
    if (!target || !target->active_dispatcher()->has_main_thread()) return false;
    // The OS owns the fallback. Claim it before calling listeners so that
    // an expired or dropped key cannot act on a later frame.
    return target->active_dispatcher()->post(
        [alive = target->alive_, ev = std::move(ev), claim = std::move(claim), finish = std::move(finish)] {
            if (!alive->load(std::memory_order_acquire) || !claim()) return;
            bool consumed = false;
            try {
                consumed = dispatch_native_key_event(ev);
            } catch (...) {
                finish(false);
                throw;
            }
            finish(consumed);
        }, target->dispatcher_owner_) != 0;
}

void PlatformBridgeService::deliver_result(const RequestReceipt& receipt) {
    decltype(pending_)::node_type entry;
    {
        std::lock_guard lock(mutex_);
        entry = pending_.extract(receipt.id);
    }
    if (!entry) return;
    auto& pending = entry.mapped();
    if (!core::same_owner(pending.request.owner())) return;
    const bool ok = receipt.phase == RequestPhase::Succeeded;
    const auto* text = std::any_cast<std::string>(&receipt.result);
    const std::string empty;
    std::visit([&](auto& callback) {
        using Callback = std::decay_t<decltype(callback)>;
        if constexpr (std::is_same_v<Callback, UpdateCallbacks>) {
            if (callback.on_complete) callback.on_complete(receipt.id, ok, text ? *text : empty, receipt.error);
        } else if constexpr (std::is_same_v<Callback, ImageCallback>) {
            const auto* image = std::any_cast<ImageProcessResult>(&receipt.result);
            if (callback) callback(receipt.id, image ? *image : ImageProcessResult{false, 0, 0, 0, receipt.error});
        } else if constexpr (std::is_same_v<Callback, PickerCallback>) {
            if (callback) callback(receipt.id, ok, text ? *text : empty, receipt.error);
        } else if constexpr (std::is_same_v<Callback, DialogCallback>) {
            if (callback) callback(receipt.id, ok, text ? *text : receipt.error);
        } else if (callback) {
            callback(receipt);
        }
    }, pending.callback);
}

void PlatformBridgeService::post_update_progress(uint64_t req_id, uint32_t percent, std::string stage) {
    auto request = pending_request<UpdateCallbacks>(req_id);
    if (!request) return;
    request.progress([this, alive = alive_, req_id, percent, stage = std::move(stage)] {
        if (!alive->load(std::memory_order_acquire)) return;
        UpdateProgressCallback callback;
        {
            std::lock_guard lock(mutex_);
            auto it = pending_.find(req_id);
            if (it == pending_.end() || !core::same_owner(it->second.request.owner())) return;
            callback = std::get<UpdateCallbacks>(it->second.callback).on_progress;
        }
        if (callback) callback(req_id, percent, stage);
    });
}

void PlatformBridgeService::post_update_result(uint64_t req_id, bool ok,
                                               std::string output_path, std::string message) {
    auto request = pending_request<UpdateCallbacks>(req_id);
    if (request) request.complete(ok ? RequestPhase::Succeeded : RequestPhase::Failed,
                                  std::move(message), std::move(output_path));
}

bool PlatformBridgeService::ed25519_verify_hex(std::string_view sig_hex,
                                               std::string_view msg,
                                               std::string_view pubkey_hex) noexcept {
    return core::crypto::ed25519_verify_hex(sig_hex, msg, pubkey_hex);
}

bool PlatformBridgeService::get_host_app_info(ArkHostAppInfo& out_info) const {
    std::memset(&out_info, 0, sizeof(out_info));
    out_info.struct_size = sizeof(out_info);
#if defined(_WIN32)
    out_info.pid = static_cast<int64_t>(_getpid());
#else
    out_info.pid = static_cast<int64_t>(getpid());
#endif
    copy_cstr("host", out_info.platform, sizeof(out_info.platform));
    copy_cstr("x64", out_info.arch, sizeof(out_info.arch));
    const std::string data_dir = !data_root_.empty() ? data_root_ : staging_root_;
    copy_cstr(data_dir, out_info.data_root, sizeof(out_info.data_root));
    if (!data_dir.empty()) {
        std::error_code ec;
        const auto sp = fs::space(core::path_from_utf8(data_dir), ec);
        if (!ec) out_info.available_storage_bytes = sp.available;
    }

    std::function<bool(ArkHostAppInfo&)> fn;
    {
        std::lock_guard lock(mutex_);
        fn = jni_.get_host_app_info;
    }
    if (fn) {
        (void)fn(out_info);
    }
    return true;
}

bool PlatformBridgeService::copy_text_to_clipboard(const std::string& text, std::string* out_error) {
    std::function<bool(const std::string&, std::string&)> fn;
    {
        std::lock_guard lock(mutex_);
        fn = jni_.copy_text_to_clipboard;
    }
    if (!fn) {
        if (out_error) *out_error = "Clipboard bridge unavailable on this host";
        return false;
    }
    std::string err;
    const bool ok = fn(text, err);
    if (!ok && out_error) *out_error = err.empty() ? "Clipboard write failed" : err;
    return ok;
}

bool PlatformBridgeService::share_file(const std::string& file_path, const std::string& mime_type,
                                       const std::string& title, std::string* out_error) {
    std::function<bool(const std::string&, const std::string&, const std::string&, std::string&)> fn;
    {
        std::lock_guard lock(mutex_);
        fn = jni_.share_file;
    }
    if (!fn) {
        if (out_error) *out_error = "File share bridge unavailable on this host";
        return false;
    }
    std::string err;
    const bool ok = fn(file_path, mime_type, title, err);
    if (!ok && out_error) *out_error = err.empty() ? "File share failed" : err;
    return ok;
}

bool PlatformBridgeService::open_url(const std::string& url, std::string* out_error) {
    std::function<bool(const std::string&, std::string&)> fn;
    {
        std::lock_guard lock(mutex_);
        fn = jni_.open_url;
    }
    if (!fn) {
        if (out_error) *out_error = "URL handoff bridge unavailable on this host";
        return false;
    }
    std::string err;
    const bool ok = fn(url, err);
    if (!ok && out_error) *out_error = err.empty() ? "Failed opening URL" : err;
    return ok;
}

bool PlatformBridgeService::collect_platform_diagnostics(const std::string& session_dir,
                                                         int64_t prev_pid,
                                                         int64_t prev_start_ms,
                                                         int64_t cur_start_ms,
                                                         bool& out_prev_crash,
                                                         std::string* out_error) {
    out_prev_crash = false;
    std::function<bool(const std::string&, int64_t, int64_t, int64_t, bool&, std::string&)> fn;
    {
        std::lock_guard lock(mutex_);
        fn = jni_.collect_platform_diagnostics;
    }
    if (fn) {
        std::string err;
        const bool ok = fn(session_dir, prev_pid, prev_start_ms, cur_start_ms, out_prev_crash, err);
        if (!ok && out_error) *out_error = err;
        return ok;
    }
    // Portable host fallback: mirror arkloader.log if present in <data_root>/logs/
    std::error_code ec;
    const fs::path session_fs = core::path_from_utf8(session_dir);
    fs::create_directories(session_fs, ec);
    if (!data_root_.empty()) {
        const fs::path log_src = core::path_from_utf8(data_root_) / "logs" / "arkloader.log";
        if (fs::is_regular_file(log_src, ec) && !ec) {
            fs::copy_file(log_src, session_fs / "arkloader.log",
                          fs::copy_options::overwrite_existing, ec);
        }
    }
    return true;
}

uint64_t PlatformBridgeService::repackage_and_install_update(std::string owner_mod_id,
                                                             const std::string& spec_json,
                                                             UpdateProgressCallback on_progress,
                                                             UpdateResultCallback on_complete) {
    AsyncRequest request;
    std::function<void(uint64_t, const std::string&)> fn;
    collect_released_requests();
    UpdateCallbacks callbacks{std::move(on_progress), std::move(on_complete)};
    {
        std::lock_guard lock(mutex_);
        fn = jni_.repackage_and_install_update;
        request = begin_request_locked(owner_mod_id, callbacks, 0, bool(fn));
    }
    if (!request) return 0;
    if (fn) {
        fn(request.id(), spec_json);
    } else if (!enqueue_worker([this, request, spec_json] {
        if (!request.commit()) return;
        try {
            auto result = build_update_(spec_json, [this, id = request.id()](uint32_t percent, const std::string& stage) {
                post_update_progress(id, percent, stage);
            });
            post_update_result(request.id(), result.ok, std::move(result.path), std::move(result.message));
        } catch (const std::exception& ex) {
            request.complete(RequestPhase::Failed, ex.what());
        } catch (...) {
            request.complete(RequestPhase::Failed, "Update builder failed");
        }
    })) {
        discard_request(request.id());
        return 0;
    }
    return request.id();
}

void PlatformBridgeService::drain_on_main_thread() {
    if (auto* d = active_dispatcher()) {
        (void)d->drain(0);
    }
}

void PlatformBridgeService::set_visible_size_provider(VisibleSizeProvider provider) {
    std::lock_guard lock(mutex_);
    visible_size_provider_ = std::move(provider);
}

void PlatformBridgeService::set_safe_area_insets_override(std::optional<SafeAreaInsets> override_insets) {
    std::lock_guard lock(mutex_);
    safe_area_override_ = override_insets;
}

SafeAreaInsets PlatformBridgeService::get_safe_area_insets() const {
    std::function<bool(SafeAreaInsets&)> query_fn;
    VisibleSizeProvider vis_fn;
    {
        std::lock_guard lock(mutex_);
        if (safe_area_override_.has_value()) {
            return *safe_area_override_;
        }
        query_fn = jni_.get_safe_area_insets_normalized;
        vis_fn = visible_size_provider_;
    }
    if (!query_fn) return {};
    SafeAreaInsets norm{};
    if (!query_fn(norm)) return {};
    auto clamp_ratio = [](float v) -> float {
        if (!std::isfinite(v) || v < 0.0f) return 0.0f;
        return std::min(v, 0.45f);
    };
    float vis_w = 1280.0f;
    float vis_h = 720.0f;
    if (vis_fn) {
        const auto [w, h] = vis_fn();
        if (std::isfinite(w) && w > 1.0f && std::isfinite(h) && h > 1.0f) {
            vis_w = w;
            vis_h = h;
        }
    }
    return SafeAreaInsets{
        clamp_ratio(norm.top) * vis_h,
        clamp_ratio(norm.bottom) * vis_h,
        clamp_ratio(norm.left) * vis_w,
        clamp_ratio(norm.right) * vis_w,
    };
}

void PlatformBridgeService::unregister_mod(std::string_view mod_id) {
    if (mod_id.empty()) return;
    // Keep typed tickets addressable for OS callbacks after the caller
    // retires. Only a terminal result or deadline can settle a submitted UI.
    std::vector<AsyncRequest> retired;
    decltype(store_watches_) watches;
    {
        std::lock_guard lock(mutex_);
        for (const auto& [_, pending] : pending_) {
            if (pending.owner_mod_id == mod_id && pending.request.owner() == core::current_owner())
                retired.push_back(pending.request);
        }
        for (auto it = store_watches_.begin(); it != store_watches_.end();) {
            if (it->second.owner_mod_id == mod_id && it->second.token == core::current_owner())
                watches.insert(store_watches_.extract(it++));
            else ++it;
        }
        store_watch_count_.store(static_cast<uint32_t>(store_watches_.size()), std::memory_order_release);
    }
    for (const auto& request : retired) request.retire();
    collect_released_requests();
}

PlatformBridgeStatus PlatformBridgeService::status() const {
    std::lock_guard lock(mutex_);
    PlatformBridgeStatus st;
    st.jni_bridge_available = jni_.available();
    st.zlib_deflate_available = SecureZipExtractor::has_zlib_deflate();
    st.pending_requests = static_cast<uint32_t>(std::count_if(pending_.begin(), pending_.end(),
        [](const auto& entry) { return !entry.second.request.released(); }));
    st.store_root = store_root_;
    st.staging_root = staging_root_;
    return st;
}

bool PlatformBridgeService::is_confined_import_path(std::string_view active_mod_id,
                                                    std::string_view raw_path,
                                                    std::string_view mod_files_root,
                                                    bool allow_store,
                                                    bool require_strict_subdir) const {
    const auto& token = core::current_owner();
    if (token && (!token->active() || token->mod_id != active_mod_id)) return false;
    if (core::is_manager() || (!token && active_mod_id.empty())) return true;
    const auto st = status();
    if (raw_path.empty() || raw_path.find('\0') != std::string_view::npos) return false;
    namespace fs = std::filesystem;
    std::error_code ec;
    const fs::path target = fs::weakly_canonical(core::path_from_utf8(raw_path), ec);
    if (ec || target.empty()) return false;
    auto under = [&](const fs::path& base) {
        ec.clear();
        const fs::path canon = fs::weakly_canonical(base, ec);
        return !ec && !canon.empty() &&
               std::mismatch(canon.begin(), canon.end(), target.begin(), target.end()).first == canon.end() &&
               (!require_strict_subdir || target != canon);
    };
    if (!st.staging_root.empty() && under(core::path_from_utf8(st.staging_root))) return true;
    if (allow_store && !st.store_root.empty() && is_valid_store_token(active_mod_id) &&
        under(core::path_from_utf8(st.store_root) / core::path_from_utf8(active_mod_id))) {
        return true;
    }
    if (!mod_files_root.empty() && under(core::path_from_utf8(mod_files_root))) return true;
    return false;
}

} // namespace ark::runtime
