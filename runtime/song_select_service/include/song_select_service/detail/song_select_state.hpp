#pragma once

#include <atomic>

#include "game/views/memory_view.hpp"
#include "host/main_thread_dispatcher.hpp"
#include "song_select_service/song_select_service.hpp"

namespace ark::runtime {

using OnDiffChangedFn = void (*)(void* self, int32_t new_diff);
using SelectSongFn    = void (*)(void* self, void* song_ptr, int32_t diff, bool play_preview);
// Native observation and internal cleanup can run outside a mod activation.
// External writes are authorized here, including calls through legacy Lua aliases.
inline bool selection_write_allowed() {
    const auto& owner = core::current_owner();
    return !owner || owner->permits(ARK_CAP_SONG_SELECT);
}

using SongSelectedFn = void (*)(void* self, void* song_ptr, int32_t diff, int32_t game_mode,
                                void* map_step, bool confirm_play, bool arg6);

struct LaunchAttempt {
    // Only the synchronous call owns this guard. A preview has no request.
    AsyncRequest ticket;
    PlayLaunchRequest request;
    bool interrupted = false;

    bool submitting() const { return ticket && ticket.phase() == RequestPhase::Committed; }
};

struct LaunchPin {
    ILiveCatalogPort* catalog = nullptr;
    uint64_t handle = 0;
    ~LaunchPin();
};

struct LaunchRecord {
    AsyncRequest ticket;
    PlayLaunchRequest request;
    PlayLaunchOptions input;  // Re-evaluate the original input, never apply field modifiers twice.
    uint64_t catalog_revision = 0;
    uint64_t target_generation = 0;
    uint64_t options_token = 0;
    uint64_t run_id = 0;
    uint64_t request_id = 0;
    uint64_t partner_version = 0;
    uint64_t selection_seq = 0;
    uint64_t asset_revision = 0, cache_seq = 0, pinned_revision = 0;
    uint64_t source_generation = 0, root_generation = 0;
    std::string provider, asset_version;
    bool custom = false, queued_request = false;
    std::shared_ptr<LaunchPin> pin;
};

inline LaunchEntry target_of(const LaunchRecord& record) {
    return {record.target_generation, record.pinned_revision ? record.pinned_revision : record.catalog_revision, record.request.song_id, record.request.difficulty,
            record.run_id, record.request_id, record.selection_seq, record.asset_revision,
            record.provider, record.asset_version, record.source_generation, record.root_generation};
}

struct DisplayOverrideRecord {
    std::string mod_id;
    std::string song_id;
    SongDisplayOverride ov;
    core::OwnerToken activation = core::current_owner();
};

struct SelectionModel {
    std::string cur_song_id;
    std::string cur_pack_id;
    int32_t cur_difficulty = 2;
    PartnerSelection fallback_partner;
    uint64_t selection_seq = 0;
    SongSelectFilter filter{};
    SongSortKey sort_key = SongSortKey::Default;
    bool sort_ascending = true;
    bool notifying_selection = false;
    core::OwnerToken filter_owner, sort_owner;
    uint64_t revision = 1, last_catalog = 0, last_history = 0, last_selection = 0;
    bool programmatic = false;
};

struct DisplayOverrides {
    std::vector<DisplayOverrideRecord> display_overrides;
    std::string pres_title;
    std::string pres_artist;
    std::string pres_jacket;
};

struct NativeObjectResolver {
    void* active_scene = nullptr;
    bool scene_initialized = false;
    ArkNodeHandle root_handle = kInvalidNodeHandle;
    ArkNodeHandle pack_list_handle = kInvalidNodeHandle;
    ArkNodeHandle song_list_handle = kInvalidNodeHandle;
    ArkNodeHandle selected_song_handle = kInvalidNodeHandle;
    bool native_ui_visible = true;
    bool pack_list_visible = true;
    uint64_t scene_seq = 0;
    uint64_t scene_generation = 0;
    uint64_t cache_seq = 0;
    std::unordered_map<std::string, void*> song_ptr_cache;
    void* last_validated_song_ptr = nullptr;
    SongSelectService::NativeSongLookupFn lookup_override;
};

struct ResultProjection {
    void* active_results_scene = nullptr;
    ArkNodeHandle results_root_handle = kInvalidNodeHandle;
    uint64_t generation = 0;
    std::string results_return_route = "SongSelect";
    std::optional<CompletedRunRecord> active_results_snapshot;
    std::optional<CompletedRunRecord> fallback_last_run;
    std::optional<LaunchRecord> confirmed;
};

struct LaunchCoordinator {
    // Synchronous calls are serialized across external callbacks. Only an
    // accepted request may wait for entry, and only a confirmed one can retry.
    std::optional<LaunchAttempt> attempt;
    uint64_t last_request_id = 0;
    PlayLaunchRequest last_accepted;
    std::optional<LaunchRecord> pending;
    // An interrupted native submission can still enter. Two distinct unresolved
    // targets for one generation conservatively make its attribution unknown.
    std::optional<LaunchEntry> uncertain;
    SongSelectService::RetryLauncherFn retry_launcher;
    std::optional<LaunchRecord> queued;
    struct Admission {
        AsyncRequest ticket;
        LaunchSpec spec;
    };
    std::vector<Admission> keys;
};

struct SongSelectRuntimeState {
    std::atomic<SongSelectService*> owner{nullptr};
    bindings::BindingsHolder bindings{};
    std::atomic<void* const*> next_diff_changed{nullptr};
    std::atomic<void* const*> next_song_selected{nullptr};
    std::atomic<void* const*> next_select_song{nullptr};
    std::atomic<bool> scene_active{false};
    std::atomic<bool> has_pending_launch{false};
    std::atomic<bool> has_queued_launch{false};

    mutable std::mutex mutex;
    SelectionModel model;
    DisplayOverrides display;
    NativeObjectResolver native;
    ResultProjection results;
    LaunchCoordinator launch;

    struct SelSub { uint64_t id; std::string mod_id; SelectionChangedListener cb; core::OwnerToken activation = core::current_owner(); std::optional<uint64_t> last_notified_seq; };
    struct LaunchSub { uint64_t id; std::string mod_id; BeforeLaunchListener cb; core::OwnerToken activation = core::current_owner(); };
    struct ResultSub { uint64_t id; std::string mod_id; PlayResultListener cb; core::OwnerToken activation = core::current_owner(); };
    struct IntroSub { uint64_t id; std::string mod_id; IntroCutsceneListener cb; core::OwnerToken activation = core::current_owner(); };
    std::vector<SelSub> sel_subs;
    std::vector<LaunchSub> launch_subs;
    std::vector<ResultSub> result_subs;
    std::vector<IntroSub> intro_subs;
    uint64_t next_sub_id = 1;
};

} // namespace ark::runtime
