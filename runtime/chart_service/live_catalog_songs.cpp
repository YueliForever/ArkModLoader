#include "chart_service/live_catalog_internal.hpp"

#include <algorithm>
#include <cstring>
#include <sstream>

#include "chart_service/catalog_port.hpp"
#include "chart_service/live_catalog_json.hpp"
#include "cocos312/game_string.hpp"
#include "game/targets.hpp"
#include "sandbox_service/isolation_port.hpp"

namespace ark::runtime {
namespace {

using bindings::CatalogTreeAdapter;
using bindings::GameStdStringBridge;
using bindings::HostPointerVector;
using bindings::HostStringPtrPair;
using bindings::ScopedGameString;
using live_catalog_detail::effective_declared_mask;
using live_catalog_detail::kMaxSessionSongs;
using live_catalog_detail::ScopedListOverride;

constexpr uint64_t kIndexMemoryBudget = 128ull * 1024ull * 1024ull;
constexpr size_t kMaxLiveSongs = 32768;

void sync_live_bg_to_catalog(ICatalogPort* catalog, const LiveSongSpec& spec) {
    if (!catalog) return;
    std::string base_key;
    if (!spec.background_filename.empty()) {
        base_key = "custombg_" + spec.song_id + "_" + spec.revision;
    }
    std::unordered_map<int32_t, std::string> diff_keys;
    for (const auto& [rc, fname] : spec.background_files) {
        if (rc >= 0 && rc <= 4 && !fname.empty()) {
            diff_keys[rc] = "custombg_" + spec.song_id + "_" + spec.revision + "_d" + std::to_string(rc);
        }
    }
    catalog->set_live_bg_override(spec.song_id, base_key, std::move(diff_keys));
}

} // namespace

bool LiveCatalogService::hot_register_song(const LiveSongSpec& spec, std::string* out_error) {
    return run_on_gl_thread([this, spec](std::string* err) {
        return hot_register_song_gl(spec, err);
    }, out_error);
}

bool LiveCatalogService::hot_update_song(const LiveSongUpdateSpec& patch, std::string* out_error) {
    return run_on_gl_thread([this, patch](std::string* err) {
        return hot_update_song_gl(patch, err);
    }, out_error);
}

BatchCatalogResult LiveCatalogService::hot_register_songs(const std::vector<LiveSongSpec>& specs) {
    BatchCatalogResult out;
    if (specs.empty()) return out;
    std::string gl_err;
    const bool ran = run_on_gl_thread([this, &specs, &out](std::string*) {
        out = hot_register_songs_gl(specs);
        return true;
    }, &gl_err);
    if (!ran) {
        for (const auto& s : specs) {
            out.failed.emplace_back(s.song_id, gl_err.empty() ? "GL thread dispatch failed" : gl_err);
        }
    }
    return out;
}

bool LiveCatalogService::hot_register_song_gl(const LiveSongSpec& spec, std::string* out_error) {
    const auto res = hot_register_songs_gl(std::vector<LiveSongSpec>{spec});
    if (!res.succeeded_ids.empty()) return true;
    if (out_error) {
        *out_error = !res.failed.empty() ? res.failed.front().second : "Failed to hot-register song";
    }
    return false;
}

BatchCatalogResult LiveCatalogService::hot_register_songs_gl(const std::vector<LiveSongSpec>& specs,
                                                             bool restoring) {
    BatchCatalogResult result;
    if (specs.empty()) return result;

    std::vector<LiveSongSpec> validated;
    validated.reserve(specs.size());
    std::set<std::string> seen_in_batch;
    std::set<std::string> pending;
    if (!restoring) {
        std::lock_guard lock(data_mutex_);
        for (const auto& item : restore_queue_) pending.insert(item.spec.song_id);
    }

    for (const auto& raw_spec : specs) {
        if (raw_spec.song_id.empty() || !is_valid_custom_song_id(raw_spec.song_id)) {
            result.failed.emplace_back(raw_spec.song_id, "Invalid song_id");
            continue;
        }
        if (raw_spec.pack_id.empty() || raw_spec.song_json.empty()) {
            result.failed.emplace_back(raw_spec.song_id, "pack_id and song_json are required");
            continue;
        }
        if (raw_spec.rating_class < 0 || raw_spec.rating_class > 4) {
            result.failed.emplace_back(raw_spec.song_id, "rating_class must be 0..4");
            continue;
        }
        if (!seen_in_batch.insert(raw_spec.song_id).second) {
            result.failed.emplace_back(raw_spec.song_id, "Duplicate song_id in registration batch");
            continue;
        }
        if (pending.contains(raw_spec.song_id)) {
            result.failed.emplace_back(raw_spec.song_id, "Song is already pending materialization");
            continue;
        }
        /* Strict compliance guard: NEVER register or override an official song ID! */
        if (is_official_song_id(raw_spec.song_id)) {
            result.failed.emplace_back(
                raw_spec.song_id, "Refused: song_id '" + raw_spec.song_id + "' belongs to the official catalog");
            continue;
        }
        if (restoring) {
            if (raw_spec.activation && !raw_spec.activation->active()) {
                result.failed.emplace_back(raw_spec.song_id, "Retired catalogue owner");
                continue;
            }
            // Restore the exact approved revision. Do not execute parser hooks a second time.
            validated.push_back(raw_spec);
            continue;
        }
        std::string working_json = raw_spec.song_json;
        std::string parse_err;
        if (!run_parser_ext_json("song", "live_register", raw_spec.song_id, raw_spec.owner_mod_id,
                                 working_json, &parse_err)) {
            result.failed.emplace_back(raw_spec.song_id, parse_err);
            continue;
        }
        std::string norm_err;
        auto normalized = normalize_live_song_json(working_json, raw_spec.song_id, raw_spec.pack_id, &norm_err);
        if (!normalized) {
            result.failed.emplace_back(raw_spec.song_id, norm_err);
            continue;
        }
        if (!track_owner(raw_spec.owner_mod_id)) {
            result.failed.emplace_back(raw_spec.song_id, "Invalid catalogue owner");
            continue;
        }
        LiveSongSpec safe_spec = raw_spec;
        if (core::current_owner()) safe_spec.activation = core::current_owner();
        safe_spec.song_json = std::move(*normalized);
        validated.push_back(std::move(safe_spec));
    }
    if (validated.empty()) return result;

    const bool in_tx = live_catalog_detail::ScopedLiveParserFlags::tls_in_transaction();
    void* list = current_native_catalogue();
    if (!hooks_installed_ || !file_utils_hooked_) {
        /* Host simulation mode */
        struct HostPrep {
            LiveSongSpec spec;
            std::string digest;
        };
        std::vector<HostPrep> host_ready;
        host_ready.reserve(validated.size());
        {
            std::lock_guard lock(data_mutex_);
            size_t projected = active_songs_.size();
            for (const auto& spec : validated) {
                const std::string digest = compute_song_content_digest(spec);
                if (auto ait = active_songs_.find(spec.song_id); ait != active_songs_.end() && ait->second) {
                    const auto& existing = *ait->second;
                    const bool same_provider =
                        (!core::current_owner() || core::same_owner(existing.spec.activation)) &&
                        (existing.spec.owner_mod_id == spec.owner_mod_id);
                    if (same_provider && !spec.revision.empty() && spec.revision == existing.spec.revision) {
                        const std::string ex_digest = existing.content_digest.empty()
                                                          ? compute_song_content_digest(existing.spec)
                                                          : existing.content_digest;
                        if (digest == ex_digest) {
                            result.succeeded_ids.push_back(spec.song_id);
                            result.idempotent_ids.push_back(spec.song_id);
                            continue;
                        }
                        result.failed.emplace_back(
                            spec.song_id,
                            "Same revision '" + spec.revision + "' with different content for song '" + spec.song_id + "'");
                        continue;
                    }
                    result.failed.emplace_back(spec.song_id, "Song '" + spec.song_id + "' is already hot-registered");
                    continue;
                }
                if (projected >= kMaxSessionSongs) {
                    result.failed.emplace_back(spec.song_id, "Session custom song limit reached");
                    continue;
                }
                ++projected;
                host_ready.push_back(HostPrep{spec, digest});
            }
        }
        std::vector<bool> prot_ok(host_ready.size(), true);
        if (online_isolator_ && !host_ready.empty()) {
            std::vector<std::pair<std::string, bool>> batch_prot;
            batch_prot.reserve(host_ready.size());
            for (const auto& h : host_ready) batch_prot.emplace_back(h.spec.song_id, h.spec.keep_local_scores);
            prot_ok = online_isolator_->register_protected_songs_batch(batch_prot);
        }
        std::vector<LiveSongSpec> mounted_specs;
        mounted_specs.reserve(host_ready.size());
        std::map<std::string, std::string> asset_revs;
        uint64_t committed_rev = 0;
        {
            std::lock_guard lock(data_mutex_);
            for (size_t i = 0; i < host_ready.size(); ++i) {
                const auto& spec = host_ready[i].spec;
                if (!prot_ok[i]) {
                    result.failed.emplace_back(spec.song_id, "Cannot protect custom song scores");
                    continue;
                }
                if (active_songs_.count(spec.song_id)) {
                    result.failed.emplace_back(spec.song_id, "Song '" + spec.song_id + "' is already hot-registered");
                    continue;
                }
                auto entry = std::make_shared<RetainedSong>();
                entry->spec = spec;
                entry->active = true;
                entry->asset_epoch = next_asset_epoch_++;
                entry->content_digest = host_ready[i].digest;
                entry->assets = inspect_song_assets(spec, !spec.directory.empty());
                entry->native_state = CatalogNativeApplyState::Pending;
                entry->native_diagnostic = "native_pending";
                active_songs_[spec.song_id] = entry;
                mounted_specs.push_back(spec);
                result.succeeded_ids.push_back(spec.song_id);
                result.native_pending_ids.push_back(spec.song_id);
            }
            if (!mounted_specs.empty()) {
                ++index_swaps_;
                committed_rev = in_tx ? catalog_revision_locked() : bump_revision_locked();
                result.index_swaps = 1;
                result.catalog_revision = committed_rev;
                for (const auto& spec : mounted_specs) {
                    if (auto it = active_songs_.find(spec.song_id); it != active_songs_.end() && it->second) {
                        it->second->catalog_revision = committed_rev;
                    }
                    asset_revs[spec.song_id] = spec.revision.empty()
                                                   ? ("r" + std::to_string(committed_rev))
                                                   : spec.revision;
                }
            } else {
                result.catalog_revision = revision_;
            }
        }
        if (catalog_ && !in_tx && !mounted_specs.empty()) catalog_->begin_live_batch();
        std::vector<std::string> affected_packs;
        for (const auto& spec : mounted_specs) {
            mount_song_vfs(spec);
            if (catalog_) {
                catalog_->upsert_live_record(CatalogRecordKind::Song, spec.song_id, spec.song_json, spec.owner_mod_id);
                sync_live_bg_to_catalog(catalog_, spec);
            }
            if (parser_ext_ && !live_catalog_detail::ScopedLiveParserFlags::tls_skip_notify()) {
                (void)parser_ext_->notify_object_published(
                    "song", spec.song_id, spec.song_json, committed_rev, spec.owner_mod_id);
            }
            if (std::find(affected_packs.begin(), affected_packs.end(), spec.pack_id) == affected_packs.end()) {
                affected_packs.push_back(spec.pack_id);
            }
        }
        if (catalog_ && !in_tx && !mounted_specs.empty()) catalog_->end_live_batch(committed_rev);
        if (!mounted_specs.empty()) {
            std::vector<std::string> changed_ids;
            changed_ids.reserve(mounted_specs.size());
            for (const auto& s : mounted_specs) changed_ids.push_back(s.song_id);
            notify_catalog_changed(CatalogInvalidation{
                .revision = committed_rev,
                .song_ids = std::move(changed_ids),
                .pack_ids = std::move(affected_packs),
                .song_asset_revisions = std::move(asset_revs),
                .metadata = true,
                .covers = false,
                .assets = true,
                .song_select = true,
            });
        }
        return result;
    }

    const auto& b = bindings_.get();
    const auto& lc = b.live_catalog;
    size_t current_count = 0;
    const bool native_ready = list != nullptr &&
        CatalogTreeAdapter::safe_vector_size(CatalogTreeAdapter::songs_order(list, b), kMaxLiveSongs, &current_count) &&
        current_count > 0;
    if (!native_ready) {
        // Publishing the local overlay commits this operation. Later native
        // materialization has its own outcome, never another registration attempt.
        auto* dispatcher = main_thread_.load(std::memory_order_acquire);
        auto batch = dispatcher && !restoring
            ? std::make_shared<live_catalog_detail::Materialization>(
                  *dispatcher, validated.front().owner_mod_id, dispatcher_owner_)
            : nullptr;
        if (!batch || !batch->request) {
            for (const auto& s : validated) {
                result.failed.emplace_back(s.song_id, restoring ? "Native catalogue no longer ready"
                                                              : "Catalogue request unavailable");
            }
            return result;
        }

        // Recheck after user parser extensions. An inner call can claim a previously free ID.
        {
            std::lock_guard lock(data_mutex_);
            pending.clear();
            for (const auto& item : restore_queue_) pending.insert(item.spec.song_id);
            size_t projected = pending.size() + active_songs_.size();
            std::erase_if(validated, [&](const LiveSongSpec& song) {
                if (active_songs_.contains(song.song_id) || pending.contains(song.song_id)) {
                    result.failed.emplace_back(song.song_id, "Song is already registered or pending");
                } else if (projected >= kMaxSessionSongs) {
                    result.failed.emplace_back(song.song_id, "Session custom song limit reached");
                } else {
                    ++projected;
                    return false;
                }
                return true;
            });
        }
        if (validated.empty() || !batch->request.commit()) {
            for (const auto& s : validated) result.failed.emplace_back(s.song_id, "Catalogue request expired");
            batch->request.cancel();
            batch->request.release();
            return result;
        }
        std::vector<bool> protected_scores(validated.size(), true);
        if (online_isolator_) {
            std::vector<std::pair<std::string, bool>> batch_prot;
            batch_prot.reserve(validated.size());
            for (const auto& s : validated) batch_prot.emplace_back(s.song_id, s.keep_local_scores);
            protected_scores = online_isolator_->register_protected_songs_batch(batch_prot);
        }
        std::vector<LiveSongSpec> to_queue;
        std::map<std::string, std::string> asset_revs;
        uint64_t rev = 0;
        {
            std::lock_guard lock(data_mutex_);
            for (size_t i = 0; i < validated.size(); ++i) {
                auto& s = validated[i];
                if (i >= protected_scores.size() || !protected_scores[i]) {
                    result.failed.emplace_back(s.song_id, "Cannot protect custom song scores");
                    continue;
                }
                PendingSong ps;
                ps.spec = s;
                ps.asset_epoch = next_asset_epoch_++;
                ps.content_digest = compute_song_content_digest(s);
                ps.assets = inspect_song_assets(s, !s.directory.empty());
                ps.batch = batch;
                restore_queue_.push_back(std::move(ps));
                result.succeeded_ids.push_back(s.song_id);
                result.native_pending_ids.push_back(s.song_id);
                to_queue.push_back(std::move(s));
            }
            if (!to_queue.empty()) {
                rev = in_tx ? catalog_revision_locked() : bump_revision_locked();
                result.catalog_revision = rev;
                for (size_t idx = restore_queue_.size() - to_queue.size(); idx < restore_queue_.size(); ++idx) {
                    restore_queue_[idx].catalog_revision = rev;
                    const auto& sp = restore_queue_[idx].spec;
                    asset_revs[sp.song_id] = sp.revision.empty() ? ("r" + std::to_string(rev)) : sp.revision;
                }
            }
        }
        if (to_queue.empty()) {
            batch->request.finish(RequestPhase::Failed, "Cannot protect custom song scores");
            return result;
        }
        batch->remaining = to_queue.size();
        result.request_id = batch->request.id();
        batch->request.await_confirmation();
        if (catalog_ && !in_tx) catalog_->begin_live_batch();
        std::vector<std::string> affected_packs;
        for (const auto& s : to_queue) {
            mount_song_vfs(s);
            if (catalog_) {
                catalog_->upsert_live_record(CatalogRecordKind::Song, s.song_id, s.song_json, s.owner_mod_id);
                sync_live_bg_to_catalog(catalog_, s);
            }
            if (std::find(affected_packs.begin(), affected_packs.end(), s.pack_id) == affected_packs.end()) {
                affected_packs.push_back(s.pack_id);
            }
        }
        if (catalog_ && !in_tx) catalog_->end_live_batch(rev);
        notify_catalog_changed(CatalogInvalidation{
            .revision = rev,
            .song_ids = result.succeeded_ids,
            .pack_ids = std::move(affected_packs),
            .song_asset_revisions = std::move(asset_revs),
            .metadata = true,
            .covers = false,
            .assets = true,
            .song_select = false,
        });
        log(ARK_LOG_INFO, "Deferred " + std::to_string(to_queue.size()) +
                              " custom song(s) until native SongDatabase finishes loading");
        return result;
    }

    auto& songs_order = CatalogTreeAdapter::songs_order(list, b);
    auto& songs_by_id = CatalogTreeAdapter::songs_by_id(list, b);

    struct ReadySpec {
        LiveSongSpec spec;
        void* pack_ptr = nullptr;
    };
    std::vector<ReadySpec> ready;
    ready.reserve(validated.size());
    std::map<std::string, void*> pack_ptrs;

    for (auto& spec : validated) {
        bool corrupt = false;
        if (CatalogTreeAdapter::rbtree_find_string(songs_by_id, spec.song_id, &corrupt) != nullptr || corrupt) {
            result.failed.emplace_back(spec.song_id, "Song '" + spec.song_id + "' already exists in live SongDatabase");
            continue;
        }
        void* pack_ptr = nullptr;
        auto pit = pack_ptrs.find(spec.pack_id);
        if (pit != pack_ptrs.end()) {
            pack_ptr = pit->second;
        } else {
            std::string pack_err;
            pack_ptr = ensure_registered_pack_in_native_gl(spec.pack_id, list, &pack_err);
            if (!pack_ptr) {
                result.failed.emplace_back(
                    spec.song_id,
                    !pack_err.empty()
                        ? pack_err
                        : ("Target pack '" + spec.pack_id + "' is not registered in live PackList"));
                continue;
            }
            pack_ptrs[spec.pack_id] = pack_ptr;
        }
        ready.push_back(ReadySpec{std::move(spec), pack_ptr});
    }
    if (ready.empty()) return result;

    struct ParsedItem {
        LiveSongSpec spec;
        void* pack_ptr = nullptr;
        void* native_song = nullptr;
        bool was_favorite = false;
    };
    std::vector<ParsedItem> parsed_items;
    parsed_items.reserve(ready.size());
    std::vector<std::unique_ptr<TempCatalogue>> batch_catalogues;

    auto run_native_parse = [&](const std::vector<const ReadySpec*>& chunk,
                                std::unique_ptr<TempCatalogue>& out_temp,
                                std::map<std::string, std::pair<void*, bool>>& out_by_id) -> bool {
        out_temp = std::make_unique<TempCatalogue>();
        reinterpret_cast<void (*)(void*)>(native_helpers_.catalogue_ctor)(out_temp->bytes);
        std::set<std::string> inserted_packs;
        for (const auto* item : chunk) {
            if (!inserted_packs.insert(item->spec.pack_id).second) continue;
            HostStringPtrPair pack_pair(item->spec.pack_id, item->pack_ptr);
            reinterpret_cast<void* (*)(void*, const void*, const void*)>(
                native_helpers_.pack_id_insert)(
                &CatalogTreeAdapter::packs_by_id(out_temp->bytes, b), &pack_pair, &pack_pair);
        }

        std::string doc = "{\"songs\":[";
        for (size_t i = 0; i < chunk.size(); ++i) {
            if (i > 0) doc.push_back(',');
            doc += chunk[i]->spec.song_json;
        }
        doc += "]}";

        {
            ScopedListOverride override_doc(temp_songlist_override(), doc);
            reinterpret_cast<void (*)(void*)>(native_helpers_.song_parser)(out_temp->bytes);
        }

        const auto& parsed_vec = CatalogTreeAdapter::songs_order(out_temp->bytes, b);
        size_t parsed_n = 0;
        if (!CatalogTreeAdapter::safe_vector_size(parsed_vec, chunk.size() + 16, &parsed_n) || parsed_n == 0) {
            return false;
        }
        const auto& fav_tree = CatalogTreeAdapter::favorites_by_id(out_temp->bytes, b);
        for (size_t i = 0; i < parsed_n; ++i) {
            void* song = parsed_vec.begin[i];
            if (!song) continue;
            std::string sid;
            if (!CatalogTreeAdapter::read_host_string(bindings::SongView(song, b).id_ptr(), &sid)) continue;
            bool fav = false;
            if (void* fav_node = CatalogTreeAdapter::rbtree_find_string(fav_tree, sid)) {
                fav = (CatalogTreeAdapter::rbtree_node_ptr_value(fav_node) == song);
            }
            out_by_id[sid] = {song, fav};
        }
        return out_by_id.size() == chunk.size();
    };

    /* 1. Try one batched TempCatalogue parse first (O(1) TempCatalogue); fall back per-song if count mismatches */
    {
        std::vector<const ReadySpec*> all_ptrs;
        all_ptrs.reserve(ready.size());
        for (const auto& item : ready) all_ptrs.push_back(&item);

        std::unique_ptr<TempCatalogue> batch_temp;
        std::map<std::string, std::pair<void*, bool>> parsed_map;
        bool batch_ok = run_native_parse(all_ptrs, batch_temp, parsed_map);
        if (batch_ok) {
            for (const auto& item : ready) {
                auto it = parsed_map.find(item.spec.song_id);
                if (it == parsed_map.end() || !it->second.first ||
                    bindings::SongView(it->second.first, b).pack().raw() != item.pack_ptr) {
                    batch_ok = false;
                    break;
                }
            }
        }

        if (batch_ok) {
            batch_catalogues.push_back(std::move(batch_temp));
            for (auto& item : ready) {
                auto it = parsed_map.find(item.spec.song_id);
                parsed_items.push_back(ParsedItem{std::move(item.spec), item.pack_ptr,
                                                  it->second.first, it->second.second});
            }
        } else {
            /* Per-song fallback isolates any single malformed entry without failing the whole batch */
            for (auto& item : ready) {
                std::unique_ptr<TempCatalogue> single_temp;
                std::map<std::string, std::pair<void*, bool>> single_map;
                std::vector<const ReadySpec*> one{&item};
                if (!run_native_parse(one, single_temp, single_map)) {
                    result.failed.emplace_back(item.spec.song_id,
                                               "Native song parser did not produce a valid Song object");
                    continue;
                }
                auto it = single_map.find(item.spec.song_id);
                if (it == single_map.end() || !it->second.first ||
                    bindings::SongView(it->second.first, b).pack().raw() != item.pack_ptr) {
                    result.failed.emplace_back(item.spec.song_id,
                                               "Parsed Song id/pack mismatch with registration spec");
                    continue;
                }
                batch_catalogues.push_back(std::move(single_temp));
                parsed_items.push_back(ParsedItem{std::move(item.spec), item.pack_ptr,
                                                  it->second.first, it->second.second});
            }
        }
    }
    if (parsed_items.empty()) return result;

    /* 2 & 3. Populate UnlockCondition objects and custom background keys on every parsed Song* */
    for (auto& item : parsed_items) {
        const bindings::SongView sview(item.native_song, b);
        const auto& spec = item.spec;
        const int32_t song_idx = sview.idx();
        const uint32_t decl_mask = effective_declared_mask(spec);
        for (uint32_t rc = 0; rc < 5; ++rc) {
            if ((decl_mask & (1u << rc)) == 0) continue;
            const auto diff = sview.difficulty_at(rc);
            if (!sview.has_difficulty(rc) || !diff) continue;
            if (!diff.unlock_ptr()) {
                void* unlock = host_operator_new_ ? host_operator_new_(lc.unlock_object_size)
                                                  : ::operator new(lc.unlock_object_size);
                std::memset(unlock, 0, lc.unlock_object_size);
                ScopedGameString unlock_key(spec.song_id + "|" + std::to_string(rc));
                ScopedGameString unlock_song_id(spec.song_id);
                HostPointerVector empty_vec{};
                reinterpret_cast<void (*)(void*, uint32_t, const void*, const void*, int32_t, const void*)>(
                    native_helpers_.unlock_ctor)(
                    unlock, static_cast<uint32_t>(song_idx), &unlock_key.value, &unlock_song_id.value,
                    static_cast<int32_t>(rc), &empty_vec);
                diff.set_unlock_ptr(unlock);
            }
        }

        if (!spec.background_filename.empty() || !spec.background_files.empty()) {
            auto set_bg_field = [&](bindings::GameStdString* gs, const std::string& key) {
                GameStdStringBridge::destroy(gs);
                GameStdStringBridge::init_from_view(gs, key);
            };
            if (!spec.background_filename.empty()) {
                std::string orig_bg;
                (void)CatalogTreeAdapter::read_host_string(sview.bg_ptr(), &orig_bg);
                const std::string key = "custombg_" + spec.song_id + "_" + spec.revision;
                set_bg_field(sview.bg_ptr(), key);
                std::string inv;
                if (CatalogTreeAdapter::read_host_string(sview.bg_inverse_ptr(), &inv) && !inv.empty() &&
                    (inv.starts_with("custombg_" + spec.song_id) || (!orig_bg.empty() && inv == orig_bg))) {
                    set_bg_field(sview.bg_inverse_ptr(), key);
                }
            }
            for (uint32_t rc = 0; rc < 5; ++rc) {
                if (!sview.has_difficulty(rc)) continue;
                if (const auto diff = sview.difficulty_at(rc)) {
                    std::string orig_dbg;
                    (void)CatalogTreeAdapter::read_host_string(diff.bg_ptr(), &orig_dbg);
                    std::string dkey;
                    if (spec.background_files.count(static_cast<int32_t>(rc)) != 0) {
                        dkey = "custombg_" + spec.song_id + "_" + spec.revision + "_d" + std::to_string(rc);
                    } else if (!spec.background_filename.empty()) {
                        dkey = "custombg_" + spec.song_id + "_" + spec.revision;
                    }
                    if (!dkey.empty()) {
                        set_bg_field(diff.bg_ptr(), dkey);
                        std::string dinv;
                        if (CatalogTreeAdapter::read_host_string(diff.bg_inverse_ptr(), &dinv) && !dinv.empty() &&
                            (dinv.starts_with("custombg_" + spec.song_id) ||
                             (!orig_dbg.empty() && dinv == orig_dbg))) {
                            set_bg_field(diff.bg_inverse_ptr(), dkey);
                        }
                    }
                }
            }
        }
    }

    /* Register score isolation protection in ONE batch write before committing to live SongDatabase */
    std::vector<ParsedItem> protected_items;
    protected_items.reserve(parsed_items.size());
    if (online_isolator_) {
        std::vector<std::pair<std::string, bool>> batch_prot;
        batch_prot.reserve(parsed_items.size());
        for (const auto& item : parsed_items) {
            batch_prot.emplace_back(item.spec.song_id, item.spec.keep_local_scores);
        }
        const auto prot_ok = online_isolator_->register_protected_songs_batch(batch_prot);
        for (size_t i = 0; i < parsed_items.size(); ++i) {
            if (!prot_ok[i]) {
                result.failed.emplace_back(parsed_items[i].spec.song_id, "Cannot protect custom song scores");
                continue;
            }
            protected_items.push_back(std::move(parsed_items[i]));
        }
    } else {
        protected_items = std::move(parsed_items);
    }
    if (protected_items.empty()) return result;

    /* 4. Build ONE replacement Indices (order + songs_by_id + songs_by_idx) for the entire batch */
    std::vector<void*> all_songs(songs_order.begin, songs_order.end);
    all_songs.reserve(all_songs.size() + protected_items.size());
    for (const auto& item : protected_items) {
        all_songs.push_back(item.native_song);
    }
    if (all_songs.size() > kMaxLiveSongs) {
        for (const auto& item : protected_items) {
            result.failed.emplace_back(item.spec.song_id, "SongDatabase capacity exceeded");
        }
        return result;
    }

    const uint64_t approx_bytes = static_cast<uint64_t>(all_songs.size()) * (64 + 48 + 8 + 128) + sizeof(RetiredIndices);
    {
        std::lock_guard lock(data_mutex_);
        if (approx_bytes > kIndexMemoryBudget || retired_index_bytes_ > kIndexMemoryBudget - approx_bytes) {
            CatalogReclaimReport rep;
            reclaim_retired_indices_locked(rep, /*force_when_unpinned=*/true);
        }
        if (approx_bytes > kIndexMemoryBudget || retired_index_bytes_ > kIndexMemoryBudget - approx_bytes) {
            for (const auto& item : protected_items) {
                result.failed.emplace_back(item.spec.song_id, "Retired index memory budget exhausted; restart required");
            }
            return result;
        }
    }

    auto fresh = std::unique_ptr<LiveCatalogService::RetiredIndices, LiveCatalogService::RetiredIndicesDeleter>(new RetiredIndices());
    fresh->approx_bytes = approx_bytes;
    std::string build_err;
    if (!CatalogTreeAdapter::build_song_indices(
            all_songs,
            b,
            host_operator_new_,
            reinterpret_cast<CatalogTreeAdapter::PairInsertFn>(native_helpers_.song_id_insert),
            reinterpret_cast<CatalogTreeAdapter::RbTreeBalanceFn>(native_helpers_.rb_tree_balance),
            /*reject_corrupt_or_duplicate=*/true,
            fresh->indices,
            &build_err)) {
        for (const auto& item : protected_items) {
            result.failed.emplace_back(item.spec.song_id, build_err);
        }
        return result;
    }

    /* 5. Commit retained records + ONE atomic index swap retiring old buffers */
    uint64_t committed_rev = 0;
    std::map<std::string, std::string> asset_revs;
    {
        std::lock_guard lock(data_mutex_);
        committed_rev = in_tx ? catalog_revision_locked() : bump_revision_locked();
        for (auto& temp : batch_catalogues) {
            retained_catalogues_.push_back(std::move(temp));
        }
        for (const auto& item : protected_items) {
            auto retained_song = std::make_shared<RetainedSong>();
            retained_song->spec = item.spec;
            retained_song->native_song = item.native_song;
            retained_song->native_catalogue = list;
            retained_song->active = true;
            retained_song->was_favorite = item.was_favorite;
            retained_song->catalog_revision = committed_rev;
            retained_song->asset_epoch = next_asset_epoch_++;
            retained_song->content_digest = compute_song_content_digest(item.spec);
            retained_song->assets = inspect_song_assets(item.spec, !item.spec.directory.empty());
            retained_song->native_state = CatalogNativeApplyState::Applied;
            retained_song->native_diagnostic = "native_applied";
            retained_songs_by_ptr_[item.native_song] = retained_song;
            const bindings::SongView sview(item.native_song, b);
            for (uint32_t rc = 0; rc < 5; ++rc) {
                if (void* diff = sview.difficulty_at(rc).raw()) {
                    retained_diff_ptrs_.insert(diff);
                }
            }
            active_songs_[item.spec.song_id] = retained_song;
            result.succeeded_ids.push_back(item.spec.song_id);
            result.native_applied_ids.push_back(item.spec.song_id);
            asset_revs[item.spec.song_id] = item.spec.revision.empty()
                                                ? ("r" + std::to_string(committed_rev))
                                                : item.spec.revision;
        }
        refresh_custom_entry_flags_locked();

        auto old = std::unique_ptr<LiveCatalogService::RetiredIndices, LiveCatalogService::RetiredIndicesDeleter>(new RetiredIndices());
        old->approx_bytes = fresh->approx_bytes;
        old->retired_at_revision = committed_rev;
        old->retired_at_frame = frame_counter_.load(std::memory_order_relaxed);
        old->has_native_trees = true;
        CatalogTreeAdapter::swap_song_indices(list, b, fresh->indices, old->indices);

        retired_index_bytes_ += old->approx_bytes;
        retired_indices_.push_back(std::move(old));
        ++index_swaps_;
        result.index_swaps = 1;
        result.catalog_revision = committed_rev;
    }

    if (catalog_ && !in_tx) catalog_->begin_live_batch();
    std::vector<std::string> affected_packs;
    for (const auto& item : protected_items) {
        mount_song_vfs(item.spec);
        if (catalog_) {
            catalog_->upsert_live_record(CatalogRecordKind::Song, item.spec.song_id,
                                         item.spec.song_json, item.spec.owner_mod_id);
            sync_live_bg_to_catalog(catalog_, item.spec);
        }
        if (parser_ext_ && !live_catalog_detail::ScopedLiveParserFlags::tls_skip_notify()) {
            (void)parser_ext_->notify_object_published(
                "song", item.spec.song_id, item.spec.song_json, committed_rev, item.spec.owner_mod_id);
        }
        if (std::find(affected_packs.begin(), affected_packs.end(), item.spec.pack_id) == affected_packs.end()) {
            affected_packs.push_back(item.spec.pack_id);
        }
        if (item.was_favorite) {
            ScopedGameString sid_gs(item.spec.song_id);
            reinterpret_cast<void (*)(void*, const void*)>(
                native_helpers_.favorite_add)(list, &sid_gs.value);
        }
    }
    if (catalog_ && !in_tx) catalog_->end_live_batch(committed_rev);

    notify_catalog_changed(CatalogInvalidation{
        .revision = committed_rev,
        .song_ids = result.succeeded_ids,
        .pack_ids = std::move(affected_packs),
        .song_asset_revisions = std::move(asset_revs),
        .metadata = true,
        .covers = false,
        .assets = true,
        .song_select = true,
    });
    (void)refresh_song_list_gl();
    {
        std::ostringstream oss;
        if (protected_items.size() == 1) {
            const auto& one = protected_items.front();
            oss << "Hot-registered live Song '" << one.spec.song_id << "' into pack '" << one.spec.pack_id
                << "' (song=" << one.native_song << " pack=" << one.pack_ptr << " rc=" << one.spec.rating_class
                << " total_songs=" << all_songs.size() << ")";
        } else {
            oss << "Hot-registered batch of " << protected_items.size()
                << " live Songs in 1 index swap (total_songs=" << all_songs.size() << ")";
        }
        log(ARK_LOG_INFO, oss.str());
    }
    return result;
}

bool LiveCatalogService::hot_update_song_gl(const LiveSongUpdateSpec& patch, std::string* out_error) {
    if (patch.song_id.empty() || !is_valid_custom_song_id(patch.song_id)) {
        if (out_error) *out_error = "Invalid song_id";
        return false;
    }
    if (is_official_song_id(patch.song_id)) {
        if (out_error) *out_error = "Refused: cannot update an official song";
        return false;
    }

    std::shared_ptr<RetainedSong> old_rec;
    LiveSongSpec updated;
    std::string old_pack_id;
    bool pack_changed = false;
    {
        std::lock_guard lock(data_mutex_);
        auto sit = active_songs_.find(patch.song_id);
        if (sit == active_songs_.end() || !sit->second) {
            if (out_error) *out_error = "Song '" + patch.song_id + "' is not hot-registered";
            return false;
        }
        old_rec = sit->second;
        if (core::current_owner() && !core::same_owner(old_rec->spec.activation)) {
            if (out_error) *out_error = "Song belongs to another activation";
            return false;
        }
        if (!patch.owner_mod_id.empty() && !old_rec->spec.owner_mod_id.empty() &&
            old_rec->spec.owner_mod_id != patch.owner_mod_id) {
            if (out_error) *out_error = "Refused: song '" + patch.song_id + "' is owned by another mod";
            return false;
        }
        updated = old_rec->spec;
        old_pack_id = old_rec->spec.pack_id;
        if (patch.pack_id && *patch.pack_id != updated.pack_id) {
            pack_changed = true;
            if (patch.pack_id->empty() || is_reserved_official_pack_id(*patch.pack_id)) {
                if (out_error) *out_error = "Refused: target pack must be a non-official custom pack";
                return false;
            }
            if (registered_packs_.find(*patch.pack_id) == registered_packs_.end()) {
                if (out_error) *out_error = "Target custom pack '" + *patch.pack_id + "' is not hot-registered";
                return false;
            }
            updated.pack_id = *patch.pack_id;
        }
    }

    if (patch.directory) updated.directory = *patch.directory;
    if (patch.aff_filename) updated.aff_filename = *patch.aff_filename;
    if (patch.jacket_filename) updated.jacket_filename = *patch.jacket_filename;
    if (patch.small_jacket_filename) updated.small_jacket_filename = *patch.small_jacket_filename;
    if (patch.audio_filename) updated.audio_filename = *patch.audio_filename;
    if (patch.preview_audio_filename) updated.preview_audio_filename = *patch.preview_audio_filename;
    if (patch.background_filename) updated.background_filename = *patch.background_filename;
    if (patch.aff_files) updated.aff_files = *patch.aff_files;
    if (patch.jacket_files) updated.jacket_files = *patch.jacket_files;
    if (patch.small_jacket_files) updated.small_jacket_files = *patch.small_jacket_files;
    if (patch.audio_files) updated.audio_files = *patch.audio_files;
    if (patch.background_files) updated.background_files = *patch.background_files;
    if (patch.revision) updated.revision = *patch.revision;
    if (patch.rating_class) updated.rating_class = *patch.rating_class;
    if (patch.declared_class_mask) updated.declared_class_mask = *patch.declared_class_mask;
    if (patch.keep_local_scores) updated.keep_local_scores = *patch.keep_local_scores;

    if (updated.rating_class < 0 || updated.rating_class > 4) {
        if (out_error) *out_error = "rating_class must be 0..4";
        return false;
    }

    if (patch.song_json && !patch.song_json->empty()) {
        std::string working_json = *patch.song_json;
        if (!run_parser_ext_json("song", "live_update", updated.song_id, updated.owner_mod_id,
                                 working_json, out_error)) {
            return false;
        }
        auto normalized = normalize_live_song_json(working_json, updated.song_id, updated.pack_id, out_error);
        if (!normalized) return false;
        updated.song_json = std::move(*normalized);
    } else if (pack_changed) {
        auto rewritten = rewrite_live_song_pack_json(updated.song_json, updated.song_id, updated.pack_id, out_error);
        if (!rewritten) return false;
        updated.song_json = std::move(*rewritten);
    }

    const bool in_tx = live_catalog_detail::ScopedLiveParserFlags::tls_in_transaction();
    const std::string new_digest = compute_song_content_digest(updated);
    const std::string old_digest = old_rec->content_digest.empty()
                                       ? compute_song_content_digest(old_rec->spec)
                                       : old_rec->content_digest;
    if (!in_tx && patch.revision.has_value() && !patch.revision->empty() &&
        *patch.revision == old_rec->spec.revision) {
        if (new_digest != old_digest) {
            if (out_error) {
                *out_error = "Same revision '" + *patch.revision +
                             "' with different content for song '" + updated.song_id + "'";
            }
            return false;
        }
        return true; // Idempotent no-op
    }
    const bool assets_changed =
        updated.directory != old_rec->spec.directory ||
        updated.aff_filename != old_rec->spec.aff_filename ||
        updated.jacket_filename != old_rec->spec.jacket_filename ||
        updated.small_jacket_filename != old_rec->spec.small_jacket_filename ||
        updated.audio_filename != old_rec->spec.audio_filename ||
        updated.preview_audio_filename != old_rec->spec.preview_audio_filename ||
        updated.background_filename != old_rec->spec.background_filename ||
        updated.aff_files != old_rec->spec.aff_files ||
        updated.jacket_files != old_rec->spec.jacket_files ||
        updated.small_jacket_files != old_rec->spec.small_jacket_files ||
        updated.audio_files != old_rec->spec.audio_files ||
        updated.background_files != old_rec->spec.background_files ||
        updated.revision != old_rec->spec.revision;
    const bool covers_changed =
        updated.revision != old_rec->spec.revision ||
        updated.jacket_filename != old_rec->spec.jacket_filename ||
        updated.small_jacket_filename != old_rec->spec.small_jacket_filename ||
        updated.jacket_files != old_rec->spec.jacket_files ||
        updated.small_jacket_files != old_rec->spec.small_jacket_files ||
        updated.background_filename != old_rec->spec.background_filename ||
        updated.background_files != old_rec->spec.background_files;

    auto finish_commit_side_effects = [&](uint64_t committed_rev) {
        if (assets_changed) {
            bool any_pin = false;
            bool run_pin = false;
            {
                std::lock_guard lock(data_mutex_);
                any_pin = has_active_pins_for_song_locked(updated.song_id) ||
                          (!old_rec->spec.directory.empty() && is_path_pinned_locked(old_rec->spec.directory));
                run_pin = has_active_run_pin_for_song_locked(updated.song_id);
                if (any_pin) {
                    DeferredRetiredSong def;
                    def.song_id = updated.song_id;
                    def.asset_revision = old_rec->spec.revision;
                    def.retired_at_revision = committed_rev;
                    def.directory = old_rec->spec.directory;
                    def.unmount_live_vfs = false;
                    def.remount_active_vfs = run_pin;
                    def.delete_directory = false;
                    deferred_retired_songs_.push_back(std::move(def));
                }
            }
            if (!run_pin) {
                unmount_song_vfs(updated.song_id);
                mount_song_vfs(updated);
            }
        }
        if (catalog_) {
            if (!in_tx) catalog_->begin_live_batch();
            catalog_->upsert_live_record(CatalogRecordKind::Song, updated.song_id,
                                         updated.song_json, updated.owner_mod_id);
            sync_live_bg_to_catalog(catalog_, updated);
            if (!in_tx) catalog_->end_live_batch(committed_rev);
        }
        if (parser_ext_ && !live_catalog_detail::ScopedLiveParserFlags::tls_skip_notify()) {
            (void)parser_ext_->notify_object_published(
                "song", updated.song_id, updated.song_json, committed_rev, updated.owner_mod_id);
        }
        std::vector<std::string> packs{updated.pack_id};
        if (pack_changed && !old_pack_id.empty()) packs.push_back(old_pack_id);
        if (covers_changed) notify_pack_cover_changed();
        const std::string eff_rev = updated.revision.empty()
                                        ? ("r" + std::to_string(committed_rev))
                                        : updated.revision;
        notify_catalog_changed(CatalogInvalidation{
            .revision = committed_rev,
            .song_ids = {updated.song_id},
            .pack_ids = std::move(packs),
            .song_asset_revisions = {{updated.song_id, eff_rev}},
            .metadata = true,
            .covers = covers_changed,
            .assets = assets_changed,
            .song_select = true,
        });
    };

    void* list = current_native_catalogue();
    if (!hooks_installed_ || !file_utils_hooked_ || !list || !old_rec->native_song) {
        if (online_isolator_ && updated.keep_local_scores != old_rec->spec.keep_local_scores) {
            const auto prot = online_isolator_->register_protected_songs_batch(
                {{updated.song_id, updated.keep_local_scores}});
            if (prot.empty() || !prot[0]) {
                if (out_error) *out_error = "Cannot protect custom song scores";
                return false;
            }
        }
        uint64_t committed_rev = 0;
        {
            std::lock_guard lock(data_mutex_);
            auto sit = active_songs_.find(updated.song_id);
            if (sit == active_songs_.end() || sit->second != old_rec) {
                if (out_error) *out_error = "Song changed concurrently before update commit";
                return false;
            }
            old_rec->active = false;
            committed_rev = in_tx ? catalog_revision_locked() : bump_revision_locked();
            auto replacement = std::make_shared<RetainedSong>();
            replacement->spec = updated;
            replacement->active = true;
            replacement->was_favorite = old_rec->was_favorite;
            replacement->catalog_revision = committed_rev;
            replacement->asset_epoch = next_asset_epoch_++;
            replacement->content_digest = new_digest;
            replacement->assets = inspect_song_assets(updated, !updated.directory.empty());
            replacement->native_state = CatalogNativeApplyState::Pending;
            replacement->native_diagnostic = "native_pending";
            active_songs_[updated.song_id] = replacement;
            ++index_swaps_;
        }
        finish_commit_side_effects(committed_rev);
        return true;
    }

    if (old_rec->native_catalogue != list) {
        if (out_error) *out_error = "Native SongDatabase was rebuilt; retry update";
        return false;
    }

    const auto& b = bindings_.get();
    const auto& lc = b.live_catalog;
    auto& songs_order = CatalogTreeAdapter::songs_order(list, b);

    size_t current_count = 0;
    if (!CatalogTreeAdapter::safe_vector_size(songs_order, kMaxLiveSongs, &current_count) || current_count == 0) {
        if (out_error) *out_error = "Native SongDatabase is not loaded yet";
        return false;
    }

    size_t replace_idx = current_count;
    for (size_t i = 0; i < current_count; ++i) {
        if (songs_order.begin[i] == old_rec->native_song) {
            replace_idx = i;
            break;
        }
    }
    if (replace_idx == current_count) {
        if (out_error) *out_error = "Song pointer not present in live songs_order";
        return false;
    }

    std::string pack_err;
    void* pack_ptr = ensure_registered_pack_in_native_gl(updated.pack_id, list, &pack_err);
    if (!pack_ptr) {
        if (out_error) {
            *out_error = !pack_err.empty()
                ? pack_err
                : ("Target pack '" + updated.pack_id + "' is not registered in live PackList");
        }
        return false;
    }

    auto temp = std::make_unique<TempCatalogue>();
    reinterpret_cast<void (*)(void*)>(native_helpers_.catalogue_ctor)(temp->bytes);
    HostStringPtrPair pack_pair(updated.pack_id, pack_ptr);
    reinterpret_cast<void* (*)(void*, const void*, const void*)>(native_helpers_.pack_id_insert)(
        &CatalogTreeAdapter::packs_by_id(temp->bytes, b), &pack_pair, &pack_pair);
    const std::string doc = "{\"songs\":[" + updated.song_json + "]}";
    {
        ScopedListOverride override_doc(temp_songlist_override(), doc);
        reinterpret_cast<void (*)(void*)>(native_helpers_.song_parser)(temp->bytes);
    }

    const auto& parsed_vec = CatalogTreeAdapter::songs_order(temp->bytes, b);
    size_t parsed_n = 0;
    if (!CatalogTreeAdapter::safe_vector_size(parsed_vec, 16, &parsed_n) || parsed_n != 1 || !parsed_vec.begin[0]) {
        if (out_error) *out_error = "Native song parser did not produce a valid updated Song object";
        return false;
    }
    void* new_song = parsed_vec.begin[0];
    std::string parsed_id;
    if (!CatalogTreeAdapter::read_host_string(bindings::SongView(new_song, b).id_ptr(), &parsed_id) ||
        parsed_id != updated.song_id ||
        bindings::SongView(new_song, b).pack().raw() != pack_ptr) {
        if (out_error) *out_error = "Parsed updated Song id/pack mismatch with update spec";
        return false;
    }

    const bindings::SongView sview(new_song, b);
    const int32_t song_idx = sview.idx();
    const uint32_t decl_mask = effective_declared_mask(updated);
    for (uint32_t rc = 0; rc < 5; ++rc) {
        if ((decl_mask & (1u << rc)) == 0) continue;
        const auto diff = sview.difficulty_at(rc);
        if (!sview.has_difficulty(rc) || !diff) continue;
        if (!diff.unlock_ptr()) {
            void* unlock = host_operator_new_ ? host_operator_new_(lc.unlock_object_size)
                                              : ::operator new(lc.unlock_object_size);
            std::memset(unlock, 0, lc.unlock_object_size);
            ScopedGameString unlock_key(updated.song_id + "|" + std::to_string(rc));
            ScopedGameString unlock_song_id(updated.song_id);
            HostPointerVector empty_vec{};
            reinterpret_cast<void (*)(void*, uint32_t, const void*, const void*, int32_t, const void*)>(
                native_helpers_.unlock_ctor)(
                unlock, static_cast<uint32_t>(song_idx), &unlock_key.value, &unlock_song_id.value,
                static_cast<int32_t>(rc), &empty_vec);
            diff.set_unlock_ptr(unlock);
        }
    }

    if (!updated.background_filename.empty() || !updated.background_files.empty()) {
        auto set_bg_field = [&](bindings::GameStdString* gs, const std::string& key) {
            GameStdStringBridge::destroy(gs);
            GameStdStringBridge::init_from_view(gs, key);
        };
        if (!updated.background_filename.empty()) {
            std::string orig_bg;
            (void)CatalogTreeAdapter::read_host_string(sview.bg_ptr(), &orig_bg);
            const std::string key = "custombg_" + updated.song_id + "_" + updated.revision;
            set_bg_field(sview.bg_ptr(), key);
            std::string inv;
            if (CatalogTreeAdapter::read_host_string(sview.bg_inverse_ptr(), &inv) && !inv.empty() &&
                (inv.starts_with("custombg_" + updated.song_id) || (!orig_bg.empty() && inv == orig_bg))) {
                set_bg_field(sview.bg_inverse_ptr(), key);
            }
        }
        for (uint32_t rc = 0; rc < 5; ++rc) {
            if (!sview.has_difficulty(rc)) continue;
            if (const auto diff = sview.difficulty_at(rc)) {
                std::string orig_dbg;
                (void)CatalogTreeAdapter::read_host_string(diff.bg_ptr(), &orig_dbg);
                std::string dkey;
                if (updated.background_files.count(static_cast<int32_t>(rc)) != 0) {
                    dkey = "custombg_" + updated.song_id + "_" + updated.revision + "_d" + std::to_string(rc);
                } else if (!updated.background_filename.empty()) {
                    dkey = "custombg_" + updated.song_id + "_" + updated.revision;
                }
                if (!dkey.empty()) {
                    set_bg_field(diff.bg_ptr(), dkey);
                    std::string dinv;
                    if (CatalogTreeAdapter::read_host_string(diff.bg_inverse_ptr(), &dinv) && !dinv.empty() &&
                        (dinv.starts_with("custombg_" + updated.song_id) ||
                         (!orig_dbg.empty() && dinv == orig_dbg))) {
                        set_bg_field(diff.bg_inverse_ptr(), dkey);
                    }
                }
            }
        }
    }

    if (online_isolator_ && updated.keep_local_scores != old_rec->spec.keep_local_scores) {
        const auto prot = online_isolator_->register_protected_songs_batch(
            {{updated.song_id, updated.keep_local_scores}});
        if (prot.empty() || !prot[0]) {
            if (out_error) *out_error = "Cannot protect custom song scores";
            return false;
        }
    }

    std::vector<void*> all_songs(songs_order.begin, songs_order.end);
    all_songs[replace_idx] = new_song;
    const uint64_t approx_bytes = static_cast<uint64_t>(all_songs.size()) * (64 + 48 + 8 + 128) + sizeof(RetiredIndices);
    {
        std::lock_guard lock(data_mutex_);
        if (approx_bytes > kIndexMemoryBudget || retired_index_bytes_ > kIndexMemoryBudget - approx_bytes) {
            CatalogReclaimReport rep;
            reclaim_retired_indices_locked(rep, /*force_when_unpinned=*/true);
        }
        if (approx_bytes > kIndexMemoryBudget || retired_index_bytes_ > kIndexMemoryBudget - approx_bytes) {
            if (out_error) *out_error = "Retired index memory budget exhausted; restart required";
            return false;
        }
    }

    auto fresh = std::unique_ptr<LiveCatalogService::RetiredIndices, LiveCatalogService::RetiredIndicesDeleter>(
        new RetiredIndices());
    fresh->approx_bytes = approx_bytes;
    std::string build_err;
    if (!CatalogTreeAdapter::build_song_indices(
            all_songs,
            b,
            host_operator_new_,
            reinterpret_cast<CatalogTreeAdapter::PairInsertFn>(native_helpers_.song_id_insert),
            reinterpret_cast<CatalogTreeAdapter::RbTreeBalanceFn>(native_helpers_.rb_tree_balance),
            /*reject_corrupt_or_duplicate=*/true,
            fresh->indices,
            &build_err)) {
        if (out_error) *out_error = build_err;
        return false;
    }

    uint64_t committed_rev = 0;
    {
        std::lock_guard lock(data_mutex_);
        auto sit = active_songs_.find(updated.song_id);
        if (sit == active_songs_.end() || sit->second != old_rec || current_native_catalogue() != list) {
            if (out_error) *out_error = "Live catalogue changed before song update commit";
            return false;
        }
        // Keep old_rec retained in retained_songs_by_ptr_ so any active scene/gameplay pointer never dangles.
        old_rec->active = false;
        committed_rev = in_tx ? catalog_revision_locked() : bump_revision_locked();
        retained_catalogues_.push_back(std::move(temp));
        auto new_rec = std::make_shared<RetainedSong>();
        new_rec->spec = updated;
        new_rec->native_song = new_song;
        new_rec->native_catalogue = list;
        new_rec->active = true;
        new_rec->was_favorite = old_rec->was_favorite;
        new_rec->catalog_revision = committed_rev;
        new_rec->asset_epoch = next_asset_epoch_++;
        new_rec->content_digest = new_digest;
        new_rec->assets = inspect_song_assets(updated, !updated.directory.empty());
        new_rec->native_state = CatalogNativeApplyState::Applied;
        new_rec->native_diagnostic = "native_applied";
        retained_songs_by_ptr_[new_song] = new_rec;
        for (uint32_t rc = 0; rc < 5; ++rc) {
            if (void* diff = sview.difficulty_at(rc).raw()) {
                retained_diff_ptrs_.insert(diff);
            }
        }
        active_songs_[updated.song_id] = new_rec;
        refresh_custom_entry_flags_locked();

        auto old = std::unique_ptr<LiveCatalogService::RetiredIndices, LiveCatalogService::RetiredIndicesDeleter>(
            new RetiredIndices());
        old->approx_bytes = fresh->approx_bytes;
        old->retired_at_revision = committed_rev;
        old->retired_at_frame = frame_counter_.load(std::memory_order_relaxed);
        old->has_native_trees = true;
        CatalogTreeAdapter::swap_song_indices(list, b, fresh->indices, old->indices);
        retired_index_bytes_ += old->approx_bytes;
        retired_indices_.push_back(std::move(old));
        ++index_swaps_;
    }

    finish_commit_side_effects(committed_rev);
    (void)refresh_song_list_gl();
    log(ARK_LOG_INFO, "Hot-updated live Song '" + updated.song_id + "' in place (rev=" +
                          std::to_string(committed_rev) + ")");
    return true;
}

bool LiveCatalogService::hot_unregister_song(std::string_view song_id, std::string* out_error) {
    const std::string id_copy(song_id);
    return run_on_gl_thread([this, id_copy](std::string* err) {
        return hot_unregister_song_gl(id_copy, err);
    }, out_error);
}

BatchCatalogResult LiveCatalogService::hot_unregister_songs(const std::vector<std::string>& song_ids) {
    BatchCatalogResult out;
    if (song_ids.empty()) return out;
    std::string gl_err;
    const bool ran = run_on_gl_thread([this, &song_ids, &out](std::string*) {
        out = hot_unregister_songs_gl(song_ids);
        return true;
    }, &gl_err);
    if (!ran) {
        for (const auto& id : song_ids) {
            out.failed.emplace_back(id, gl_err.empty() ? "GL thread dispatch failed" : gl_err);
        }
    }
    return out;
}

bool LiveCatalogService::hot_unregister_song_gl(std::string_view song_id, std::string* out_error) {
    const auto res = hot_unregister_songs_gl(std::vector<std::string>{std::string(song_id)});
    if (!res.succeeded_ids.empty()) return true;
    if (out_error) {
        *out_error = !res.failed.empty() ? res.failed.front().second : "Failed to hot-unregister song";
    }
    return false;
}

BatchCatalogResult LiveCatalogService::hot_unregister_songs_gl(const std::vector<std::string>& song_ids) {
    BatchCatalogResult result;
    if (song_ids.empty()) return result;

    std::vector<std::pair<std::string, std::shared_ptr<RetainedSong>>> targets;
    std::set<std::string> seen;
    std::set<std::string> withdrawn;
    {
        std::lock_guard lock(data_mutex_);
        for (const auto& id : song_ids) {
            if (!seen.insert(id).second) continue;
            auto it = active_songs_.find(id);
            if (it == active_songs_.end() || !it->second) {
                const auto pending = std::find_if(restore_queue_.begin(), restore_queue_.end(),
                    [&](const PendingSong& row) { return row.spec.song_id == id; });
                if (pending != restore_queue_.end() &&
                    (!core::current_owner() || pending->spec.activation == core::current_owner())) {
                    withdrawn.insert(id);
                    result.succeeded_ids.push_back(id);
                    continue;
                }
                result.failed.emplace_back(id, "Song '" + id + "' is not hot-registered");
                continue;
            }
            if (core::current_owner() && core::current_owner() != it->second->spec.activation) {
                result.failed.emplace_back(id, "Song belongs to another activation");
                continue;
            }
            targets.emplace_back(id, it->second);
        }
    }
    if (!withdrawn.empty()) {
        discard_pending([&](const LiveSongSpec& song) { return withdrawn.contains(song.song_id); },
                        "Removed before native materialization");
    }
    if (targets.empty()) return result;

    void* list = current_native_catalogue();
    std::vector<std::pair<std::string, std::shared_ptr<RetainedSong>>> native_targets;
    std::vector<std::string> unmounted_host_ids;
    std::vector<std::string> unmounted_host_packs;
    const bool in_tx = live_catalog_detail::ScopedLiveParserFlags::tls_in_transaction();
    struct UnmountedSongInfo {
        std::string id;
        std::string asset_revision;
        std::string directory;
    };
    std::vector<UnmountedSongInfo> unmounted_host_info;
    uint64_t host_rev = 0;
    {
        std::lock_guard lock(data_mutex_);
        bool host_unregistered = false;
        for (auto& [id, rec] : targets) {
            if (!hooks_installed_ || !list || !rec->native_song) {
                rec->active = false;
                rec->deactivated = true;
                unmounted_host_info.push_back(UnmountedSongInfo{id, rec->spec.revision, rec->spec.directory});
                active_songs_.erase(id);
                unmounted_host_ids.push_back(id);
                if (std::find(unmounted_host_packs.begin(), unmounted_host_packs.end(), rec->spec.pack_id) ==
                    unmounted_host_packs.end()) {
                    unmounted_host_packs.push_back(rec->spec.pack_id);
                }
                result.succeeded_ids.push_back(id);
                host_unregistered = true;
            } else {
                native_targets.emplace_back(id, rec);
            }
        }
        if (host_unregistered && native_targets.empty()) {
            ++index_swaps_;
            host_rev = in_tx ? catalog_revision_locked() : bump_revision_locked();
            result.index_swaps = 1;
            result.catalog_revision = host_rev;
        }
    }
    if (catalog_ && !in_tx && !unmounted_host_info.empty()) catalog_->begin_live_batch();
    std::map<std::string, std::string> host_asset_revs;
    for (const auto& info : unmounted_host_info) {
        unmount_or_defer_song_vfs(info.id, info.asset_revision, info.directory, host_rev);
        if (catalog_) catalog_->remove_live_record(CatalogRecordKind::Song, info.id);
        if (parser_ext_) parser_ext_->invalidate_objects("song", info.id);
        host_asset_revs[info.id] = "";
    }
    if (catalog_ && !in_tx && !unmounted_host_info.empty()) catalog_->end_live_batch(host_rev);
    if (!unmounted_host_ids.empty() && native_targets.empty()) {
        notify_catalog_changed(CatalogInvalidation{
            .revision = host_rev,
            .song_ids = unmounted_host_ids,
            .pack_ids = std::move(unmounted_host_packs),
            .song_asset_revisions = std::move(host_asset_revs),
            .metadata = true,
            .covers = false,
            .assets = true,
            .song_select = true,
        });
    }
    if (native_targets.empty()) return result;

    std::set<void*> remove_ptrs;
    std::vector<std::pair<std::string, std::shared_ptr<RetainedSong>>> valid_native;
    for (auto& [id, rec] : native_targets) {
        if (rec->native_catalogue != list) {
            result.failed.emplace_back(id, "Native SongDatabase was rebuilt; retry unregister");
            continue;
        }
        remove_ptrs.insert(rec->native_song);
        valid_native.emplace_back(id, rec);
    }
    if (valid_native.empty()) return result;

    const auto& b = bindings_.get();
    auto& songs_order = CatalogTreeAdapter::songs_order(list, b);
    size_t n = 0;
    if (!CatalogTreeAdapter::safe_vector_size(songs_order, kMaxLiveSongs, &n)) {
        for (const auto& [id, _] : valid_native) {
            result.failed.emplace_back(id, "Native songs_order layout mismatch");
        }
        return result;
    }

    std::vector<void*> remaining;
    remaining.reserve(n);
    std::set<void*> actually_removed;
    for (size_t i = 0; i < n; ++i) {
        void* s = songs_order.begin[i];
        if (remove_ptrs.count(s)) {
            actually_removed.insert(s);
            continue;
        }
        remaining.push_back(s);
    }
    if (actually_removed.empty()) {
        for (const auto& [id, _] : valid_native) {
            result.failed.emplace_back(id, "Song pointer not present in live songs_order");
        }
        return result;
    }

    auto fresh = std::unique_ptr<LiveCatalogService::RetiredIndices, LiveCatalogService::RetiredIndicesDeleter>(new RetiredIndices());
    fresh->approx_bytes = static_cast<uint64_t>(remaining.size()) * (64 + 48 + 8 + 128) + sizeof(RetiredIndices);
    (void)CatalogTreeAdapter::build_song_indices(
        remaining,
        b,
        host_operator_new_,
        reinterpret_cast<CatalogTreeAdapter::PairInsertFn>(native_helpers_.song_id_insert),
        reinterpret_cast<CatalogTreeAdapter::RbTreeBalanceFn>(native_helpers_.rb_tree_balance),
        /*reject_corrupt_or_duplicate=*/false,
        fresh->indices);

    for (const auto& [id, rec] : valid_native) {
        if (!actually_removed.count(rec->native_song)) continue;
        if (CatalogTreeAdapter::rbtree_find_string(CatalogTreeAdapter::favorites_by_id(list, b), id)) {
            ScopedGameString sid_gs(id);
            reinterpret_cast<void (*)(void*, const void*)>(
                native_helpers_.favorite_remove)(list, &sid_gs.value);
        }
    }

    std::vector<std::string> unmounted_native_ids;
    std::vector<UnmountedSongInfo> unmounted_native_info;
    std::vector<std::string> unmounted_native_packs;
    uint64_t native_rev = 0;
    {
        std::lock_guard lock(data_mutex_);
        native_rev = in_tx ? catalog_revision_locked() : bump_revision_locked();
        auto old = std::unique_ptr<LiveCatalogService::RetiredIndices, LiveCatalogService::RetiredIndicesDeleter>(new RetiredIndices());
        old->approx_bytes = fresh->approx_bytes;
        old->retired_at_revision = native_rev;
        old->retired_at_frame = frame_counter_.load(std::memory_order_relaxed);
        old->has_native_trees = true;
        CatalogTreeAdapter::swap_song_indices(list, b, fresh->indices, old->indices);

        retired_index_bytes_ += old->approx_bytes;
        retired_indices_.push_back(std::move(old));
        ++index_swaps_;
        result.index_swaps = 1;
        result.catalog_revision = native_rev;

        for (const auto& [id, rec] : valid_native) {
            if (!actually_removed.count(rec->native_song)) {
                result.failed.emplace_back(id, "Song pointer not present in live songs_order");
                continue;
            }
            rec->active = false;
            rec->deactivated = true;
            unmounted_native_info.push_back(UnmountedSongInfo{id, rec->spec.revision, rec->spec.directory});
            active_songs_.erase(id);
            unmounted_native_ids.push_back(id);
            if (std::find(unmounted_native_packs.begin(), unmounted_native_packs.end(), rec->spec.pack_id) ==
                unmounted_native_packs.end()) {
                unmounted_native_packs.push_back(rec->spec.pack_id);
            }
            result.succeeded_ids.push_back(id);
        }
    }
    if (catalog_ && !in_tx && !unmounted_native_info.empty()) catalog_->begin_live_batch();
    std::map<std::string, std::string> native_asset_revs;
    for (const auto& info : unmounted_native_info) {
        unmount_or_defer_song_vfs(info.id, info.asset_revision, info.directory, native_rev);
        if (catalog_) catalog_->remove_live_record(CatalogRecordKind::Song, info.id);
        if (parser_ext_) parser_ext_->invalidate_objects("song", info.id);
        native_asset_revs[info.id] = "";
    }
    if (catalog_ && !in_tx && !unmounted_native_info.empty()) catalog_->end_live_batch(native_rev);
    if (!unmounted_native_ids.empty()) {
        notify_catalog_changed(CatalogInvalidation{
            .revision = native_rev,
            .song_ids = unmounted_native_ids,
            .pack_ids = std::move(unmounted_native_packs),
            .song_asset_revisions = std::move(native_asset_revs),
            .metadata = true,
            .covers = false,
            .assets = true,
            .song_select = true,
        });
    }

    (void)refresh_song_list_gl();
    if (result.succeeded_ids.size() == 1) {
        log(ARK_LOG_INFO, "Hot-unregistered live Song '" + result.succeeded_ids.front() + "'");
    } else if (!result.succeeded_ids.empty()) {
        log(ARK_LOG_INFO, "Hot-unregistered batch of " + std::to_string(result.succeeded_ids.size()) +
                              " live Songs in 1 index swap");
    }
    return result;
}

} // namespace ark::runtime
