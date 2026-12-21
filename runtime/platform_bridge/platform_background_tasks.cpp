// PlatformBridgeService — Responsibility 4: Background Worker Queue, Image/Media & Package Update Tasks.
#include "platform_bridge/detail/platform_bridge_internal.hpp"

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "ark/core/crc32.hpp"
#include "ark/core/crypto.hpp"
#include "ark/core/fs_utf8.hpp"
#include "ark/core/json.hpp"
#include "ark/core/resource_budget.hpp"

namespace ark::runtime {

namespace {

namespace fs = std::filesystem;

constexpr size_t kMaxPlatformWorkerQueue = 32;
constexpr uint32_t kMaxPlatformWorkerPerOwner = 16;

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
        raw.push_back(0u);
        const size_t off = static_cast<size_t>(y) * row_bytes;
        raw.insert(raw.end(), rgba.begin() + static_cast<ptrdiff_t>(off),
                   rgba.begin() + static_cast<ptrdiff_t>(off + row_bytes));
    }

    uint32_t s1 = 1u, s2 = 0u;
    for (uint8_t b : raw) {
        s1 = (s1 + b) % 65521u;
        s2 = (s2 + s1) % 65521u;
    }
    const uint32_t adler = (s2 << 16) | s1;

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
    ihdr.push_back(8u);
    ihdr.push_back(6u);
    ihdr.push_back(0u);
    ihdr.push_back(0u);
    ihdr.push_back(0u);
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

} // namespace

bool PlatformBridgeService::enqueue_worker(std::function<void()> work, std::string owner_mod_id) {
    const auto owner_tok = core::current_owner();
    std::lock_guard lock(mutex_);
    if (!alive_->load(std::memory_order_acquire) || work_.size() >= kMaxPlatformWorkerQueue) return false;
    if (!owner_mod_id.empty()) {
        const auto it = worker_inflight_by_owner_.find(owner_mod_id);
        if (it != worker_inflight_by_owner_.end() && it->second >= kMaxPlatformWorkerPerOwner) {
            return false;
        }
    }
    bool reserved = false;
    if (owner_tok) {
        if (owner_tok->budget().try_reserve(core::BudgetBucket::PlatformWorkerTasks, 1) != core::BudgetRejectCode::Ok) {
            return false;
        }
        reserved = true;
    }
    try {
        if (!worker_.joinable()) worker_ = std::thread(&PlatformBridgeService::worker_loop, this);
        if (!owner_mod_id.empty()) ++worker_inflight_by_owner_[owner_mod_id];
        work_.push_back(WorkerItem{std::move(owner_mod_id), owner_tok, reserved, std::move(work)});
    } catch (...) {
        if (reserved && owner_tok) {
            if (auto* ledger = owner_tok->budget_if_allocated()) {
                ledger->release(core::BudgetBucket::PlatformWorkerTasks, 1);
            }
        }
        return false;
    }
    wake_worker_.notify_one();
    return true;
}

void PlatformBridgeService::worker_loop() {
    for (;;) {
        WorkerItem item;
        {
            std::unique_lock lock(mutex_);
            wake_worker_.wait(lock, [this] { return !alive_->load() || !work_.empty(); });
            if (!alive_->load()) return;
            item = std::move(work_.front());
            work_.pop_front();
        }
        auto release_accounting = [&] {
            if (item.budget_reserved && item.owner_token) {
                if (auto* ledger = item.owner_token->budget_if_allocated()) {
                    ledger->release(core::BudgetBucket::PlatformWorkerTasks, 1);
                }
                item.budget_reserved = false;
            }
            if (!item.owner_mod_id.empty()) {
                std::lock_guard lock(mutex_);
                if (auto it = worker_inflight_by_owner_.find(item.owner_mod_id); it != worker_inflight_by_owner_.end()) {
                    if (it->second <= 1) worker_inflight_by_owner_.erase(it);
                    else --it->second;
                }
            }
        };
        MainThreadDispatcher::Activity activity(active_dispatcher());
        if (!activity.accepting()) {
            release_accounting();
            return;
        }
        try {
            if (item.fn) item.fn();
        } catch (...) {
            log(ARK_LOG_ERROR, "Platform worker failed");
        }
        release_accounting();
    }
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
            work = {};
            if (result.has_value()) request.complete(RequestPhase::Succeeded, {}, std::move(result));
            else request.complete(RequestPhase::Failed, std::move(error));
        } catch (...) {
            work = {};
            request.complete(request.phase() == RequestPhase::Committed
                                 ? RequestPhase::Unconfirmed : RequestPhase::Failed,
                             "Asset import interrupted");
        }
    }, owner)) {
        discard_request(request.id());
        if (out_error) *out_error = "Asset import queue full";
        return 0;
    }
    return request.id();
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
    }, owner_mod_id)) {
        discard_request(req_id);
        return 0;
    }
    return req_id;
}

void PlatformBridgeService::post_image_result(uint64_t req_id, ImageProcessResult result) {
    auto request = pending_request<ImageCallback>(req_id);
    const auto phase = result.ok ? RequestPhase::Succeeded : RequestPhase::Failed;
    auto error = result.error;
    if (request) request.complete(phase, std::move(error), std::move(result));
}

uint64_t PlatformBridgeService::repackage_and_install_update(std::string owner_mod_id,
                                                             const std::string& spec_json,
                                                             UpdateProgressCallback on_progress,
                                                             UpdateResultCallback on_complete) {
    if (!core::is_trusted_host_or_first_party()) {
        return 0;
    }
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
    }, owner_mod_id)) {
        discard_request(request.id());
        return 0;
    }
    return request.id();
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

} // namespace ark::runtime
