#include "platform_bridge/platform_bridge_service.hpp"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "ark/core/fs_utf8.hpp"
#include "ark/core/resource_budget.hpp"

namespace ark::runtime {
namespace {

namespace fs = std::filesystem;

int64_t now_unix_ms() noexcept {
    using namespace std::chrono;
    return duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
}

bool is_path_under_base(const fs::path& candidate, const fs::path& base) {
    if (candidate.empty() || base.empty()) return false;
    auto [base_it, cand_it] = std::mismatch(base.begin(), base.end(), candidate.begin(), candidate.end());
    return base_it == base.end();
}

} // namespace

std::unordered_map<std::string, PlatformBridgeService::StoreWatchFileStamp>
PlatformBridgeService::scan_snapshot(const std::string& root, bool recursive, uint32_t cap) {
    const auto root_fs = core::path_from_utf8(root);
    std::unordered_map<std::string, StoreWatchFileStamp> snap;
    std::error_code sec;
    if (!fs::is_directory(root_fs, sec) || sec) return snap;
    auto visit = [&](const fs::directory_entry& ent) {
        if (snap.size() >= cap) return;
        std::error_code tec;
        const auto st = ent.symlink_status(tec);
        if (tec || fs::is_symlink(st)) return;
        if (!fs::is_regular_file(st) && !fs::is_directory(st)) return;
        const fs::path rel = fs::relative(ent.path(), root_fs, tec);
        if (tec || rel.empty()) return;
        const std::string rel_s = core::path_to_generic_utf8(rel);
        if (rel_s.empty() || rel_s == "." || rel_s.starts_with("..")) return;
        StoreWatchFileStamp stamp{};
        stamp.is_dir = fs::is_directory(st);
        if (!stamp.is_dir) {
            const auto fsz = fs::file_size(ent.path(), tec);
            if (!tec) stamp.size = fsz;
        }
        tec.clear();
        const auto wt = fs::last_write_time(ent.path(), tec);
        if (!tec) {
            stamp.mtime_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(wt.time_since_epoch()).count();
        }
        snap.emplace(rel_s, stamp);
    };
    if (recursive) {
        for (auto it = fs::recursive_directory_iterator(root_fs, fs::directory_options::skip_permission_denied, sec);
             !sec && it != fs::recursive_directory_iterator(); it.increment(sec)) {
            if (it.depth() > 10) {
                it.disable_recursion_pending();
                continue;
            }
            visit(*it);
            if (snap.size() >= cap) break;
        }
    } else {
        for (auto it = fs::directory_iterator(root_fs, fs::directory_options::skip_permission_denied, sec);
             !sec && it != fs::directory_iterator(); it.increment(sec)) {
            visit(*it);
            if (snap.size() >= cap) break;
        }
    }
    return snap;
}

std::optional<uint64_t> PlatformBridgeService::watch_store(std::string owner_mod_id,
                                                           const StoreWatchOptions& opts,
                                                           std::string_view mod_files_root,
                                                           StoreWatchCallback cb,
                                                           std::string* out_error) {
    if (!alive_->load(std::memory_order_acquire)) {
        if (out_error) *out_error = "PlatformBridgeService is shut down";
        return std::nullopt;
    }
    if (owner_mod_id.empty()) {
        if (out_error) *out_error = "Caller mod_id is required";
        return std::nullopt;
    }
    if (!cb) {
        if (out_error) *out_error = "Store watch callback is required";
        return std::nullopt;
    }

    const auto& token = core::current_owner();
    if (token && (!token->permits(ARK_CAP_FILE_IMPORT) || token->mod_id != owner_mod_id)) {
        if (out_error) *out_error = "Invalid store watch owner";
        return std::nullopt;
    }
    const bool privileged = core::is_manager();
    std::string scope_kind = "asset_store";
    std::string ns = opts.ns.empty() ? owner_mod_id : opts.ns;
    fs::path target_dir;
    std::error_code ec;

    if (opts.path.empty()) {
        if (store_root_.empty()) {
            if (out_error) *out_error = "Asset store root unavailable";
            return std::nullopt;
        }
        if (!is_valid_store_token(ns)) {
            if (out_error) *out_error = "Invalid store watch namespace";
            return std::nullopt;
        }
        if (!privileged && ns != owner_mod_id) {
            if (out_error) *out_error = "Store watch namespace must match active mod id";
            return std::nullopt;
        }
        target_dir = core::path_from_utf8(store_root_) / core::path_from_utf8(ns);
        fs::create_directories(target_dir, ec);
        ec.clear();
        target_dir = fs::weakly_canonical(target_dir, ec);
        if (ec || target_dir.empty()) {
            if (out_error) *out_error = "Failed to resolve asset store directory";
            return std::nullopt;
        }
        scope_kind = "asset_store";
    } else {
        if (!is_confined_import_path(owner_mod_id, opts.path, mod_files_root,
                                     /*allow_store=*/true, /*require_strict_subdir=*/false)) {
            if (out_error) *out_error = "Watch path must stay within authorized asset store, staging, or mod data directory";
            return std::nullopt;
        }
        target_dir = fs::weakly_canonical(core::path_from_utf8(opts.path), ec);
        if (ec || target_dir.empty()) {
            if (out_error) *out_error = "Cannot resolve watch directory";
            return std::nullopt;
        }
        scope_kind = "mod_data";
        if (!store_root_.empty()) {
            const fs::path store_canon = fs::weakly_canonical(core::path_from_utf8(store_root_), ec);
            if (!ec && is_path_under_base(target_dir, store_canon)) scope_kind = "asset_store";
        }
        if (scope_kind == "mod_data" && !staging_root_.empty()) {
            ec.clear();
            const fs::path stage_canon = fs::weakly_canonical(core::path_from_utf8(staging_root_), ec);
            if (!ec && is_path_under_base(target_dir, stage_canon)) scope_kind = "staging";
        }
    }

    const uint32_t interval_ms = std::clamp<uint32_t>(opts.poll_interval_ms, 50u, 60000u);
    const uint32_t max_entries = std::clamp<uint32_t>(opts.max_entries, 16u, 4096u);
    const std::string root_utf8 = core::path_to_generic_utf8(target_dir);
    const std::string dedupe_key = opts.key.empty() ? root_utf8 : opts.key;

    auto baseline = scan_snapshot(root_utf8, opts.recursive, max_entries);

    StoreWatchCallback retired_cb;
    uint64_t watch_id = 0;
    std::optional<StoreWatchEvent> initial_ev;
    {
        std::lock_guard lock(mutex_);
        if (!alive_->load(std::memory_order_acquire)) {
            if (out_error) *out_error = "PlatformBridgeService is shut down";
            return std::nullopt;
        }
        if (!ownership_.track(owner_mod_id, [this](std::string_view id) { unregister_mod(id); }, 700)) {
            if (out_error) *out_error = "Invalid store watch owner";
            return std::nullopt;
        }
        // Hot-reload idempotency: replace any prior watch by same owner + dedupe_key.
        bool replaced_existing = false;
        for (auto it = store_watches_.begin(); it != store_watches_.end(); ++it) {
            if (core::same_owner(it->second.token) && it->second.owner_mod_id == owner_mod_id && it->second.dedupe_key == dedupe_key) {
                retired_cb = std::move(it->second.cb);
                store_watches_.erase(it);
                replaced_existing = true;
                break;
            }
        }
        if (store_watches_.size() >= 128 ||
            std::count_if(store_watches_.begin(), store_watches_.end(), [&](const auto& record) {
                return record.second.owner_mod_id == owner_mod_id && record.second.token == token;
            }) >= 16) {
            if (out_error) *out_error = "Store watch limit reached";
            return std::nullopt;
        }
        if (!replaced_existing && token) {
            if (token->budget().try_reserve(core::BudgetBucket::StoreWatches, 1) != core::BudgetRejectCode::Ok) {
                if (out_error) *out_error = "Store watch resource budget exceeded";
                return std::nullopt;
            }
        }
        watch_id = next_watch_id_.fetch_add(1, std::memory_order_relaxed);
        StoreWatchEntry entry{};
        entry.id = watch_id;
        entry.owner_mod_id = owner_mod_id;
        entry.dedupe_key = dedupe_key;
        entry.key = opts.key;
        entry.scope_kind = scope_kind;
        entry.ns = ns;
        entry.root_dir = root_utf8;
        entry.poll_interval_ms = interval_ms;
        entry.max_entries = max_entries;
        entry.recursive = opts.recursive;
        entry.generation = 1;
        entry.snapshot = std::move(baseline);
        entry.cb = std::move(cb);

        if (opts.emit_initial && !entry.snapshot.empty()) {
            StoreWatchEvent ev{};
            ev.watch_id = watch_id;
            ev.key = entry.key;
            ev.scope_kind = entry.scope_kind;
            ev.ns = entry.ns;
            ev.added.reserve(entry.snapshot.size());
            for (const auto& [rel, _] : entry.snapshot) ev.added.push_back(rel);
            std::sort(ev.added.begin(), ev.added.end());
            ev.total_files = static_cast<uint32_t>(entry.snapshot.size());
            ev.generation = entry.generation;
            ev.scanned_at_ms = now_unix_ms();
            initial_ev = std::move(ev);
        }
        store_watches_.emplace(watch_id, std::move(entry));
        store_watch_count_.store(static_cast<uint32_t>(store_watches_.size()), std::memory_order_release);
    }

    // Release any replaced callback outside mutex_.
    retired_cb = nullptr;

    if (initial_ev) {
        if (auto* d = active_dispatcher()) {
            const std::string owner_copy = owner_mod_id;
            (void)d->post(
                [this, alive = alive_, ev = std::move(*initial_ev)]() {
                    if (alive->load(std::memory_order_acquire)) deliver_store_watch(ev);
                },
                owner_copy);
        }
    }
    return watch_id;
}

void PlatformBridgeService::deliver_store_watch(const StoreWatchEvent& ev) {
    StoreWatchCallback cb;
    {
        std::lock_guard lock(mutex_);
        const auto it = store_watches_.find(ev.watch_id);
        if (it == store_watches_.end() || !core::same_owner(it->second.token)) return;
        cb = it->second.cb;
    }
    if (cb) cb(ev);
}

bool PlatformBridgeService::unwatch_store(std::string_view owner_mod_id, uint64_t watch_id) {
    if (watch_id == 0) return false;
    StoreWatchCallback retired_cb;
    bool removed = false;
    {
        std::lock_guard lock(mutex_);
        auto it = store_watches_.find(watch_id);
        if (it != store_watches_.end() &&
            (!core::current_owner() || core::same_owner(it->second.token)) &&
            (owner_mod_id.empty() || it->second.owner_mod_id == owner_mod_id)) {
            retired_cb = std::move(it->second.cb);
            if (it->second.token) {
                if (auto* ledger = it->second.token->budget_if_allocated()) {
                    ledger->release(core::BudgetBucket::StoreWatches, 1);
                }
            }
            store_watches_.erase(it);
            store_watch_count_.store(static_cast<uint32_t>(store_watches_.size()), std::memory_order_release);
            removed = true;
        }
    }
    retired_cb = nullptr;
    return removed;
}

uint32_t PlatformBridgeService::poll_store_watches(std::string_view owner_mod_id, uint64_t watch_id) {
    if (store_watch_count_.load(std::memory_order_acquire) == 0) return 0;

    struct ScanTask {
        uint64_t id = 0;
        std::string root_dir;
        bool recursive = true;
        uint32_t max_entries = 4096;
        uint64_t generation = 0;
    };
    std::vector<ScanTask> tasks;
    {
        std::lock_guard lock(mutex_);
        for (const auto& [id, w] : store_watches_) {
            if (watch_id != 0 && id != watch_id) continue;
            if (core::current_owner() && !core::same_owner(w.token)) continue;
            if (!owner_mod_id.empty() && w.owner_mod_id != owner_mod_id) continue;
            tasks.push_back(ScanTask{id, w.root_dir, w.recursive, w.max_entries, w.generation});
        }
    }
    if (tasks.empty()) return 0;

    uint32_t dispatched = 0;
    for (const auto& task : tasks) {
        auto fresh = scan_snapshot(task.root_dir, task.recursive, task.max_entries);
        {
            std::lock_guard lock(mutex_);
            auto it = store_watches_.find(task.id);
            if (it == store_watches_.end() || it->second.generation != task.generation) continue;
            auto& w = it->second;
            w.accum_ms = 0.0f;

            StoreWatchEvent ev{};
            ev.watch_id = w.id;
            ev.key = w.key;
            ev.scope_kind = w.scope_kind;
            ev.ns = w.ns;
            for (const auto& [rel, stamp] : fresh) {
                auto prev = w.snapshot.find(rel);
                if (prev == w.snapshot.end()) {
                    ev.added.push_back(rel);
                } else if (!(prev->second == stamp)) {
                    ev.modified.push_back(rel);
                }
            }
            for (const auto& [rel, _] : w.snapshot) {
                if (!fresh.contains(rel)) {
                    ev.removed.push_back(rel);
                }
            }
            if (ev.added.empty() && ev.modified.empty() && ev.removed.empty()) {
                continue;
            }
            std::sort(ev.added.begin(), ev.added.end());
            std::sort(ev.modified.begin(), ev.modified.end());
            std::sort(ev.removed.begin(), ev.removed.end());
            ev.generation = w.generation + 1;
            ev.total_files = static_cast<uint32_t>(fresh.size());
            ev.scanned_at_ms = now_unix_ms();
            core::OwnerScope scope(w.token);
            if (active_dispatcher()->post([this, alive = alive_, ev = std::move(ev)] {
                    if (alive->load(std::memory_order_acquire)) deliver_store_watch(ev);
                }, w.owner_mod_id)) {
                // Commit the new baseline only after admission. A full queue
                // leaves this diff observable at the next poll.
                ++w.generation;
                w.snapshot = std::move(fresh);
                ++dispatched;
            }
        }
    }
    return dispatched;
}

void PlatformBridgeService::tick_store_watches(float dt) {
    collect_released_requests();
    if (store_watch_count_.load(std::memory_order_relaxed) == 0) return;
    if (!(dt > 0.0f)) return;
    const float dt_ms = std::min(dt * 1000.0f, 5000.0f);
    std::vector<std::pair<uint64_t, std::string>> due_ids;
    {
        std::lock_guard lock(mutex_);
        for (auto& [id, w] : store_watches_) {
            w.accum_ms += dt_ms;
            if (!w.scheduled && w.accum_ms >= static_cast<float>(w.poll_interval_ms)) {
                w.scheduled = true;
                w.accum_ms = 0.0f;
                due_ids.emplace_back(id, w.owner_mod_id);
            }
        }
    }
    for (const auto& [id, owner] : due_ids) {
        auto done = [this, id] {
            std::lock_guard lock(mutex_);
            if (auto it = store_watches_.find(id); it != store_watches_.end()) it->second.scheduled = false;
        };
        if (!enqueue_worker([this, id, done] {
                try { (void)poll_store_watches({}, id); }
                catch (...) { done(); throw; }
                done();
            }, owner)) done();
    }
}

size_t PlatformBridgeService::active_store_watch_count(std::string_view owner_mod_id) const {
    std::lock_guard lock(mutex_);
    if (owner_mod_id.empty() && !core::current_owner()) return store_watches_.size();
    size_t n = 0;
    for (const auto& [_, w] : store_watches_) {
        if ((owner_mod_id.empty() || w.owner_mod_id == owner_mod_id) &&
            (!core::current_owner() || core::same_owner(w.token))) ++n;
    }
    return n;
}

} // namespace ark::runtime
