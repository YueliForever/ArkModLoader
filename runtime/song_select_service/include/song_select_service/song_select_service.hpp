#pragma once

#include "ark/core/activation.hpp"

#include <memory>

#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include "ark/core/native_hook_registry.hpp"
#include "ark/core/rtti_resolver.hpp"
#include "chart_service/catalog_port.hpp"
#include "chart_service/parser_extension_port.hpp"
#include "history_service/history_port.hpp"
#include "host/node_handle.hpp"
#include "host/async_request.hpp"
#include "host/runtime_module.hpp"
#include "song_select_service/song_select_port.hpp"

namespace ark::runtime {

class IGameplayPort;
class IHookArbitrationPort;
class ISandboxIsolationPort;
class IUiBridgePort;
struct PlayResultInfo;
struct SongSelectRuntimeState;
struct SongLaunchCandidate;
struct LaunchRecord;
struct SandboxLaunchOptions;

enum class SongSortKey : uint8_t {
    Default = 0,
    Title,
    Artist,
    Rating,
    Date,
    Score,
    ClearLamp,
};

const char* song_sort_key_name(SongSortKey key) noexcept;
SongSortKey parse_song_sort_key(std::string_view name) noexcept;

struct SongSelectFilter {
    std::string pack_id;
    std::string query;
    int32_t side = -1;       /* -1=any, 0=Light, 1=Conflict, 2=Colorless */
    int32_t min_rating = 0;
    int32_t max_rating = 99;
    int32_t difficulty = -1; /* -1=any, 0..4 require that difficulty chart */
    bool custom_only = false;
    bool cleared_only = false;
    bool uncleared_only = false;
};

struct SongViewEntry {
    CatalogSong song;
    std::string display_title;
    std::string display_artist;
    std::string display_jacket;
    int32_t best_score = 0;
    ClearLamp best_lamp = ClearLamp::None;
    std::string best_grade = "D";
    uint32_t play_count = 0;
    bool unlocked = true;
    std::string lock_hint;
};

struct PackViewEntry {
    CatalogPack pack;
    size_t visible_song_count = 0;
    size_t cleared_song_count = 0;
};

struct SongSelectionState {
    bool active = false;
    std::string song_id;
    std::string pack_id;
    int32_t difficulty = 2; /* 0=PST, 1=PRS, 2=FTR, 3=BYD, 4=ETR */
    bool native_ui_hidden = false;
    uint64_t scene_generation = 0;
    uint64_t selection_seq = 0;
    uint64_t catalog_revision = 0;
    uint64_t asset_revision = 0; // Host invalidation epoch, not a native file version.
    uint64_t model_revision = 0;
    bool programmatic = false;
    bool catalog_loaded = false;
    size_t catalog_size = 0;
    int32_t partner_id = 0;
};

struct PlayLaunchRequest {
    std::string song_id;
    int32_t difficulty = 2;
    int32_t game_mode = 0;  /* 0=Normal, 1=World, etc. */
    bool programmatic = false;
    int32_t partner_id = 0;
    bool has_aff_override = false;
    float scroll_speed = 0.0f;
};

struct RunSnapshot;

struct LaunchEntry {
    uint64_t scene_generation;
    uint64_t catalog_revision;
    std::string song_id;
    int32_t difficulty;
    uint64_t run_id = 0;
    uint64_t request_id = 0;
    uint64_t selection_seq = 0;
    uint64_t asset_revision = 0;
    std::string provider, asset_version;
    uint64_t source_generation = 0, root_generation = 0;
};

struct LaunchSpec {
    std::string song_id, provider, asset_version, idempotency_key;
    int32_t difficulty = 2;
    uint32_t timeout_ms = 15000;
    uint64_t expected_catalog_revision = 0, expected_scene_generation = 0;
    PlayLaunchOptions options;
    bool operator==(const LaunchSpec&) const = default;
};

struct LaunchStatus {
    LaunchEntry target{};
    RequestPhase phase = RequestPhase::Preparing;
    std::string diagnostic;
    bool retryable = false;
};

struct PlayLaunchHookPayload {
    const PlayLaunchRequest* request = nullptr;
    bool allow = true;
    std::string deny_reason;
};

struct IntroCutsceneContext {
    std::string layer_name;
    ArkNodeHandle root = kInvalidNodeHandle;
    std::string song_id;
    int32_t difficulty = 0;
    bool skip = false;
};

struct ResultsBeforeShowContext {
    CompletedRunRecord run;
    bool custom_handled = false;
    std::string custom_return_route;
};

using SelectionChangedListener = std::function<void(const SongSelectionState&)>;
using BeforeLaunchListener     = std::function<bool(const PlayLaunchRequest&)>; /* return false to block launch */
using PlayResultListener       = std::function<void(const PlayResultInfo&)>;
using IntroCutsceneListener    = std::function<bool(const IntroCutsceneContext&)>; /* return false to skip cutscene */

/**
 * SongSelectScene, PackSelect View Model, Launch Pipeline & Independent Results Coordinator.
 *
 * Resolves SongSelectScene slots and SongDatabase::getSongById from the active
 * build profile. The native callback acknowledges dispatch, not scene entry.
 */
class SongSelectService : public ISongSelectPort {
    core::ResourceDomain ownership_;
    bool track_owner(std::string_view owner) {
        return ownership_.track(owner, [this](std::string_view id) { unregister_mod(id); }, 900);
    }

public:
    using NativeSongLookupFn = std::function<void*(std::string_view song_id)>;
    using RetryLauncherFn = std::function<bool(std::string_view song_id,
                                               int32_t difficulty,
                                               int32_t game_mode,
                                               std::string* out_error)>;

    SongSelectService(const core::IBinaryImage& image,
                      const core::RttiResolver& resolver,
                      core::NativeHookRegistry& hook_registry,
                      IUiBridgePort* bridge = nullptr,
                      ICatalogPort* catalog = nullptr,
                      core::ILogger* logger = nullptr,
                      MainThreadDispatcher* dispatcher = nullptr);
    ~SongSelectService() override;

    SongSelectService(const SongSelectService&) = delete;
    SongSelectService& operator=(const SongSelectService&) = delete;

    bool install();
    bool install_on_vtable(void** vtable_base, size_t slot_count);
    void uninstall();
    [[nodiscard]] bool installed() const noexcept override { return installed_; }

    /* Optional companion service bindings */
    void bind_scenes(class ISceneLifecyclePort* scenes) noexcept { scenes_ = scenes; }
    void bind_history(IHistoryPort* history) noexcept { history_ = history; }
    void bind_gameplay(IGameplayPort* gameplay) noexcept { gameplay_ = gameplay; }
    void bind_live_catalog(class ILiveCatalogPort* live_catalog) noexcept { live_catalog_ = live_catalog; }
    void set_retry_launcher(RetryLauncherFn launcher);

    /* Lifecycle hooks invoked from SceneLifecycleService */
    void attach_scene(void* scene_ptr, ArkNodeHandle root_handle, bool initialized = false, uint64_t generation = 0);
    void detach_scene(void* scene_ptr, uint64_t generation = 0);
    [[nodiscard]] bool is_scene_active() const override;

    /* Independent Results scene lifecycle (NormalGameResultScene / Course / World) */
    void attach_results_scene(void* scene_ptr, ArkNodeHandle root_handle, uint64_t generation = 0);
    void detach_results_scene(void* scene_ptr, uint64_t generation = 0);
    [[nodiscard]] bool is_results_active() const;
    [[nodiscard]] ArkNodeHandle results_root_handle() const;
    void set_results_return_route(std::string route);
    [[nodiscard]] std::string results_return_route() const;

    /* Pre-play cutscene interception (HiddenSongIntroLayer / FinaleSongIntroLayer) */
    bool notify_intro_cutscene(std::string_view layer_name, ArkNodeHandle root);

    /* Native layer discovery (PackListLayer / SongListLayer / SelectedSongLayer) & takeover */
    [[nodiscard]] ArkNodeHandle get_layer_handle(std::string_view layer_name) const;
    bool set_native_ui_visible(bool visible);
    [[nodiscard]] bool is_native_ui_visible() const;
    bool set_pack_list_visible(bool visible);
    [[nodiscard]] bool is_pack_list_visible() const;

    /* Selection inspection & programmatic control */
    void poll_live_selection();
    [[nodiscard]] SongSelectionState current_selection() const;
    bool chart_available(std::string_view song, int32_t difficulty) const;
    bool remove_selection_listener(uint64_t id);
    bool select_pack(std::string_view pack_id);
    void observe_native_pack_change(std::string_view pack_id, bool user_click);
    [[nodiscard]] std::string selected_pack() const override;
    bool select_song(std::string_view song_id, int32_t difficulty, bool play_preview = true) override;
    bool set_difficulty(int32_t difficulty) override;
    bool set_partner(int32_t partner_id) override;
    [[nodiscard]] int32_t get_partner() const override;

    /* PackSelect / SongSelect View Model: filter, sort, visible lists & display overrides */
    bool set_filter(SongSelectFilter filter);
    [[nodiscard]] SongSelectFilter get_filter() const;
    bool clear_filter();
    bool set_sort(SongSortKey key, bool ascending = true);
    [[nodiscard]] std::pair<SongSortKey, bool> get_sort() const;
    [[nodiscard]] std::vector<PackViewEntry> get_visible_packs() const;
    [[nodiscard]] std::vector<SongViewEntry> get_visible_songs(std::string_view pack_id_override = {},
                                                               int32_t difficulty_for_score = -1) const;

    bool set_display_override(std::string mod_id, std::string song_id, SongDisplayOverride ov) override;
    bool clear_display_override(std::string_view mod_id, std::string_view song_id = {}) override;
    [[nodiscard]] std::optional<SongDisplayOverride> get_display_override(std::string_view song_id) const;

    /* Live SelectedSongLayer presentation overrides (`SongSelect.Presentation`) */
    bool set_presentation_text(std::string_view field, std::string_view text);
    [[nodiscard]] std::optional<std::string> get_presentation_text(std::string_view field) const;
    bool set_presentation_jacket(std::string_view path);
    [[nodiscard]] std::string get_presentation_jacket() const;

    /* Programmatic song launch (enforces custom unlock & challenge rules + on_before_launch!) */
    bool launch_song(std::string_view song_id,
                     int32_t difficulty,
                     int32_t game_mode = 0,
                     std::string* out_error = nullptr) override;
    bool launch_song_with_options(std::string_view song_id,
                                  int32_t difficulty,
                                  const PlayLaunchOptions& options,
                                  std::string* out_error = nullptr) override;
    uint64_t request_launch(LaunchSpec spec, std::string& error);
    RequestCancel cancel_launch(uint64_t id);
    std::optional<LaunchStatus> launch_status(uint64_t id) const;
    void advance_launch();
    bool retry_last_song(std::string* out_error = nullptr);
    bool launch_sandbox(const SandboxLaunchOptions& sandbox, std::string* out_error);
    [[nodiscard]] RunSnapshot session_snapshot() const;
    [[nodiscard]] uint64_t last_launch_request_id() const;
    [[nodiscard]] bool launch_in_progress() const;

    // A new GameScene can enter before its chart is readable, or vice versa.
    void observe_gameplay_entry(void* scene);
    enum class LaunchInterruption { Navigation, Selection, GameExit, OfflineRevoked, Catalog, Restart, Expired, Retired, Shutdown };
    void cancel_pending_launch(LaunchInterruption reason);
    [[nodiscard]] std::pair<std::string, int32_t> confirmed_song_for_current_scene() const;

    /* Result reporting (records offline history, notifies Results hook & listeners) */
    void notify_play_result(const PlayResultInfo& result, int32_t gauge_type = 0);
    [[nodiscard]] PlayLaunchRequest last_launched_session() const;
    [[nodiscard]] std::optional<CompletedRunRecord> last_completed_run() const;

    /* Test / fallback hook to supply native Song* lookup in host unit tests */
    void set_song_lookup_override(NativeSongLookupFn fn);
    void cache_native_song_ptr(std::string_view song_id, void* song_ptr);
    void invalidate_song_cache(const std::vector<std::string>& song_ids = {});
    [[nodiscard]] void* resolve_native_song(std::string_view song_id) const;

    /* Event subscriptions (auto-cleaned on mod unload) */
    uint64_t add_selection_listener(std::string mod_id, SelectionChangedListener listener);
    uint64_t add_before_launch_listener(std::string mod_id, BeforeLaunchListener listener);
    uint64_t add_result_listener(std::string mod_id, PlayResultListener listener);
    uint64_t add_intro_cutscene_listener(std::string mod_id, IntroCutsceneListener listener);
    void unregister_mod(std::string_view mod_id);

    /* Signature check helper for diagnostics & tests */
    [[nodiscard]] bool has_verified_song_db_lookup() const noexcept { return song_db_get_by_id_ != nullptr; }

    /* Wire unified HookArbitrationPort */
    void bind_hook_arbitration(IHookArbitrationPort* hook_arb);
    void bind_parser_extensions(IParserExtensionPort* parser_ext) noexcept { parser_ext_ = parser_ext; }
    void bind_isolation(ISandboxIsolationPort* isolation) noexcept { isolation_ = isolation; }

private:
    struct NativeLaunch {
        void* scene;
        void* song;
        void* map_step;
        bool confirm_play;
        bool arg6;
    };
    static void hooked_on_diff_changed(void* self, int32_t difficulty);
    static void hooked_select_song(void* self, void* song, int32_t difficulty, bool play_preview);
    static void hooked_song_selected(void* self, void* song, int32_t difficulty, int32_t game_mode,
                                     void* map_step, bool confirm_play, bool arg6);
    bool execute_launch(std::string_view song_id, int32_t difficulty, PlayLaunchOptions options,
                        const NativeLaunch* native, std::string* out_error, LaunchRecord* queued = nullptr);
    bool pin_target(LaunchRecord& record, const LaunchSpec* spec, std::string& error);
    void discard_queued(std::string_view reason, bool owner_only = false);
    bool prepare_launch(SongLaunchCandidate& candidate, std::string& error);
    bool submit_launch(SongLaunchCandidate& candidate, const NativeLaunch* native, std::string& error);
    void publish_accepted_launch(SongLaunchCandidate& candidate);
    bool launch_still_current(const SongLaunchCandidate& candidate, std::string& error) const;
    void fire_selection_listeners();
    [[nodiscard]] PartnerSelection partner_selection() const;

    std::shared_ptr<SongSelectRuntimeState> state_;
    std::unique_ptr<MainThreadDispatcher> local_dispatcher_;
    MainThreadDispatcher* dispatcher_;
    void discover_native_layers(void* scene_ptr, ArkNodeHandle root_handle);

    const core::IBinaryImage& image_;
    const core::RttiResolver& resolver_;
    core::NativeHookRegistry& hook_registry_;
    IUiBridgePort* bridge_ = nullptr;
    ICatalogPort* catalog_ = nullptr;
    class ILiveCatalogPort* live_catalog_ = nullptr;
    class ISceneLifecyclePort* scenes_ = nullptr;
    IHistoryPort* history_ = nullptr;
    IGameplayPort* gameplay_ = nullptr;
    IHookArbitrationPort* hook_arb_ = nullptr;
    IParserExtensionPort* parser_ext_ = nullptr;
    ISandboxIsolationPort* isolation_ = nullptr;
    core::ILogger* logger_ = nullptr;

    void* (*song_db_get_by_id_)(void* song_db, const void* game_std_string) = nullptr;
    uintptr_t pack_list_vt_ = 0;
    uintptr_t song_list_vt_ = 0;
    uintptr_t selected_song_vt_ = 0;

    uint64_t diff_handle_ = 0;
    uint64_t launch_handle_ = 0;
    uint64_t select_handle_ = 0;
    bool installed_ = false;
};

} // namespace ark::runtime
