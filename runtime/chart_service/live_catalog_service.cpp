#include "chart_service/live_catalog_service.hpp"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <sstream>
#include <utility>

#include "chart_service/catalog_port.hpp"
#include "chart_service/custom_chart_port.hpp"
#include "chart_service/live_catalog_json.hpp"
#include "cocos312/game_string.hpp"
#include "game/catalog_tree_adapter.hpp"
#include "game/targets.hpp"
#include "sandbox_service/isolation_port.hpp"

namespace ark::runtime {

namespace {

using bindings::CatalogSongIndexBundle;
using bindings::CatalogTreeAdapter;
using bindings::GameStdString;
using bindings::GameStdStringBridge;
using bindings::HostPointerVector;
using bindings::HostRbTree;
using bindings::HostStringPtrPair;
using bindings::ScopedGameString;
using ListRow = LiveCatalogService::ListRow;

struct RowVector {
    ListRow* begin = nullptr;
    ListRow* end = nullptr;
    ListRow* capacity = nullptr;
};

static_assert(sizeof(ListRow) == 16, "Native SongListLayer row must be 16 bytes");

bool has_prefix(std::string_view text, std::string_view prefix) {
    return text.size() >= prefix.size() && text.compare(0, prefix.size(), prefix) == 0;
}

bool is_fallback_reserved_pack_id(std::string_view pack_id) noexcept {
    return pack_id.empty() || pack_id == "base" || pack_id == "single" || pack_id == "favorite";
}

std::string wrap_json_array_doc(std::string_view raw_json, std::string_view array_key) {
    size_t i = 0;
    while (i < raw_json.size() &&
           (raw_json[i] == ' ' || raw_json[i] == '\t' || raw_json[i] == '\r' || raw_json[i] == '\n')) {
        ++i;
    }
    const std::string_view trimmed = raw_json.substr(i);
    const std::string needle = "\"" + std::string(array_key) + "\"";
    if (trimmed.find(needle) != std::string_view::npos && !trimmed.empty() && trimmed.front() == '{') {
        return std::string(trimmed);
    }
    return "{\"" + std::string(array_key) + "\":[" + std::string(trimmed) + "]}";
}

uint32_t effective_declared_mask(const LiveSongSpec& spec) {
    if (spec.declared_class_mask != 0) return spec.declared_class_mask & 0x1Fu;
    if (!spec.aff_files.empty()) {
        uint32_t mask = 0;
        for (const auto& [rc, fname] : spec.aff_files) {
            if (rc >= 0 && rc <= 4 && !fname.empty()) {
                mask |= (1u << static_cast<uint32_t>(rc));
            }
        }
        if (mask != 0) return mask;
    }
    uint32_t mask = 0x07u; /* 0..2 always declared */
    if (spec.rating_class >= 0 && spec.rating_class <= 4) {
        mask |= (1u << static_cast<uint32_t>(spec.rating_class));
    }
    return mask;
}

std::string resolve_aff_file_for_rc(const LiveSongSpec& spec, int32_t rc) {
    if (auto it = spec.aff_files.find(rc); it != spec.aff_files.end() && !it->second.empty()) {
        return it->second;
    }
    if (!spec.aff_filename.empty()) return spec.aff_filename;
    if (auto it = spec.aff_files.find(spec.rating_class); it != spec.aff_files.end() && !it->second.empty()) {
        return it->second;
    }
    if (!spec.aff_files.empty()) return spec.aff_files.begin()->second;
    return std::to_string(std::clamp(spec.rating_class, 0, 4)) + ".aff";
}

std::string resolve_jacket_file_for_rc(const LiveSongSpec& spec, int32_t rc, bool small_img) {
    if (small_img) {
        if (auto it = spec.small_jacket_files.find(rc);
            it != spec.small_jacket_files.end() && !it->second.empty()) {
            return it->second;
        }
        if (auto it = spec.jacket_files.find(rc);
            it != spec.jacket_files.end() && !it->second.empty()) {
            return it->second;
        }
        if (!spec.small_jacket_filename.empty()) return spec.small_jacket_filename;
    } else {
        if (auto it = spec.jacket_files.find(rc);
            it != spec.jacket_files.end() && !it->second.empty()) {
            return it->second;
        }
    }
    return spec.jacket_filename.empty() ? std::string("base.jpg") : spec.jacket_filename;
}

std::string resolve_audio_file_for_rc(const LiveSongSpec& spec, int32_t rc, bool preview) {
    if (preview && !spec.preview_audio_filename.empty()) {
        return spec.preview_audio_filename;
    }
    if (auto it = spec.audio_files.find(rc); it != spec.audio_files.end() && !it->second.empty()) {
        return it->second;
    }
    return spec.audio_filename.empty() ? std::string("base.ogg") : spec.audio_filename;
}

std::string join_path(std::string_view dir, std::string_view file) {
    if (dir.empty()) return std::string(file);
    if (file.empty()) return std::string(dir);
    if (dir.back() == '/' || dir.back() == '\\') {
        return std::string(dir) + std::string(file);
    }
    return std::string(dir) + "/" + std::string(file);
}

constexpr uint64_t kIndexMemoryBudget = 128ull * 1024ull * 1024ull;
constexpr size_t kMaxSessionSongs = 16384;
constexpr size_t kMaxSessionPacks = 128;
constexpr size_t kMaxLiveSongs = 32768;


} // namespace

struct LiveCatalogService::RetiredIndices {
    CatalogSongIndexBundle indices{};
    uint64_t approx_bytes = 0;
    /* Deliberately never invokes native destructors during process teardown */
};

void LiveCatalogService::RetiredIndicesDeleter::operator()(RetiredIndices* p) const noexcept {
    delete p;
}

void* LiveCatalogService::current_native_catalogue() const {
    if (host_base_ == 0) return nullptr;
    const auto& b = bindings_.get();
    const auto gm = bindings::GameManagerView::from_catalogue_global(host_base_, b);
    if (!gm) return nullptr;
    return *reinterpret_cast<void* const*>(gm.bytes() + b.live_catalog.game_manager_catalogue_offset);
}

std::set<std::string> LiveCatalogService::fetch_official_song_ids() const {
    if (catalog_) {
        if (auto orig = catalog_->list_original_song_ids()) {
            return *orig;
        }
    }
    return {};
}

bool LiveCatalogService::is_official_song_id(std::string_view song_id) const {
    if (online_isolator_ && online_isolator_->is_official_song(song_id)) {
        return true;
    }
    const auto official = fetch_official_song_ids();
    return official.find(std::string(song_id)) != official.end();
}

bool LiveCatalogService::is_reserved_official_pack_id(std::string_view pack_id) const {
    if (is_fallback_reserved_pack_id(pack_id)) return true;
    {
        std::lock_guard lock(official_packs_mutex_);
        if (official_pack_ids_loaded_) {
            return official_pack_ids_.contains(std::string(pack_id));
        }
    }
    if (!catalog_) return false;
    auto original_packs = catalog_->list_original_pack_ids();
    if (!original_packs) return false;
    std::lock_guard lock(official_packs_mutex_);
    if (!official_pack_ids_loaded_) {
        official_pack_ids_.insert(original_packs->begin(), original_packs->end());
        official_pack_ids_loaded_ = true;
    }
    return official_pack_ids_.contains(std::string(pack_id));
}

void LiveCatalogService::on_song_select_enter(void* scene) {
    if (!scene) return;
    std::lock_guard lock(view_mutex_);
    if (active_song_select_scene_ == scene) return;
    active_song_select_scene_ = scene;
    last_view_ = {};
    selected_pack_ = nullptr;
}

void LiveCatalogService::on_song_select_exit(void* scene) {
    std::lock_guard lock(view_mutex_);
    if (active_song_select_scene_ != scene) return;
    active_song_select_scene_ = nullptr;
    last_view_ = {};
    selected_pack_ = nullptr;
}

bool LiveCatalogService::run_on_gl_thread(std::function<bool(std::string*)> fn, std::string* out_error) {
    auto* mt = main_thread_.load(std::memory_order_acquire);
    if (!mt) {
        return fn(out_error);
    }
    auto alive = alive_;
    return mt->post_and_wait(
        [alive = std::move(alive), fn = std::move(fn)](std::string* err) -> bool {
            if (!alive->load(std::memory_order_acquire)) {
                if (err) *err = "LiveCatalogService shut down before execution";
                return false;
            }
            return fn(err);
        },
        std::chrono::seconds(10),
        dispatcher_owner_,
        out_error);
}

void LiveCatalogService::on_gl_frame_tick() {
    if (auto* mt = main_thread_.load(std::memory_order_acquire)) {
        mt->bind_current_thread_as_main();
        if (!mt->is_main_thread()) return;
    }

    const uint64_t frame = frame_counter_.fetch_add(1, std::memory_order_relaxed) + 1;

    /* 1. Periodically flush durable custom score purges (every 120 frames) */
    if (online_isolator_ && (frame % 120) == 0) {
        online_isolator_->flush_pending_score_purges();
    }

    /* 2. Monitor live native SongDatabase for catalogue rebuilds & stable-frame startup restoration */
    void* list = current_native_catalogue();
    if (!hooks_installed_ || !list) return;

    const auto& b = bindings_.get();
    size_t song_count = 0;
    size_t pack_count = 0;
    if (!CatalogTreeAdapter::safe_vector_size(CatalogTreeAdapter::songs_order(list, b),
                                              32768, &song_count) || song_count == 0 ||
        !CatalogTreeAdapter::safe_vector_size(CatalogTreeAdapter::packs_order(list, b),
                                              4096, &pack_count) || pack_count == 0) {
        stable_catalogue_frames_.store(0, std::memory_order_release);
        return;
    }

    bool rebuilt = false;
    {
        std::lock_guard lock(data_mutex_);
        if (last_native_catalogue_ && last_native_catalogue_ != list) {
            rebuilt = true;
        } else if (!active_songs_.empty()) {
            const auto& first = *active_songs_.begin();
            if (first.second && first.second->native_song) {
                bool corrupt = false;
                void* node = CatalogTreeAdapter::rbtree_find_string(
                    CatalogTreeAdapter::songs_by_id(list, b), first.first, &corrupt);
                if (!corrupt && (!node || CatalogTreeAdapter::rbtree_node_ptr_value(node) != first.second->native_song)) {
                    rebuilt = true;
                }
            }
        }
        if (rebuilt) {
            log(ARK_LOG_INFO, "Detected native SongDatabase rebuild; queueing active custom songs for restore");
            for (auto& kv : active_songs_) {
                if (kv.second) {
                    kv.second->active = false;
                    restore_queue_.push_back(kv.second->spec);
                }
            }
            active_songs_.clear();
            startup_collision_checked_ = false;
            stable_catalogue_frames_.store(0, std::memory_order_release);
        }
        last_native_catalogue_ = list;
    }

    /* Wait for native catalogue count to stabilize (90 frames ~1.5s) before collision check / restore */
    if (song_count != stable_catalogue_count_) {
        stable_catalogue_count_ = song_count;
        stable_catalogue_frames_.store(0, std::memory_order_release);
        return;
    }
    const size_t cur_stable = stable_catalogue_frames_.load(std::memory_order_relaxed);
    if (cur_stable < 90) {
        stable_catalogue_frames_.store(cur_stable + 1, std::memory_order_release);
        return;
    }

    if (!startup_collision_checked_) {
        startup_collision_checked_ = true;
        (void)check_and_purge_collisions({});
    }

    std::vector<LiveSongSpec> restore_batch;
    {
        std::lock_guard lock(data_mutex_);
        constexpr size_t kRestoreBatchSize = 128;
        while (!restore_queue_.empty() && restore_batch.size() < kRestoreBatchSize) {
            restore_batch.push_back(std::move(restore_queue_.front()));
            restore_queue_.pop_front();
        }
    }
    if (!restore_batch.empty()) {
        /* Ensure every referenced pack is live before committing the song batch */
        std::set<std::string> ensured_packs;
        for (const auto& item : restore_batch) {
            if (!ensured_packs.insert(item.pack_id).second) continue;
            LivePackSpec pack_to_restore;
            bool has_pack = false;
            {
                std::lock_guard lock(data_mutex_);
                auto pit = registered_packs_.find(item.pack_id);
                if (pit != registered_packs_.end()) {
                    pack_to_restore = pit->second;
                    has_pack = true;
                }
            }
            if (has_pack) {
                std::string pack_err;
                (void)hot_register_pack_gl(pack_to_restore, &pack_err);
            }
        }
        const auto res = hot_register_songs_gl(restore_batch);
        for (const auto& [sid, err] : res.failed) {
            log(ARK_LOG_WARN, "Failed to restore hot-registered song '" + sid + "': " + err);
        }
    }
}

void LiveCatalogService::mount_song_vfs_locked(const LiveSongSpec& spec) {
    if (!vfs_ || spec.directory.empty()) return;
    const std::string owner = "live_catalog:" + spec.song_id;
    const std::string base_vpath = "songs/" + spec.song_id + "/";

    const std::string default_aff = resolve_aff_file_for_rc(spec, spec.rating_class);
    const std::string jacket_name = spec.jacket_filename.empty() ? "base.jpg" : spec.jacket_filename;
    const std::string small_jacket = spec.small_jacket_filename.empty() ? jacket_name : spec.small_jacket_filename;
    const std::string audio_name = spec.audio_filename.empty() ? "base.ogg" : spec.audio_filename;
    const std::string preview_name = spec.preview_audio_filename.empty() ? audio_name : spec.preview_audio_filename;

    const std::string default_aff_host = join_path(spec.directory, default_aff);
    const std::string audio_host = join_path(spec.directory, audio_name);
    const std::string preview_host = join_path(spec.directory, preview_name);
    const std::string jacket_host = join_path(spec.directory, jacket_name);
    const std::string small_jacket_host = join_path(spec.directory, small_jacket);

    vfs_->mount_directory(owner, 299, base_vpath, spec.directory,
                          core::VfsMountOptions{.dynamic_host_dir = true});
    if (spec.aff_files.empty()) {
        vfs_->mount_file(owner, 300, base_vpath + default_aff, default_aff_host);
        for (int rc = 0; rc <= 4; ++rc) {
            vfs_->mount_file(owner, 300, base_vpath + std::to_string(rc) + ".aff", default_aff_host);
        }
    } else {
        for (const auto& [rc, fname] : spec.aff_files) {
            if (rc < 0 || rc > 4 || fname.empty()) continue;
            vfs_->mount_file(owner, 300, base_vpath + std::to_string(rc) + ".aff",
                             join_path(spec.directory, fname));
        }
    }
    for (int rc = 0; rc <= 4; ++rc) {
        const std::string rc_audio = join_path(spec.directory, resolve_audio_file_for_rc(spec, rc, false));
        vfs_->mount_file(owner, 300, base_vpath + std::to_string(rc) + ".ogg", rc_audio);
    }
    vfs_->mount_file(owner, 300, base_vpath + "base.ogg", audio_host);
    vfs_->mount_file(owner, 300, base_vpath + "preview.ogg", preview_host);

    for (const char* name : {"base.jpg", "base.png", "1080_base.jpg", "1080_base.png"}) {
        vfs_->mount_file(owner, 300, base_vpath + name, jacket_host);
    }
    for (const char* name : {"base_256.jpg", "base_256.png", "1080_base_256.jpg", "1080_base_256.png",
                             "base_128.jpg", "base_128.png"}) {
        vfs_->mount_file(owner, 300, base_vpath + name, small_jacket_host);
    }
    for (const auto& [rc, fname] : spec.jacket_files) {
        if (rc < 0 || rc > 4 || fname.empty()) continue;
        const std::string host_j = join_path(spec.directory, fname);
        const std::string rcs = std::to_string(rc);
        vfs_->mount_file(owner, 300, base_vpath + rcs + ".jpg", host_j);
        vfs_->mount_file(owner, 300, base_vpath + rcs + ".png", host_j);
        vfs_->mount_file(owner, 300, base_vpath + "1080_" + rcs + ".jpg", host_j);
        vfs_->mount_file(owner, 300, base_vpath + "1080_" + rcs + ".png", host_j);
    }
    for (const auto& [rc, fname] : spec.small_jacket_files) {
        if (rc < 0 || rc > 4 || fname.empty()) continue;
        const std::string host_sj = join_path(spec.directory, fname);
        const std::string rcs = std::to_string(rc);
        vfs_->mount_file(owner, 300, base_vpath + rcs + "_256.jpg", host_sj);
        vfs_->mount_file(owner, 300, base_vpath + rcs + "_256.png", host_sj);
        vfs_->mount_file(owner, 300, base_vpath + "1080_" + rcs + "_256.jpg", host_sj);
        vfs_->mount_file(owner, 300, base_vpath + "1080_" + rcs + "_256.png", host_sj);
    }

    if (!spec.background_filename.empty()) {
        const std::string key = "custombg_" + spec.song_id + "_" + spec.revision;
        const std::string host_bg = join_path(spec.directory, spec.background_filename);
        vfs_->mount_file(owner, 300, "img/bg/" + key + ".jpg", host_bg);
        vfs_->mount_file(owner, 300, "img/bg/" + key + ".png", host_bg);
        vfs_->mount_file(owner, 300, "img/bg/1080/" + key + ".jpg", host_bg);
        vfs_->mount_file(owner, 300, "img/bg/1080/" + key + ".png", host_bg);
        vfs_->mount_file(owner, 300, base_vpath + spec.background_filename, host_bg);
    }
    for (const auto& [rc, fname] : spec.background_files) {
        if (rc < 0 || rc > 4 || fname.empty()) continue;
        const std::string key = "custombg_" + spec.song_id + "_" + spec.revision + "_d" + std::to_string(rc);
        const std::string host_bg = join_path(spec.directory, fname);
        vfs_->mount_file(owner, 300, "img/bg/" + key + ".jpg", host_bg);
        vfs_->mount_file(owner, 300, "img/bg/" + key + ".png", host_bg);
        vfs_->mount_file(owner, 300, "img/bg/1080/" + key + ".jpg", host_bg);
        vfs_->mount_file(owner, 300, "img/bg/1080/" + key + ".png", host_bg);
        vfs_->mount_file(owner, 300, base_vpath + fname, host_bg);
    }
}

void LiveCatalogService::unmount_song_vfs_locked(std::string_view song_id) {
    if (!vfs_) return;
    vfs_->unmount_mod("live_catalog:" + std::string(song_id));
}

void LiveCatalogService::mount_pack_cover_vfs_locked(std::string_view pack_id, std::string_view cover_path) {
    if (!vfs_ || pack_id.empty()) return;
    const std::string owner = "live_catalog_pack:" + std::string(pack_id);
    vfs_->unmount_mod(owner);
    if (cover_path.empty()) return;
    const std::string pid(pack_id);
    const std::string host(cover_path);
    vfs_->mount_file(owner, 300, "img/pack/select_" + pid + ".png", host);
    vfs_->mount_file(owner, 300, "img/pack/1080_select_" + pid + ".png", host);
    vfs_->mount_file(owner, 300, "img/pack/" + pid + ".png", host);
    vfs_->mount_file(owner, 300, "img/pack/1080_" + pid + ".png", host);
    vfs_->mount_file(owner, 300, "songs/pack/select_" + pid + ".png", host);
    vfs_->mount_file(owner, 300, "songs/pack/1080_select_" + pid + ".png", host);
    vfs_->mount_file(owner, 300, "songs/pack/1080/select_" + pid + ".png", host);
}

void LiveCatalogService::unmount_pack_cover_vfs_locked(std::string_view pack_id) {
    if (!vfs_ || pack_id.empty()) return;
    vfs_->unmount_mod("live_catalog_pack:" + std::string(pack_id));
}

bool LiveCatalogService::hot_register_pack(const LivePackSpec& spec, std::string* out_error) {
    return run_on_gl_thread([this, spec](std::string* err) {
        return hot_register_pack_gl(spec, err);
    }, out_error);
}

bool LiveCatalogService::hot_register_pack_gl(const LivePackSpec& spec, std::string* out_error) {
    if (spec.pack_id.empty() || !is_valid_custom_song_id(spec.pack_id)) {
        if (out_error) *out_error = "Invalid pack_id";
        return false;
    }
    if (spec.pack_json.empty()) {
        if (out_error) *out_error = "pack_json is required";
        return false;
    }

    auto normalized_pack = normalize_live_pack_json(spec.pack_json, spec.pack_id, out_error);
    if (!normalized_pack) {
        return false;
    }
    LivePackSpec safe_spec = spec;
    safe_spec.pack_json = std::move(*normalized_pack);
    const bool is_reserved_pack = is_reserved_official_pack_id(safe_spec.pack_id);

    {
        std::lock_guard lock(data_mutex_);
        registered_packs_[safe_spec.pack_id] = safe_spec;
        if (!is_reserved_pack && !safe_spec.cover_path.empty()) {
            mount_pack_cover_vfs_locked(safe_spec.pack_id, safe_spec.cover_path);
        }
    }
    if (catalog_ && !is_reserved_pack && !safe_spec.custom_category.empty()) {
        catalog_->set_custom_pack_category(safe_spec.pack_id, safe_spec.custom_category);
    }

    void* list = current_native_catalogue();
    if (!hooks_installed_ || !file_utils_hooked_ || !list) {
        /* Host/non-native simulation mode: stored in registered_packs_ */
        if (!is_reserved_pack) {
            std::lock_guard lock(data_mutex_);
            custom_pack_ids_.insert(safe_spec.pack_id);
            refresh_custom_entry_flags_locked();
        }
        return true;
    }

    const auto& b = bindings_.get();
    auto& packs_order = CatalogTreeAdapter::packs_order(list, b);
    auto& packs_by_id = CatalogTreeAdapter::packs_by_id(list, b);

    size_t pack_count = 0;
    if (!CatalogTreeAdapter::safe_vector_size(packs_order, 4096, &pack_count)) {
        if (out_error) *out_error = "Native packs_order layout mismatch";
        return false;
    }

    bool corrupt = false;
    void* existing_node = CatalogTreeAdapter::rbtree_find_string(packs_by_id, spec.pack_id, &corrupt);
    if (corrupt) {
        if (out_error) *out_error = "Native packs_by_id tree corrupt";
        return false;
    }
    void* pack_ptr = CatalogTreeAdapter::rbtree_node_ptr_value(existing_node);

    size_t pack_idx = pack_count;
    for (size_t i = 0; i < pack_count; ++i) {
        std::string id;
        if (CatalogTreeAdapter::read_host_string(bindings::PackView(packs_order.begin[i], b).id_ptr(), &id) &&
            id == spec.pack_id) {
            pack_idx = i;
            break;
        }
    }

    if (!pack_ptr) {
        std::lock_guard lock(data_mutex_);
        if (retained_catalogues_.size() >= kMaxSessionSongs * 2 + kMaxSessionPacks) {
            if (out_error) *out_error = "Session retained native catalogue budget reached";
            return false;
        }

        auto temp = std::make_unique<TempCatalogue>();
        reinterpret_cast<void (*)(void*)>(native_helpers_.catalogue_ctor)(temp->bytes);

        const std::string doc = wrap_json_array_doc(safe_spec.pack_json, "packs");
        const std::string* prev = temp_packlist_override();
        temp_packlist_override() = &doc;
        reinterpret_cast<void (*)(void*)>(native_helpers_.pack_parser)(temp->bytes);
        temp_packlist_override() = prev;

        void* parsed_node = CatalogTreeAdapter::rbtree_find_string(
            CatalogTreeAdapter::packs_by_id(temp->bytes, b), spec.pack_id);
        if (!parsed_node) {
            if (out_error) *out_error = "Native pack parser did not produce pack '" + spec.pack_id + "'";
            return false;
        }
        pack_ptr = CatalogTreeAdapter::rbtree_node_ptr_value(parsed_node);
        retained_catalogues_.push_back(std::move(temp));

        CatalogTreeAdapter::append_pointer_retiring_old(
            packs_order, pack_count, pack_ptr, host_operator_new_, retired_pack_buffers_);

        HostStringPtrPair pair(spec.pack_id, pack_ptr);
        reinterpret_cast<void* (*)(void*, const void*, const void*)>(
            native_helpers_.pack_id_insert)(&packs_by_id, &pair, &pair);

        if (!is_reserved_pack) {
            created_custom_pack_ptrs_.insert(pack_ptr);
            refresh_custom_entry_flags_locked();
        }

        pack_idx = pack_count;
        ++pack_count;
    }

    /* Activate custom-pack ownership tracking ONLY for non-official Pack* created by LiveCatalogService
       (supports both first registration and mod hot-reload while never unlocking any official pack). */
    if (pack_ptr && !is_reserved_pack) {
        std::lock_guard lock(data_mutex_);
        if (created_custom_pack_ptrs_.find(pack_ptr) != created_custom_pack_ptrs_.end()) {
            custom_pack_ids_.insert(safe_spec.pack_id);
            retained_custom_pack_ptrs_.insert(pack_ptr);
            custom_pack_ptrs_by_id_[safe_spec.pack_id].insert(pack_ptr);
            refresh_custom_entry_flags_locked();
        }
    }

    /* Optional positional placement (after_pack_id / before_pack_id) */
    size_t final_idx = pack_idx;
    if (!spec.after_pack_id.empty() && pack_idx < pack_count) {
        size_t after_idx = pack_count;
        size_t before_idx = pack_count;
        for (size_t i = 0; i < pack_count; ++i) {
            std::string id;
            if (CatalogTreeAdapter::read_host_string(bindings::PackView(packs_order.begin[i], b).id_ptr(), &id)) {
                if (id == spec.after_pack_id) after_idx = i;
                if (!spec.before_pack_id.empty() && id == spec.before_pack_id) before_idx = i;
            }
        }
        if (after_idx < pack_count && (spec.before_pack_id.empty() || after_idx < before_idx)) {
            if (pack_idx != after_idx + 1) {
                void* p = packs_order.begin[pack_idx];
                std::memmove(packs_order.begin + pack_idx,
                             packs_order.begin + pack_idx + 1,
                             (pack_count - pack_idx - 1) * sizeof(void*));
                if (pack_idx < after_idx) --after_idx;
                const size_t dst = after_idx + 1;
                std::memmove(packs_order.begin + dst + 1,
                             packs_order.begin + dst,
                             (pack_count - dst - 1) * sizeof(void*));
                packs_order.begin[dst] = p;
                final_idx = dst;
            }
        }
    }

    /* Reassign sequential 1-based ordinals at Pack+0 so native comparators never collide */
    for (size_t i = 0; i < pack_count; ++i) {
        bindings::PackView(packs_order.begin[i], b).set_ordinal(static_cast<uint32_t>(i + 1));
    }

    {
        std::ostringstream oss;
        oss << "Hot-registered live Pack '" << spec.pack_id << "' ptr=" << pack_ptr
            << " order_idx=" << final_idx << " (total packs=" << pack_count << ")";
        log(ARK_LOG_INFO, oss.str());
    }
    return true;
}

bool LiveCatalogService::hot_unregister_pack(std::string_view owner_mod_id,
                                             std::string_view pack_id,
                                             bool cascade_songs,
                                             std::string* out_error) {
    const std::string owner_copy(owner_mod_id);
    const std::string pid_copy(pack_id);
    return run_on_gl_thread([this, owner_copy, pid_copy, cascade_songs](std::string* err) {
        return hot_unregister_pack_gl(owner_copy, pid_copy, cascade_songs, err);
    }, out_error);
}

bool LiveCatalogService::hot_unregister_pack_gl(std::string_view owner_mod_id,
                                                std::string_view pack_id,
                                                bool cascade_songs,
                                                std::string* out_error) {
    if (pack_id.empty() || is_reserved_official_pack_id(pack_id)) {
        if (out_error) *out_error = "Refused: cannot unregister official or reserved pack_id";
        return false;
    }
    const std::string pid(pack_id);
    std::vector<std::string> pack_songs;
    {
        std::lock_guard lock(data_mutex_);
        auto pit = registered_packs_.find(pid);
        if (pit == registered_packs_.end()) {
            if (out_error) *out_error = "Custom pack '" + pid + "' is not hot-registered";
            return false;
        }
        if (!owner_mod_id.empty() && !pit->second.owner_mod_id.empty() &&
            pit->second.owner_mod_id != owner_mod_id) {
            if (out_error) *out_error = "Refused: pack '" + pid + "' is owned by another mod";
            return false;
        }
        for (const auto& [sid, rec] : active_songs_) {
            if (rec && rec->spec.pack_id == pid) pack_songs.push_back(sid);
        }
    }
    if (!pack_songs.empty() && !cascade_songs) {
        if (out_error) {
            *out_error = "Pack '" + pid + "' still contains custom songs (pass cascade_songs=true to remove them)";
        }
        return false;
    }
    if (!pack_songs.empty()) {
        const auto unreg = hot_unregister_songs_gl(pack_songs);
        if (!unreg.failed.empty()) {
            if (out_error) *out_error = unreg.failed.front().second;
            return false;
        }
    }

    std::unordered_set<const void*> pack_ptrs;
    {
        std::lock_guard lock(data_mutex_);
        if (auto it = custom_pack_ptrs_by_id_.find(pid); it != custom_pack_ptrs_by_id_.end()) {
            pack_ptrs = it->second;
            for (const void* p : pack_ptrs) retained_custom_pack_ptrs_.erase(p);
            custom_pack_ptrs_by_id_.erase(it);
        }
        custom_pack_ids_.erase(pid);
        registered_packs_.erase(pid);
        refresh_custom_entry_flags_locked();
        unmount_pack_cover_vfs_locked(pid);
        restore_queue_.erase(
            std::remove_if(restore_queue_.begin(), restore_queue_.end(),
                           [&](const LiveSongSpec& s) { return s.pack_id == pid; }),
            restore_queue_.end());
    }
    if (catalog_) catalog_->set_custom_pack_category(pid, "");

    void* list = current_native_catalogue();
    if (hooks_installed_ && file_utils_hooked_ && list) {
        const auto& b = bindings_.get();
        auto& packs_order = CatalogTreeAdapter::packs_order(list, b);
        auto& packs_by_id = CatalogTreeAdapter::packs_by_id(list, b);
        size_t pack_count = 0;
        if (CatalogTreeAdapter::safe_vector_size(packs_order, 4096, &pack_count)) {
            std::vector<void*> remaining;
            remaining.reserve(pack_count);
            for (size_t i = 0; i < pack_count; ++i) {
                void* p = packs_order.begin[i];
                std::string cur_id;
                const bool id_match = CatalogTreeAdapter::read_host_string(bindings::PackView(p, b).id_ptr(), &cur_id) && cur_id == pid;
                if (id_match || pack_ptrs.count(p) != 0) continue;
                remaining.push_back(p);
            }
            if (remaining.size() != pack_count) {
                const HostPointerVector new_vec = CatalogTreeAdapter::alloc_pointer_vector(remaining, host_operator_new_);
                HostRbTree new_pack_tree{};
                for (size_t i = 0; i < remaining.size(); ++i) {
                    bindings::PackView pv(remaining[i], b);
                    pv.set_ordinal(static_cast<uint32_t>(i + 1));
                    std::string rid;
                    if (CatalogTreeAdapter::read_host_string(pv.id_ptr(), &rid)) {
                        HostStringPtrPair pair(rid, remaining[i]);
                        reinterpret_cast<void* (*)(void*, const void*, const void*)>(
                            native_helpers_.pack_id_insert)(&new_pack_tree, &pair, &pair);
                    }
                }
                std::lock_guard lock(data_mutex_);
                auto old = std::unique_ptr<LiveCatalogService::RetiredIndices, LiveCatalogService::RetiredIndicesDeleter>(new RetiredIndices());
                old->indices.order = packs_order;
                CatalogTreeAdapter::move_rbtree(old->indices.ids, packs_by_id);
                packs_order = new_vec;
                CatalogTreeAdapter::move_rbtree(packs_by_id, new_pack_tree);
                retired_indices_.push_back(std::move(old));
                ++index_swaps_;
            }
        }
        {
            std::lock_guard lock(view_mutex_);
            if (selected_pack_ && pack_ptrs.count(selected_pack_) != 0) {
                selected_pack_ = nullptr;
            }
            if (last_view_.pack && pack_ptrs.count(last_view_.pack) != 0) {
                last_view_.pack = nullptr;
            }
        }
        (void)refresh_song_list_gl();
    }
    log(ARK_LOG_INFO, "Hot-unregistered live Pack '" + pid + "'");
    return true;
}

bool LiveCatalogService::hot_update_pack(const LivePackUpdateSpec& patch, std::string* out_error) {
    return run_on_gl_thread([this, patch](std::string* err) {
        return hot_update_pack_gl(patch, err);
    }, out_error);
}

bool LiveCatalogService::hot_update_pack_gl(const LivePackUpdateSpec& patch, std::string* out_error) {
    if (patch.pack_id.empty() || is_reserved_official_pack_id(patch.pack_id)) {
        if (out_error) *out_error = "Refused: cannot update official or reserved pack_id";
        return false;
    }
    LivePackSpec updated;
    {
        std::lock_guard lock(data_mutex_);
        auto pit = registered_packs_.find(patch.pack_id);
        if (pit == registered_packs_.end()) {
            if (out_error) *out_error = "Custom pack '" + patch.pack_id + "' is not hot-registered";
            return false;
        }
        if (!patch.owner_mod_id.empty() && !pit->second.owner_mod_id.empty() &&
            pit->second.owner_mod_id != patch.owner_mod_id) {
            if (out_error) *out_error = "Refused: pack '" + patch.pack_id + "' is owned by another mod";
            return false;
        }
        updated = pit->second;
    }

    const bool json_changed = !patch.pack_json.empty() && patch.pack_json != updated.pack_json;
    if (!patch.pack_json.empty()) {
        auto normalized = normalize_live_pack_json(patch.pack_json, patch.pack_id, out_error);
        if (!normalized) return false;
        updated.pack_json = std::move(*normalized);
    }
    if (!patch.cover_path.empty()) updated.cover_path = patch.cover_path;
    if (patch.custom_category.has_value()) updated.custom_category = *patch.custom_category;
    if (!patch.after_pack_id.empty()) updated.after_pack_id = patch.after_pack_id;
    if (!patch.before_pack_id.empty()) updated.before_pack_id = patch.before_pack_id;

    {
        std::lock_guard lock(data_mutex_);
        registered_packs_[updated.pack_id] = updated;
        if (!patch.cover_path.empty()) {
            mount_pack_cover_vfs_locked(updated.pack_id, updated.cover_path);
        }
    }
    if (catalog_ && patch.custom_category.has_value()) {
        catalog_->set_custom_pack_category(updated.pack_id, *patch.custom_category);
    }
    if (!patch.cover_path.empty() && invalidate_pack_cover_cache_) invalidate_pack_cover_cache_();

    void* list = current_native_catalogue();
    if (!hooks_installed_ || !file_utils_hooked_ || !list) {
        return true;
    }

    const auto& b = bindings_.get();
    auto& packs_order = CatalogTreeAdapter::packs_order(list, b);
    auto& packs_by_id = CatalogTreeAdapter::packs_by_id(list, b);
    size_t pack_count = 0;
    if (!CatalogTreeAdapter::safe_vector_size(packs_order, 4096, &pack_count)) {
        if (out_error) *out_error = "Native packs_order layout mismatch";
        return false;
    }

    if (json_changed) {
        auto temp = std::make_unique<TempCatalogue>();
        reinterpret_cast<void (*)(void*)>(native_helpers_.catalogue_ctor)(temp->bytes);
        const std::string doc = wrap_json_array_doc(updated.pack_json, "packs");
        const std::string* prev = temp_packlist_override();
        temp_packlist_override() = &doc;
        reinterpret_cast<void (*)(void*)>(native_helpers_.pack_parser)(temp->bytes);
        temp_packlist_override() = prev;

        void* parsed_node = CatalogTreeAdapter::rbtree_find_string(
            CatalogTreeAdapter::packs_by_id(temp->bytes, b), updated.pack_id);
        if (!parsed_node) {
            if (out_error) *out_error = "Native pack parser failed on updated pack_json";
            return false;
        }
        void* new_pack_ptr = CatalogTreeAdapter::rbtree_node_ptr_value(parsed_node);
        std::lock_guard lock(data_mutex_);
        retained_catalogues_.push_back(std::move(temp));
        created_custom_pack_ptrs_.insert(new_pack_ptr);
        retained_custom_pack_ptrs_.insert(new_pack_ptr);
        custom_pack_ptrs_by_id_[updated.pack_id].insert(new_pack_ptr);
        refresh_custom_entry_flags_locked();

        for (size_t i = 0; i < pack_count; ++i) {
            std::string cur_id;
            if (CatalogTreeAdapter::read_host_string(bindings::PackView(packs_order.begin[i], b).id_ptr(), &cur_id) &&
                cur_id == updated.pack_id) {
                packs_order.begin[i] = new_pack_ptr;
                break;
            }
        }
        if (void* existing = CatalogTreeAdapter::rbtree_find_string(packs_by_id, updated.pack_id)) {
            CatalogTreeAdapter::set_rbtree_node_ptr_value(existing, new_pack_ptr);
        }
        for (const auto& [_, rec] : active_songs_) {
            if (rec && rec->native_song && rec->spec.pack_id == updated.pack_id) {
                bindings::SongView(rec->native_song, b).set_pack(new_pack_ptr);
            }
        }
    }

    if (!patch.after_pack_id.empty() || !patch.before_pack_id.empty()) {
        (void)hot_register_pack_gl(updated, out_error);
    }
    (void)refresh_song_list_gl();
    return true;
}

bool LiveCatalogService::move_custom_song(std::string_view owner_mod_id,
                                          std::string_view song_id,
                                          std::string_view target_pack_id,
                                          std::string* out_error) {
    const std::string owner_copy(owner_mod_id);
    const std::string sid_copy(song_id);
    const std::string pid_copy(target_pack_id);
    return run_on_gl_thread([this, owner_copy, sid_copy, pid_copy](std::string* err) {
        return move_custom_song_gl(owner_copy, sid_copy, pid_copy, err);
    }, out_error);
}

bool LiveCatalogService::move_custom_song_gl(std::string_view owner_mod_id,
                                             std::string_view song_id,
                                             std::string_view target_pack_id,
                                             std::string* out_error) {
    if (song_id.empty() || is_official_song_id(song_id)) {
        if (out_error) *out_error = "Refused: cannot move an official song";
        return false;
    }
    if (target_pack_id.empty() || is_reserved_official_pack_id(target_pack_id)) {
        if (out_error) *out_error = "Refused: target pack must be a non-official custom pack";
        return false;
    }

    const std::string sid(song_id);
    const std::string tpid(target_pack_id);
    std::shared_ptr<RetainedSong> rec;
    {
        std::lock_guard lock(data_mutex_);
        auto sit = active_songs_.find(sid);
        if (sit == active_songs_.end() || !sit->second) {
            if (out_error) *out_error = "Song '" + sid + "' is not hot-registered";
            return false;
        }
        if (!owner_mod_id.empty() && !sit->second->spec.owner_mod_id.empty() &&
            sit->second->spec.owner_mod_id != owner_mod_id) {
            if (out_error) *out_error = "Refused: song '" + sid + "' is owned by another mod";
            return false;
        }
        if (registered_packs_.find(tpid) == registered_packs_.end()) {
            if (out_error) *out_error = "Target custom pack '" + tpid + "' is not hot-registered";
            return false;
        }
        rec = sit->second;
    }

    auto rewritten_json = rewrite_live_song_pack_json(rec->spec.song_json, sid, tpid, out_error);
    if (!rewritten_json) return false;

    void* list = current_native_catalogue();
    if (hooks_installed_ && file_utils_hooked_ && list && rec->native_song) {
        const auto& b = bindings_.get();
        auto& packs_by_id = CatalogTreeAdapter::packs_by_id(list, b);
        bool corrupt = false;
        void* pack_node = CatalogTreeAdapter::rbtree_find_string(packs_by_id, tpid, &corrupt);
        if (!pack_node || corrupt) {
            if (out_error) *out_error = "Target custom pack '" + tpid + "' not present in live PackList";
            return false;
        }
        void* target_pack_ptr = CatalogTreeAdapter::rbtree_node_ptr_value(pack_node);
        bindings::SongView(rec->native_song, b).set_pack(target_pack_ptr);
    }

    {
        std::lock_guard lock(data_mutex_);
        rec->spec.pack_id = tpid;
        rec->spec.song_json = std::move(*rewritten_json);
    }
    if (hooks_installed_ && list) {
        (void)refresh_song_list_gl();
    }
    log(ARK_LOG_INFO, "Moved custom Song '" + sid + "' to Pack '" + tpid + "'");
    return true;
}

bool LiveCatalogService::set_pack_cover(std::string_view owner_mod_id,
                                        std::string_view pack_id,
                                        std::string_view host_image_path,
                                        std::string* out_error) {
    const std::string owner_copy(owner_mod_id);
    const std::string pid_copy(pack_id);
    const std::string img_copy(host_image_path);
    return run_on_gl_thread([this, owner_copy, pid_copy, img_copy](std::string* err) {
        return set_pack_cover_gl(owner_copy, pid_copy, img_copy, err);
    }, out_error);
}

bool LiveCatalogService::set_pack_cover_gl(std::string_view owner_mod_id,
                                           std::string_view pack_id,
                                           std::string_view host_image_path,
                                           std::string* out_error) {
    if (pack_id.empty() || is_reserved_official_pack_id(pack_id)) {
        if (out_error) *out_error = "Refused: cannot override cover for official or reserved pack_id";
        return false;
    }
    const std::string pid(pack_id);
    {
        std::lock_guard lock(data_mutex_);
        auto pit = registered_packs_.find(pid);
        if (pit == registered_packs_.end()) {
            if (out_error) *out_error = "Custom pack '" + pid + "' is not hot-registered";
            return false;
        }
        if (!owner_mod_id.empty() && !pit->second.owner_mod_id.empty() &&
            pit->second.owner_mod_id != owner_mod_id) {
            if (out_error) *out_error = "Refused: pack '" + pid + "' is owned by another mod";
            return false;
        }
        pit->second.cover_path.assign(host_image_path);
        mount_pack_cover_vfs_locked(pid, host_image_path);
    }
    if (invalidate_pack_cover_cache_) invalidate_pack_cover_cache_();
    return true;
}

bool LiveCatalogService::hot_register_song(const LiveSongSpec& spec, std::string* out_error) {
    return run_on_gl_thread([this, spec](std::string* err) {
        return hot_register_song_gl(spec, err);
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

BatchCatalogResult LiveCatalogService::hot_register_songs_gl(const std::vector<LiveSongSpec>& specs) {
    BatchCatalogResult result;
    if (specs.empty()) return result;

    std::vector<LiveSongSpec> validated;
    validated.reserve(specs.size());
    std::set<std::string> seen_in_batch;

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
        /* Strict compliance guard: NEVER register or override an official song ID! */
        if (is_official_song_id(raw_spec.song_id)) {
            result.failed.emplace_back(
                raw_spec.song_id, "Refused: song_id '" + raw_spec.song_id + "' belongs to the official catalog");
            continue;
        }
        std::string norm_err;
        auto normalized = normalize_live_song_json(raw_spec.song_json, raw_spec.song_id, raw_spec.pack_id, &norm_err);
        if (!normalized) {
            result.failed.emplace_back(raw_spec.song_id, norm_err);
            continue;
        }
        LiveSongSpec safe_spec = raw_spec;
        safe_spec.song_json = std::move(*normalized);
        validated.push_back(std::move(safe_spec));
    }
    if (validated.empty()) return result;

    void* list = current_native_catalogue();
    if (!hooks_installed_ || !file_utils_hooked_ || !list) {
        /* Host simulation mode */
        std::vector<LiveSongSpec> host_ready;
        host_ready.reserve(validated.size());
        {
            std::lock_guard lock(data_mutex_);
            size_t projected = active_songs_.size();
            for (const auto& spec : validated) {
                if (active_songs_.count(spec.song_id)) {
                    result.failed.emplace_back(spec.song_id, "Song '" + spec.song_id + "' is already hot-registered");
                    continue;
                }
                if (projected >= kMaxSessionSongs) {
                    result.failed.emplace_back(spec.song_id, "Session custom song limit reached");
                    continue;
                }
                ++projected;
                host_ready.push_back(spec);
            }
        }
        std::vector<bool> prot_ok(host_ready.size(), true);
        if (online_isolator_ && !host_ready.empty()) {
            std::vector<std::pair<std::string, bool>> batch_prot;
            batch_prot.reserve(host_ready.size());
            for (const auto& s : host_ready) batch_prot.emplace_back(s.song_id, s.keep_local_scores);
            prot_ok = online_isolator_->register_protected_songs_batch(batch_prot);
        }
        std::lock_guard lock(data_mutex_);
        for (size_t i = 0; i < host_ready.size(); ++i) {
            const auto& spec = host_ready[i];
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
            active_songs_[spec.song_id] = entry;
            mount_song_vfs_locked(spec);
            result.succeeded_ids.push_back(spec.song_id);
        }
        if (!result.succeeded_ids.empty()) {
            ++index_swaps_;
            result.index_swaps = 1;
        }
        return result;
    }

    const auto& b = bindings_.get();
    const auto& lc = b.live_catalog;
    auto& songs_order = CatalogTreeAdapter::songs_order(list, b);
    auto& songs_by_id = CatalogTreeAdapter::songs_by_id(list, b);
    auto& packs_by_id = CatalogTreeAdapter::packs_by_id(list, b);

    size_t current_count = 0;
    if (!CatalogTreeAdapter::safe_vector_size(songs_order, kMaxLiveSongs, &current_count) || current_count == 0) {
        for (const auto& s : validated) {
            result.failed.emplace_back(s.song_id, "Native SongDatabase is not loaded yet");
        }
        return result;
    }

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
            void* pack_node = CatalogTreeAdapter::rbtree_find_string(packs_by_id, spec.pack_id, &corrupt);
            if (!pack_node || corrupt) {
                result.failed.emplace_back(
                    spec.song_id, "Target pack '" + spec.pack_id + "' is not registered in live PackList");
                continue;
            }
            pack_ptr = CatalogTreeAdapter::rbtree_node_ptr_value(pack_node);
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

        const std::string* prev = temp_songlist_override();
        temp_songlist_override() = &doc;
        reinterpret_cast<void (*)(void*)>(native_helpers_.song_parser)(out_temp->bytes);
        temp_songlist_override() = prev;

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
                const std::string key = "custombg_" + spec.song_id + "_" + spec.revision;
                set_bg_field(sview.bg_ptr(), key);
                std::string inv;
                if (CatalogTreeAdapter::read_host_string(sview.bg_inverse_ptr(), &inv) &&
                    has_prefix(inv, "custombg_" + spec.song_id)) {
                    set_bg_field(sview.bg_inverse_ptr(), key);
                }
            }
            for (uint32_t rc = 0; rc < 5; ++rc) {
                if (const auto diff = sview.difficulty_at(rc)) {
                    std::string dkey;
                    if (spec.background_files.count(static_cast<int32_t>(rc)) != 0) {
                        dkey = "custombg_" + spec.song_id + "_" + spec.revision + "_d" + std::to_string(rc);
                    } else if (!spec.background_filename.empty()) {
                        dkey = "custombg_" + spec.song_id + "_" + spec.revision;
                    }
                    if (!dkey.empty()) {
                        set_bg_field(diff.bg_ptr(), dkey);
                        std::string dinv;
                        if (CatalogTreeAdapter::read_host_string(diff.bg_inverse_ptr(), &dinv) &&
                            has_prefix(dinv, "custombg_" + spec.song_id)) {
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
    {
        std::lock_guard lock(data_mutex_);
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
            retained_songs_by_ptr_[item.native_song] = retained_song;
            const bindings::SongView sview(item.native_song, b);
            for (uint32_t rc = 0; rc < 5; ++rc) {
                if (void* diff = sview.difficulty_at(rc).raw()) {
                    retained_diff_ptrs_.insert(diff);
                }
            }
            active_songs_[item.spec.song_id] = retained_song;
            mount_song_vfs_locked(item.spec);
            result.succeeded_ids.push_back(item.spec.song_id);
        }
        refresh_custom_entry_flags_locked();

        auto old = std::unique_ptr<LiveCatalogService::RetiredIndices, LiveCatalogService::RetiredIndicesDeleter>(new RetiredIndices());
        old->approx_bytes = fresh->approx_bytes;
        CatalogTreeAdapter::swap_song_indices(list, b, fresh->indices, old->indices);

        retired_index_bytes_ += old->approx_bytes;
        retired_indices_.push_back(std::move(old));
        ++index_swaps_;
        result.index_swaps = 1;
    }

    for (const auto& item : protected_items) {
        if (item.was_favorite) {
            ScopedGameString sid_gs(item.spec.song_id);
            reinterpret_cast<void (*)(void*, const void*)>(
                native_helpers_.favorite_add)(list, &sid_gs.value);
        }
    }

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
    {
        std::lock_guard lock(data_mutex_);
        for (const auto& id : song_ids) {
            if (!seen.insert(id).second) continue;
            auto it = active_songs_.find(id);
            if (it == active_songs_.end() || !it->second) {
                result.failed.emplace_back(id, "Song '" + id + "' is not hot-registered");
                continue;
            }
            targets.emplace_back(id, it->second);
        }
    }
    if (targets.empty()) return result;

    void* list = current_native_catalogue();
    std::vector<std::pair<std::string, std::shared_ptr<RetainedSong>>> native_targets;
    {
        std::lock_guard lock(data_mutex_);
        bool host_unregistered = false;
        for (auto& [id, rec] : targets) {
            if (!hooks_installed_ || !list || !rec->native_song) {
                rec->active = false;
                active_songs_.erase(id);
                unmount_song_vfs_locked(id);
                result.succeeded_ids.push_back(id);
                host_unregistered = true;
            } else {
                native_targets.emplace_back(id, rec);
            }
        }
        if (host_unregistered && native_targets.empty()) {
            ++index_swaps_;
            result.index_swaps = 1;
        }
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

    {
        std::lock_guard lock(data_mutex_);
        auto old = std::unique_ptr<LiveCatalogService::RetiredIndices, LiveCatalogService::RetiredIndicesDeleter>(new RetiredIndices());
        old->approx_bytes = fresh->approx_bytes;
        CatalogTreeAdapter::swap_song_indices(list, b, fresh->indices, old->indices);

        retired_index_bytes_ += old->approx_bytes;
        retired_indices_.push_back(std::move(old));
        ++index_swaps_;
        result.index_swaps = 1;

        for (const auto& [id, rec] : valid_native) {
            if (!actually_removed.count(rec->native_song)) {
                result.failed.emplace_back(id, "Song pointer not present in live songs_order");
                continue;
            }
            rec->active = false;
            active_songs_.erase(id);
            unmount_song_vfs_locked(id);
            result.succeeded_ids.push_back(id);
        }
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

bool LiveCatalogService::refresh_song_list() {
    std::string ignored;
    return run_on_gl_thread([this](std::string*) {
        return refresh_song_list_gl();
    }, &ignored);
}

bool LiveCatalogService::refresh_song_list_gl() {
    if (host_base_ == 0) return false;
    LastListView view;
    {
        std::lock_guard lock(view_mutex_);
        // Navigation can retain the list node after the screen has exited.
        if (!active_song_select_scene_) return false;
        view = last_view_;
    }
    if (!view.self) return false;
    const uint64_t now = frame_counter_.load(std::memory_order_relaxed);
    if (now > view.frame && (now - view.frame) > 3600) return false;

    void* list = current_native_catalogue();
    if (!list) return false;

    const auto& b = bindings_.get();
    const auto& live = CatalogTreeAdapter::songs_order(list, b);
    size_t n = 0;
    if (!CatalogTreeAdapter::safe_vector_size(live, 32768, &n)) return false;

    std::vector<ListRow> rows;
    rows.reserve(n);
    const bool has_existing_rows = !view.rating_class_by_song.empty();
    for (size_t i = 0; i < n; ++i) {
        void* song = live.begin[i];
        if (!song) continue;
        const bindings::SongView sview(song, b);
        if (view.pack && sview.pack().raw() != view.pack) {
            continue;
        }
        bool is_retained = false;
        int32_t rc = -1;
        {
            std::lock_guard lock(data_mutex_);
            auto it = retained_songs_by_ptr_.find(song);
            if (it != retained_songs_by_ptr_.end() && it->second) {
                is_retained = true;
                const uint32_t mask = effective_declared_mask(it->second->spec);
                if (view.rc <= 4 && (mask & (1u << view.rc)) != 0) {
                    rc = static_cast<int32_t>(view.rc);
                } else if (view.rc >= 3 && !view.pack) {
                    // In All Songs on BYD/ETR, omit songs that lack that difficulty.
                    continue;
                } else {
                    rc = it->second->spec.rating_class;
                }
            }
        }
        if (!is_retained) {
            auto rem = view.rating_class_by_song.find(song);
            if (rem != view.rating_class_by_song.end()) {
                rc = rem->second;
            } else if (has_existing_rows) {
                // Preserve the active view's filter (e.g. ETR/BYD or non-deleted songs)
                // instead of flooding all songs from SongDatabase::songs_order.
                continue;
            } else if (view.rc <= 4 && sview.difficulty_at(static_cast<size_t>(view.rc)) &&
                       sview.has_difficulty(static_cast<size_t>(view.rc))) {
                rc = static_cast<int32_t>(view.rc);
            } else if (view.rc < 3) {
                for (int32_t c = 0; c < 5; ++c) {
                    if (sview.difficulty_at(static_cast<size_t>(c)) &&
                        sview.has_difficulty(static_cast<size_t>(c))) {
                        rc = c;
                        break;
                    }
                }
            }
        }
        if (rc < 0 || rc > 4) continue;
        rows.push_back(ListRow{song, rc, 0});
    }

    RowVector row_vec{};
    if (!rows.empty()) {
        row_vec.begin = rows.data();
        row_vec.end = rows.data() + rows.size();
        row_vec.capacity = rows.data() + rows.size();
    }
    ScopedGameString empty_query("");
    invoke_list_update_hook(view.self, &row_vec, view.rc, view.filter, view.group, view.sort,
                            nullptr, view.special, view.pack, &empty_query.value, view.flag, view.order);
    return true;
}

CollisionReport LiveCatalogService::check_and_purge_collisions(const std::vector<std::string>& candidate_ids) {
    CollisionReport report;
    const auto official_ids = fetch_official_song_ids();

    std::vector<std::string> to_check = candidate_ids;
    if (to_check.empty()) {
        std::lock_guard lock(data_mutex_);
        for (const auto& kv : active_songs_) to_check.push_back(kv.first);
        for (const auto& r : restore_queue_) to_check.push_back(r.song_id);
        if (custom_charts_) {
            for (const auto& c : custom_charts_->charts()) to_check.push_back(c.song_id);
        }
    }

    std::set<std::string> unique_candidates(to_check.begin(), to_check.end());
    std::set<std::string> collided;

    void* list = current_native_catalogue();
    (void)list;
    for (const auto& id : unique_candidates) {
        if (official_ids.count(id) != 0) {
            collided.insert(id);
            continue;
        }
        if (online_isolator_ && online_isolator_->is_official_song(id)) {
            collided.insert(id);
            continue;
        }
        if (list) {
            bool corrupt = false;
            void* node = CatalogTreeAdapter::rbtree_find_string(
                CatalogTreeAdapter::songs_by_id(list, bindings_.get()), id, &corrupt);
            if (node && !corrupt) {
                std::lock_guard lock(data_mutex_);
                auto it = active_songs_.find(id);
                if (it == active_songs_.end() || !it->second ||
                    CatalogTreeAdapter::rbtree_node_ptr_value(node) != it->second->native_song) {
                    collided.insert(id);
                }
            }
        }
    }

    if (collided.empty()) return report;

    report.collided_ids.assign(collided.begin(), collided.end());
    {
        std::lock_guard lock(data_mutex_);
        collision_count_ += static_cast<uint32_t>(collided.size());
        restore_queue_.erase(
            std::remove_if(restore_queue_.begin(), restore_queue_.end(),
                           [&](const LiveSongSpec& s) { return collided.count(s.song_id) != 0; }),
            restore_queue_.end());
    }

    /* Evict colliding custom entries from active live registration & VFS in one batch, preserving official songs */
    std::vector<std::string> active_evictions;
    {
        std::lock_guard lock(data_mutex_);
        for (const auto& id : report.collided_ids) {
            if (active_songs_.count(id) != 0) active_evictions.push_back(id);
        }
    }
    if (!active_evictions.empty()) {
        (void)hot_unregister_songs(active_evictions);
    }
    if (online_isolator_) {
        for (const auto& id : report.collided_ids) {
            online_isolator_->unregister_protected_song(id);
        }
    }

    std::ostringstream oss;
    oss << "Detected " << report.collided_ids.size()
        << " custom song ID collision(s) with official catalog (evicted custom entries): ";
    for (size_t i = 0; i < report.collided_ids.size(); ++i) {
        if (i > 0) oss << ", ";
        oss << report.collided_ids[i];
    }
    report.summary = oss.str();
    log(ARK_LOG_WARN, report.summary);
    notify_collisions(report);
    return report;
}

void LiveCatalogService::notify_collisions(const CollisionReport& report) const {
    std::vector<CollisionNoticeCallback> cbs;
    {
        std::lock_guard lock(listeners_mutex_);
        for (const auto& l : collision_listeners_) cbs.push_back(l.cb);
    }
    for (const auto& cb : cbs) {
        if (cb) cb(report);
    }
}

uint64_t LiveCatalogService::on_custom_favorite_click(std::string owner_mod_id,
                                                      FavoriteClickCallback cb,
                                                      int32_t priority) {
    if (!cb) return 0;
    std::lock_guard lock(listeners_mutex_);
    const uint64_t h = next_listener_handle_++;
    favorite_listeners_.push_back(FavoriteListener{h, std::move(owner_mod_id), priority, std::move(cb)});
    std::stable_sort(favorite_listeners_.begin(), favorite_listeners_.end(),
                     [](const FavoriteListener& a, const FavoriteListener& b) {
                         return a.priority > b.priority;
                     });
    return h;
}

bool LiveCatalogService::unregister_favorite_click(uint64_t handle) {
    std::lock_guard lock(listeners_mutex_);
    const auto before = favorite_listeners_.size();
    favorite_listeners_.erase(
        std::remove_if(favorite_listeners_.begin(), favorite_listeners_.end(),
                       [handle](const FavoriteListener& l) { return l.handle == handle; }),
        favorite_listeners_.end());
    return favorite_listeners_.size() != before;
}

uint64_t LiveCatalogService::on_custom_cell_update(std::string owner_mod_id,
                                                   CellUpdateCallback cb,
                                                   int32_t priority) {
    if (!cb) return 0;
    std::lock_guard lock(listeners_mutex_);
    const uint64_t h = next_listener_handle_++;
    cell_listeners_.push_back(CellListener{h, std::move(owner_mod_id), priority, std::move(cb)});
    std::stable_sort(cell_listeners_.begin(), cell_listeners_.end(),
                     [](const CellListener& a, const CellListener& b) {
                         return a.priority > b.priority;
                     });
    return h;
}

bool LiveCatalogService::unregister_cell_update(uint64_t handle) {
    std::lock_guard lock(listeners_mutex_);
    const auto before = cell_listeners_.size();
    cell_listeners_.erase(
        std::remove_if(cell_listeners_.begin(), cell_listeners_.end(),
                       [handle](const CellListener& l) { return l.handle == handle; }),
        cell_listeners_.end());
    return cell_listeners_.size() != before;
}

uint64_t LiveCatalogService::on_collision_notice(std::string owner_mod_id, CollisionNoticeCallback cb) {
    if (!cb) return 0;
    std::lock_guard lock(listeners_mutex_);
    const uint64_t h = next_listener_handle_++;
    collision_listeners_.push_back(CollisionListener{h, std::move(owner_mod_id), std::move(cb)});
    return h;
}

bool LiveCatalogService::unregister_collision_notice(uint64_t handle) {
    std::lock_guard lock(listeners_mutex_);
    const auto before = collision_listeners_.size();
    collision_listeners_.erase(
        std::remove_if(collision_listeners_.begin(), collision_listeners_.end(),
                       [handle](const CollisionListener& l) { return l.handle == handle; }),
        collision_listeners_.end());
    return collision_listeners_.size() != before;
}

void LiveCatalogService::unregister_mod(std::string_view mod_id) {
    if (mod_id.empty()) return;
    {
        std::lock_guard lock(listeners_mutex_);
        favorite_listeners_.erase(
            std::remove_if(favorite_listeners_.begin(), favorite_listeners_.end(),
                           [mod_id](const FavoriteListener& l) { return l.owner_mod_id == mod_id; }),
            favorite_listeners_.end());
        cell_listeners_.erase(
            std::remove_if(cell_listeners_.begin(), cell_listeners_.end(),
                           [mod_id](const CellListener& l) { return l.owner_mod_id == mod_id; }),
            cell_listeners_.end());
        collision_listeners_.erase(
            std::remove_if(collision_listeners_.begin(), collision_listeners_.end(),
                           [mod_id](const CollisionListener& l) { return l.owner_mod_id == mod_id; }),
            collision_listeners_.end());
    }

    std::vector<std::string> owned_songs;
    {
        std::lock_guard lock(data_mutex_);
        for (const auto& kv : active_songs_) {
            if (kv.second && kv.second->spec.owner_mod_id == mod_id) {
                owned_songs.push_back(kv.first);
            }
        }
        restore_queue_.erase(
            std::remove_if(restore_queue_.begin(), restore_queue_.end(),
                           [mod_id](const LiveSongSpec& s) { return s.owner_mod_id == mod_id; }),
            restore_queue_.end());
        for (auto pit = registered_packs_.begin(); pit != registered_packs_.end();) {
            if (pit->second.owner_mod_id == mod_id) {
                unmount_pack_cover_vfs_locked(pit->first);
                custom_pack_ids_.erase(pit->first);
                auto ptrs_it = custom_pack_ptrs_by_id_.find(pit->first);
                if (ptrs_it != custom_pack_ptrs_by_id_.end()) {
                    for (const void* p : ptrs_it->second) {
                        retained_custom_pack_ptrs_.erase(p);
                    }
                    custom_pack_ptrs_by_id_.erase(ptrs_it);
                }
                pit = registered_packs_.erase(pit);
            } else {
                ++pit;
            }
        }
        refresh_custom_entry_flags_locked();
    }
    if (!owned_songs.empty()) {
        (void)hot_unregister_songs(owned_songs);
    }
}

LiveCatalogStatus LiveCatalogService::status() const {
    LiveCatalogStatus st;
    st.hooks_installed = hooks_installed_;
    st.file_utils_hooked = file_utils_hooked_;
    {
        std::lock_guard lock(view_mutex_);
        st.has_active_list_view = (last_view_.self != nullptr);
    }
    {
        std::lock_guard lock(data_mutex_);
        st.active_custom_songs = static_cast<uint32_t>(active_songs_.size());
        st.active_custom_packs = static_cast<uint32_t>(registered_packs_.size());
        st.retired_index_bytes = retired_index_bytes_;
        st.collision_count = collision_count_;
        st.index_swaps = index_swaps_;
    }
    if (void* list = current_native_catalogue()) {
        const auto& b = bindings_.get();
        size_t sc = 0, pc = 0;
        const bool songs_ok = CatalogTreeAdapter::safe_vector_size(
            CatalogTreeAdapter::songs_order(list, b), 32768, &sc);
        const bool packs_ok = CatalogTreeAdapter::safe_vector_size(
            CatalogTreeAdapter::packs_order(list, b), 4096, &pc);
        if (songs_ok) {
            st.live_song_count = static_cast<uint32_t>(sc);
        }
        if (packs_ok) {
            st.live_pack_count = static_cast<uint32_t>(pc);
        }
        st.catalogue_ready = songs_ok && packs_ok && sc > 0 && pc > 0 &&
                             (!hooks_installed_ || stable_catalogue_frames_.load(std::memory_order_acquire) >= 90);
    }
    return st;
}

std::vector<std::string> LiveCatalogService::list_live_custom_song_ids() const {
    std::lock_guard lock(data_mutex_);
    std::vector<std::string> ids;
    ids.reserve(active_songs_.size());
    for (const auto& kv : active_songs_) ids.push_back(kv.first);
    return ids;
}

std::vector<std::string> LiveCatalogService::list_live_custom_pack_ids() const {
    std::lock_guard lock(data_mutex_);
    std::vector<std::string> ids;
    ids.reserve(registered_packs_.size());
    for (const auto& kv : registered_packs_) ids.push_back(kv.first);
    return ids;
}

std::optional<std::string> LiveCatalogService::resolve_custom_aff_path(
    std::string_view song_id, int32_t rating_class) const {
    std::lock_guard lock(data_mutex_);
    auto it = active_songs_.find(std::string(song_id));
    if (it == active_songs_.end() || !it->second) return std::nullopt;
    const auto& s = it->second->spec;
    return join_path(s.directory, resolve_aff_file_for_rc(s, rating_class));
}

std::optional<std::string> LiveCatalogService::resolve_custom_jacket_path(
    std::string_view song_id, int32_t rating_class, bool small_img) const {
    std::lock_guard lock(data_mutex_);
    auto it = active_songs_.find(std::string(song_id));
    if (it == active_songs_.end() || !it->second) return std::nullopt;
    const auto& s = it->second->spec;
    return join_path(s.directory, resolve_jacket_file_for_rc(s, rating_class, small_img));
}

std::optional<std::string> LiveCatalogService::resolve_custom_audio_path(
    std::string_view song_id, int32_t rating_class, bool preview) const {
    std::lock_guard lock(data_mutex_);
    auto it = active_songs_.find(std::string(song_id));
    if (it == active_songs_.end() || !it->second) return std::nullopt;
    const auto& s = it->second->spec;
    return join_path(s.directory, resolve_audio_file_for_rc(s, rating_class, preview));
}

std::optional<std::string> LiveCatalogService::get_custom_song_pack_id(std::string_view song_id) const {
    std::lock_guard lock(data_mutex_);
    auto it = active_songs_.find(std::string(song_id));
    if (it == active_songs_.end() || !it->second) return std::nullopt;
    return it->second->spec.pack_id;
}

/* ==================== Scoped Custom-Song Native Hook Handlers ==================== */

bool LiveCatalogService::handle_get_string_override(std::string_view /*path*/, std::string* /*out_text*/) const {
    return false;
}

bool LiveCatalogService::handle_pack_image_path(void* pack, std::string* out_path) const {
    if (!pack || !out_path || !has_custom_packs_.load(std::memory_order_acquire)) return false;
    const auto id = bindings::PackView(pack, bindings_.get()).id_view();
    if (!id) return false;
    std::lock_guard lock(data_mutex_);
    if (!created_custom_pack_ptrs_.contains(pack)) return false;
    const auto entry = registered_packs_.find(std::string(*id));
    if (entry == registered_packs_.end() || entry->second.cover_path.empty()) return false;
    *out_path = entry->second.cover_path;
    return true;
}

bool LiveCatalogService::is_registered_custom_pack(std::string_view pack_id) const {
    if (!has_custom_packs_.load(std::memory_order_acquire) || is_reserved_official_pack_id(pack_id)) return false;
    std::lock_guard lock(data_mutex_);
    const std::string id(pack_id);
    return custom_pack_ids_.contains(id) && registered_packs_.contains(id);
}

bool LiveCatalogService::handle_aff_path(void* song, uint32_t rating_class, std::string* out_path) const {
    if (!song || !out_path || !has_retained_songs_.load(std::memory_order_acquire)) return false;
    std::lock_guard lock(data_mutex_);
    auto it = retained_songs_by_ptr_.find(song);
    if (it == retained_songs_by_ptr_.end() || !it->second) return false;
    const auto& s = it->second->spec;
    *out_path = join_path(s.directory, resolve_aff_file_for_rc(s, static_cast<int32_t>(rating_class)));
    return !out_path->empty();
}

bool LiveCatalogService::handle_jacket_path(void* song, uint32_t rating_class,
                                            bool small_img, std::string* out_path) const {
    if (!song || !out_path || !has_retained_songs_.load(std::memory_order_acquire)) return false;
    std::lock_guard lock(data_mutex_);
    auto it = retained_songs_by_ptr_.find(song);
    if (it == retained_songs_by_ptr_.end() || !it->second) return false;
    const auto& s = it->second->spec;
    *out_path = join_path(s.directory, resolve_jacket_file_for_rc(s, static_cast<int32_t>(rating_class), small_img));
    return !out_path->empty();
}

bool LiveCatalogService::handle_audio_path(void* song, uint32_t rating_class,
                                           bool preview, std::string* out_path) const {
    if (!song || !out_path || !has_retained_songs_.load(std::memory_order_acquire)) return false;
    std::lock_guard lock(data_mutex_);
    auto it = retained_songs_by_ptr_.find(song);
    if (it == retained_songs_by_ptr_.end() || !it->second) return false;
    const auto& s = it->second->spec;
    *out_path = join_path(s.directory, resolve_audio_file_for_rc(s, static_cast<int32_t>(rating_class), preview));
    return !out_path->empty();
}

bool LiveCatalogService::handle_difficulty(void* song, uint32_t rating_class, void** out_diff) const {
    if (!song || !out_diff || !has_retained_songs_.load(std::memory_order_acquire)) return false;
    std::lock_guard lock(data_mutex_);
    auto it = retained_songs_by_ptr_.find(song);
    if (it == retained_songs_by_ptr_.end() || !it->second) return false;
    const bindings::SongView sview(song, bindings_.get());
    const uint32_t declared = static_cast<uint32_t>(std::clamp(it->second->spec.rating_class, 0, 4));
    void* fallback = sview.difficulty_at(declared).raw();
    if (rating_class > 4) {
        *out_diff = fallback;
        return true;
    }
    void* want = sview.difficulty_at(rating_class).raw();
    *out_diff = want ? want : fallback;
    return true;
}

bool LiveCatalogService::handle_diff_unlocked(void* diff) const {
    if (!diff || !has_retained_diffs_.load(std::memory_order_acquire)) return false;
    std::lock_guard lock(data_mutex_);
    return retained_diff_ptrs_.find(diff) != retained_diff_ptrs_.end();
}

bool LiveCatalogService::handle_song_unlocked(void* song) const {
    if (!song || !has_retained_songs_.load(std::memory_order_acquire)) return false;
    std::lock_guard lock(data_mutex_);
    return retained_songs_by_ptr_.find(song) != retained_songs_by_ptr_.end();
}

bool LiveCatalogService::handle_song_download_status(void* song) const {
    if (!song || !has_retained_songs_.load(std::memory_order_acquire)) return false;
    std::lock_guard lock(data_mutex_);
    return retained_songs_by_ptr_.find(song) != retained_songs_by_ptr_.end();
}

bool LiveCatalogService::handle_pack_unlocked(const void* pack_id_str) const {
    if (!pack_id_str || !has_custom_packs_.load(std::memory_order_acquire)) return false;
    std::string pack_id;
    if (!CatalogTreeAdapter::read_host_string(pack_id_str, &pack_id) || pack_id.empty()) return false;
    std::lock_guard lock(data_mutex_);
    return custom_pack_ids_.find(pack_id) != custom_pack_ids_.end();
}

bool LiveCatalogService::handle_pack_ptr_unlocked(const void* pack_ptr) const {
    if (!pack_ptr || !has_custom_packs_.load(std::memory_order_acquire)) return false;
    std::lock_guard lock(data_mutex_);
    return retained_custom_pack_ptrs_.find(pack_ptr) != retained_custom_pack_ptrs_.end();
}

bool LiveCatalogService::handle_song_owned(const void* song_ptr) const {
    if (!song_ptr || !has_retained_songs_.load(std::memory_order_acquire)) return false;
    std::lock_guard lock(data_mutex_);
    return retained_songs_by_ptr_.find(const_cast<void*>(song_ptr)) != retained_songs_by_ptr_.end();
}

bool LiveCatalogService::handle_favorite_click(void* closure) const {
    if (!closure || !has_retained_songs_.load(std::memory_order_acquire)) return false;
    void* sel_pack = nullptr;
    {
        std::lock_guard lock(view_mutex_);
        sel_pack = selected_pack_;
        if (last_view_.self) {
            const_cast<LastListView&>(last_view_).frame = frame_counter_.load(std::memory_order_relaxed);
        }
    }
    const auto& b = bindings_.get();
    const auto cell_view = bindings::FavoriteClosureView(closure, b).cell();
    if (!cell_view || cell_view.flag_locked() != 0) {
        return false;
    }
    const auto song_view = cell_view.song();
    if (!song_view) return false;

    std::string song_id;
    std::string active_pack_id;
    bool is_active = false;
    {
        std::lock_guard lock(data_mutex_);
        auto it = retained_songs_by_ptr_.find(song_view.raw());
        if (it == retained_songs_by_ptr_.end() || !it->second) return false;
        song_id = it->second->spec.song_id;
        is_active = it->second->active;
        // Report the currently browsed pack ID (matching legacy `selected_pack == song->pack`),
        // or empty string when browsing "All Songs" / "Favorites" so mods can scope pack-only actions
        // (such as favorite-to-delete inside the custom `"test"` pack) without hijacking global favorites.
        if (sel_pack != nullptr && song_view.pack().raw() == sel_pack) {
            if (!CatalogTreeAdapter::read_host_string(bindings::PackView(sel_pack, b).id_ptr(), &active_pack_id)) {
                active_pack_id = it->second->spec.pack_id;
            }
        }
    }

    std::vector<FavoriteClickCallback> cbs;
    {
        std::lock_guard lock(listeners_mutex_);
        for (const auto& l : favorite_listeners_) cbs.push_back(l.cb);
    }
    for (const auto& cb : cbs) {
        if (cb && cb(song_id, active_pack_id, cell_view.raw(), is_active)) {
            return true; /* Consumed by Mod (e.g., delete confirmation dialog) */
        }
    }
    return false;
}

void LiveCatalogService::handle_cell_update_post(void* cell, void* song, int32_t rating_class) const {
    if (!cell || !song || !has_retained_songs_.load(std::memory_order_acquire)) return;
    std::string song_id;
    {
        std::lock_guard lock(data_mutex_);
        auto it = retained_songs_by_ptr_.find(song);
        if (it == retained_songs_by_ptr_.end() || !it->second) return;
        song_id = it->second->spec.song_id;
    }
    std::vector<CellUpdateCallback> cbs;
    {
        std::lock_guard lock(listeners_mutex_);
        for (const auto& l : cell_listeners_) cbs.push_back(l.cb);
    }
    for (const auto& cb : cbs) {
        if (cb) cb(song_id, rating_class, cell);
    }
}

void LiveCatalogService::handle_list_update_pre(void* self) {
    if (!self) return;
    std::lock_guard lock(view_mutex_);
    if (active_song_select_scene_) {
        selected_pack_ = bindings::SongListLayerView(self, bindings_.get()).selected_pack().raw();
    }
}

bool LiveCatalogService::clamp_list_rows_to_cell_pool(void* self,
                                                      const void* songs,
                                                      std::vector<ListRow>& out_rows) const {
    if (!self || !songs) return false;
    const size_t pool_cap = bindings::SongListLayerView(self, bindings_.get()).cell_pool_size();
    if (pool_cap == 0) return false;

    const auto& v = CatalogTreeAdapter::raw_vector_at_zero(songs);
    size_t words = 0;
    if (!CatalogTreeAdapter::safe_vector_size(v, 65536, &words) || (words % 2) != 0) return false;
    const size_t row_count = words / 2;
    if (row_count <= pool_cap) return false;

    const auto* src = reinterpret_cast<const ListRow*>(v.begin);
    std::vector<uint8_t> keep(row_count, 0);
    size_t kept = 0;
    {
        // Prioritize hot-registered custom songs so newly imported charts remain visible
        // immediately even before SongSelectScene recreates SongListLayer with a larger pool.
        std::lock_guard lock(data_mutex_);
        for (size_t i = 0; i < row_count && kept < pool_cap; ++i) {
            if (src[i].song && retained_songs_by_ptr_.find(src[i].song) != retained_songs_by_ptr_.end()) {
                keep[i] = 1;
                ++kept;
            }
        }
    }
    for (size_t i = 0; i < row_count && kept < pool_cap; ++i) {
        if (!keep[i]) {
            keep[i] = 1;
            ++kept;
        }
    }
    out_rows.clear();
    out_rows.reserve(kept);
    for (size_t i = 0; i < row_count; ++i) {
        if (keep[i]) out_rows.push_back(src[i]);
    }
    log(ARK_LOG_WARN,
        "Clamped SongListLayer::updateSongList rows from " + std::to_string(row_count) +
            " to preallocated cell pool capacity " + std::to_string(pool_cap) +
            " to prevent OOB crash (re-enter SongSelectScene to expand pool)");
    return true;
}

void LiveCatalogService::handle_list_update_post(void* self, void* songs, uint32_t rc, int32_t filter,
                                                 uint32_t group, uint32_t sort, int32_t special,
                                                 void* /*pack*/, bool flag, int32_t order) {
    if (!self) return;
    std::lock_guard lock(view_mutex_);
    if (!active_song_select_scene_) return;
    void* sel_pack = bindings::SongListLayerView(self, bindings_.get()).selected_pack().raw();
    selected_pack_ = sel_pack;
    last_view_.self = self;
    last_view_.rc = rc;
    last_view_.filter = filter;
    last_view_.group = group;
    last_view_.sort = sort;
    last_view_.special = special;
    last_view_.flag = flag;
    last_view_.order = order;
    last_view_.pack = sel_pack;
    last_view_.frame = frame_counter_.load(std::memory_order_relaxed);
    last_view_.rating_class_by_song.clear();

    if (songs) {
        const auto& v = CatalogTreeAdapter::raw_vector_at_zero(songs);
        size_t words = 0;
        if (CatalogTreeAdapter::safe_vector_size(v, 65536, &words)) {
            const size_t rows = words / 2;
            for (size_t i = 0; i < rows; ++i) {
                void* song = v.begin[2 * i];
                if (song) {
                    const int32_t row_rc = *reinterpret_cast<const int32_t*>(&v.begin[2 * i + 1]);
                    last_view_.rating_class_by_song[song] = row_rc;
                }
            }
        }
    }
}

void LiveCatalogService::handle_list_destroy(void* self) {
    std::lock_guard lock(view_mutex_);
    if (last_view_.self == self) {
        last_view_ = LastListView{};
        selected_pack_ = nullptr;
    }
}

} // namespace ark::runtime
