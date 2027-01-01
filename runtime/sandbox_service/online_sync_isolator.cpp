#include "sandbox_service/online_sync_isolator.hpp"
#include "ark/core/http_host.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <unordered_map>
#ifdef _MSC_VER
#include <intrin.h>
#endif

#include "ark/core/fs_utf8.hpp"
#include "ark/core/signature_resolver.hpp"
#include "cocos312/game_string.hpp"
#include "cocos312/node_abi.hpp"
#include "data/atomic_document_store.hpp"
#include "game/targets.hpp"
#include "game/views.hpp"

namespace ark::runtime {

namespace {

using LocalOnlyIds = std::set<std::string, std::less<>>;

std::set<std::string> read_song_ids(const std::string& path, std::string_view doc_ns,
                                    LocalOnlyIds* local_only = nullptr) {
    std::set<std::string> ids;
    if (path.empty()) return ids;
    const auto doc = data::load_versioned_document(
        core::path_from_utf8(path), doc_ns, /*current_schema_version=*/1);
    if (doc.ok() && doc.payload.is_obj()) {
        auto read_ids = [&](const char* field, auto& dst) {
            const auto* arr = doc.payload.find(field);
            if (!arr || !arr->is_arr()) return;
            for (const auto& item : *arr->as_arr()) {
                if (!item.is_str()) continue;
                const auto id = item.as_str();
                if (OnlineSyncIsolator::is_valid_song_id(id)) dst.insert(id);
            }
        };
        read_ids("song_ids", ids);
        if (local_only) read_ids("local_only_song_ids", *local_only);
        return ids;
    }
    if (doc.status != data::DocumentLoadStatus::LegacyFormat) return ids;

    std::ifstream input(core::path_from_utf8(path));
    for (std::string line; std::getline(input, line);) {
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
        if (OnlineSyncIsolator::is_valid_song_id(line)) ids.insert(std::move(line));
    }
    return ids;
}

bool write_song_ids(const std::string& path, std::string_view doc_ns, const std::set<std::string>& ids,
                    const LocalOnlyIds* local_only = nullptr) {
    if (path.empty()) return true;
    core::json::JsonObject root;
    auto add_ids = [&](const char* field, const auto& values) {
        core::json::JsonArray arr;
        arr.reserve(values.size());
        for (const auto& id : values) arr.emplace_back(core::json::JsonVal{id});
        root.emplace_back(field, core::json::JsonVal{std::move(arr)});
    };
    add_ids("song_ids", ids);
    if (local_only && !local_only->empty()) add_ids("local_only_song_ids", *local_only);
    return data::save_versioned_document(
        core::path_from_utf8(path), doc_ns, /*schema_version=*/1,
        core::json::JsonVal{std::move(root)});
}

using OnlineEligibleFn = uint8_t (*)();
using ResultSubmitFn   = uintptr_t (*)(void* scene);
using ResultOfflineFn  = uintptr_t (*)(void* scene, bool flag);
using CloudExportFn    = bindings::GameStdString (*)(void* manager);
using ResultBuilderFn  = void (*)(void* scene);
using ScoreManagerFn   = void (*)(void* manager);
using HttpSendFn       = void (*)(void* client, void* request);
using ScoreMgrGetScoreFn = void* (*)(void* manager, const bindings::GameStdString* song_id, int32_t difficulty);
using ScoreMgrGetClearFn = int32_t (*)(void* manager, const bindings::GameStdString* song_id, int32_t difficulty);
using ScoreMgrSaveScoreFn = bool (*)(void* manager, void* game_result, bool flag);
using ScoreMgrSaveClearFn = bool (*)(void* manager, const bindings::GameStdString* song_id,
                                     int32_t difficulty, int32_t clear_type, int32_t ct);
using GameResultCreateFn = void* (*)(int32_t db_id, int32_t score, int32_t max_pure, int32_t pure,
                                     int32_t far, int32_t lost, int32_t modifier, int32_t gauge_type,
                                     float hp, int64_t date, const bindings::GameStdString* song_id,
                                     int32_t difficulty, int32_t ct_flag,
                                     int64_t z1, int64_t z2, bool z3, int64_t neg1, bool z4, int64_t z5);
using RefRetainFn = void (*)(void* ref);

std::string make_isolated_score_key(std::string_view song_id, int32_t difficulty) {
    std::string k;
    k.reserve(song_id.size() + 4);
    k.append(song_id);
    k.push_back('#');
    k.append(std::to_string(difficulty));
    return k;
}

std::string read_game_string_safe(const bindings::GameStdString* s) {
    if (!s) return {};
    const size_t n = s->size();
    if (n == 0 || n > 128) return {};
    const char* p = s->c_str();
    if (!p) return {};
    return std::string(p, n);
}

struct RawVectorHeader {
    void* begin = nullptr;
    void* end = nullptr;
    void* cap = nullptr;
};

struct alignas(8) NativeClearEntry {
    bindings::GameStdString song_id;
    int32_t difficulty = 0;
    int32_t clear_type = 0;
    int32_t ct = 0;
    int32_t _pad = 0;
};
static_assert(sizeof(NativeClearEntry) == 40, "NativeClearEntry ABI must be 40 bytes on ARM64");

struct IsolatorHookState {
    std::atomic<OnlineSyncIsolator*> instance{nullptr};
    bindings::BindingsHolder bindings{};
    std::atomic<uintptr_t> image_base{0};
    std::array<std::atomic<uintptr_t>, 7> result_offline_addrs{};

    // Chained next_fn_slot pointers from NativeHookRegistry
    std::atomic<void* const*> next_online_eligible{nullptr};
    std::array<std::atomic<void* const*>, 7> next_result_submits{};
    std::atomic<void* const*> next_http_send{nullptr};
    std::atomic<void* const*> next_cloud_scores{nullptr};
    std::atomic<void* const*> next_cloud_clears{nullptr};
    std::array<std::atomic<void* const*>, 5> next_result_builders{};
    std::atomic<void* const*> next_sm_get_score{nullptr};
    std::atomic<void* const*> next_sm_get_clear{nullptr};
    std::atomic<void* const*> next_sm_save_score{nullptr};
    std::atomic<void* const*> next_sm_save_clear{nullptr};
};

IsolatorHookState& isolator_hook_state() {
    static IsolatorHookState s;
    return s;
}

template <typename Fn>
Fn load_chained_next(const std::atomic<void* const*>& slot_ptr_atomic) noexcept {
    void* const* slot = slot_ptr_atomic.load(std::memory_order_acquire);
    if (!slot) return nullptr;
    auto* atomic_cell = reinterpret_cast<const std::atomic<void*>*>(slot);
    return reinterpret_cast<Fn>(atomic_cell->load(std::memory_order_acquire));
}

bindings::ResultDataView extract_result_data(void* scene, const bindings::ResolvedBindings& b) noexcept {
    return bindings::ResultSceneView(scene, b).holder().data();
}

std::string extract_result_song_id(bindings::ResultDataView data) {
    if (!data) return {};
    if (auto sv = data.song_id_view(); sv && !sv->empty() && sv->size() <= 128) {
        return std::string(*sv);
    }
    return {};
}

void apply_not_saved_latch_at_builder(void* scene) {
    auto& st = isolator_hook_state();
    auto* iso = st.instance.load(std::memory_order_acquire);
    if (!iso || !scene) return;
    const auto data = extract_result_data(scene, st.bindings.get());
    if (!data) return;

    const std::string song_id = extract_result_song_id(data);
    if (!song_id.empty()) {
        iso->set_last_result_song_id(song_id);
    }
    if (iso->should_force_result_not_saved(song_id)) {
        data.set_not_saved(1);
        iso->log_isolation_event("result_builder_not_saved", song_id.empty() ? "<unknown>" : song_id);
    }
}

template <size_t BuilderIndex>
void hooked_result_builder(void* scene) {
    apply_not_saved_latch_at_builder(scene);
    if (auto next = load_chained_next<ResultBuilderFn>(
            isolator_hook_state().next_result_builders[BuilderIndex])) {
        next(scene);
    }
}

uint8_t hooked_online_eligible() {
    auto& st = isolator_hook_state();
    auto* iso = st.instance.load(std::memory_order_acquire);
    const uintptr_t base = st.image_base.load(std::memory_order_acquire);

#if defined(__GNUC__) || defined(__clang__)
    const uintptr_t caller = reinterpret_cast<uintptr_t>(__builtin_return_address(0));
#elif defined(_MSC_VER)
    const uintptr_t caller = reinterpret_cast<uintptr_t>(_ReturnAddress());
#else
    const uintptr_t caller = 0;
#endif

    if (iso && base != 0 && caller > base) {
        const uintptr_t return_rva = caller - base;
        const std::string result_song = iso->last_result_song_id();
        if (iso->should_block_online_submit(result_song, return_rva)) {
            char buf[64]{};
            std::snprintf(buf, sizeof(buf), "rva=0x%zx song=%s",
                          static_cast<size_t>(return_rva),
                          result_song.empty() ? "<none>" : result_song.c_str());
            iso->log_isolation_event("online_eligible_blocked", buf);
            return 0;
        }
    }

    if (auto next = load_chained_next<OnlineEligibleFn>(st.next_online_eligible)) {
        return next();
    }
    return 0;
}

template <size_t SubmitIndex>
uintptr_t hooked_result_submit(void* scene) {
    auto& st = isolator_hook_state();
    auto* iso = st.instance.load(std::memory_order_acquire);
    if (iso) {
        std::string song_id = extract_result_song_id(extract_result_data(scene, st.bindings.get()));
        if (song_id.empty()) song_id = iso->last_result_song_id();
        if (iso->should_block_online_submit(song_id, 0)) {
            char buf[96]{};
            std::snprintf(buf, sizeof(buf), "slot=%zu song=%s",
                          SubmitIndex, song_id.empty() ? "<none>" : song_id.c_str());
            iso->log_isolation_event("result_submit_redirected_offline", buf);
            if (auto offline_addr = st.result_offline_addrs[SubmitIndex].load(std::memory_order_acquire)) {
                return reinterpret_cast<ResultOfflineFn>(offline_addr)(scene, false);
            }
            return 0;
        }
    }
    if (auto next = load_chained_next<ResultSubmitFn>(st.next_result_submits[SubmitIndex])) {
        return next(scene);
    }
    return 0;
}

void hooked_http_send(void* client, void* request) {
    auto& st = isolator_hook_state();
    auto* iso = st.instance.load(std::memory_order_acquire);
    if (iso && request) {
        const bindings::HttpRequestView req(request, st.bindings.get());
        const int32_t req_type = req.request_type();
        if (auto url_sv = req.url_view(); url_sv && !url_sv->empty()) {
            if (iso->should_block_official_http_request(*url_sv)) {
                iso->log_isolation_event("http_official_reflect_blocked", url_sv->substr(0, url_sv->find_first_of("?#")));
                return;
            }
            if (OnlineSyncIsolator::is_score_upload_http_request(req_type, *url_sv) &&
                iso->should_block_http_score_upload(*url_sv, iso->last_result_song_id())) {
                iso->log_isolation_event("http_send_blocked", url_sv->substr(0, url_sv->find_first_of("?#")));
                return;
            }
            if (OnlineSyncIsolator::is_character_sync_http_request(req_type, *url_sv) &&
                iso->should_block_http_character_sync(*url_sv)) {
                iso->log_isolation_event("http_character_sync_blocked", url_sv->substr(0, url_sv->find_first_of("?#")));
                return;
            }
        }
    }
    if (auto next = load_chained_next<HttpSendFn>(st.next_http_send)) {
        next(client, request);
    }
}

bindings::GameStdString run_filtered_cloud_export(void* manager,
                                                  CloudExportFn next_fn,
                                                  bool is_clears) {
    bindings::GameStdString empty{};
    std::memset(&empty, 0, sizeof(empty));
    if (!next_fn) return empty;

    auto& st = isolator_hook_state();
    auto* iso = st.instance.load(std::memory_order_acquire);
    if (!iso || !manager ||
        (!iso->is_reflect_isolation_latched() && !iso->is_session_modified() && iso->protected_song_count() == 0)) {
        return next_fn(manager);
    }

    const auto& b = st.bindings.get();
    const auto& ol = b.online_isolation;
    const size_t vec_offset = is_clears ? ol.score_manager_clears_vec_offset : ol.score_manager_scores_vec_offset;
    if (ol.score_manager_shadow_size < vec_offset + sizeof(RawVectorHeader)) {
        return next_fn(manager);
    }
    std::vector<uint8_t> shadow(ol.score_manager_shadow_size, 0);
    std::memcpy(shadow.data(), manager, shadow.size());

    RawVectorHeader src{};
    std::memcpy(&src, shadow.data() + vec_offset, sizeof(src));

    const uintptr_t b_addr = reinterpret_cast<uintptr_t>(src.begin);
    const uintptr_t e_addr = reinterpret_cast<uintptr_t>(src.end);
    if (e_addr < b_addr) {
        return next_fn(manager);
    }

    const size_t elem_size = is_clears ? sizeof(NativeClearEntry) : sizeof(void*);
    const size_t byte_len = static_cast<size_t>(e_addr - b_addr);
    if ((byte_len % elem_size) != 0) {
        return next_fn(manager);
    }
    const size_t count = byte_len / elem_size;
    if (count > 500000u) {
        return next_fn(manager);
    }

    if (is_clears) {
        std::vector<NativeClearEntry> filtered;
        filtered.reserve(count);
        const auto* entries = static_cast<const NativeClearEntry*>(src.begin);
        for (size_t i = 0; i < count; ++i) {
            const std::string_view id = entries[i].song_id.view();
            if (!iso->should_exclude_from_cloud_sync(id)) {
                // Bitwise shallow copy (POD struct): does not transfer GameStdString heap ownership.
                NativeClearEntry copy{};
                std::memcpy(&copy, &entries[i], sizeof(NativeClearEntry));
                filtered.push_back(copy);
            }
        }
        RawVectorHeader dst{};
        dst.begin = filtered.empty() ? nullptr : filtered.data();
        dst.end   = filtered.empty() ? nullptr : (filtered.data() + filtered.size());
        dst.cap   = dst.end;
        std::memcpy(shadow.data() + vec_offset, &dst, sizeof(dst));
        return next_fn(shadow.data());
    }

    std::vector<void*> filtered;
    filtered.reserve(count);
    void* const* entries = static_cast<void* const*>(src.begin);
    for (size_t i = 0; i < count; ++i) {
        const std::string id = extract_result_song_id(bindings::ResultDataView(entries[i], b));
        if (!iso->should_exclude_from_cloud_sync(id)) {
            filtered.push_back(entries[i]);
        }
    }
    RawVectorHeader dst{};
    dst.begin = filtered.empty() ? nullptr : filtered.data();
    dst.end   = filtered.empty() ? nullptr : (filtered.data() + filtered.size());
    dst.cap   = dst.end;
    std::memcpy(shadow.data() + vec_offset, &dst, sizeof(dst));
    return next_fn(shadow.data());
}

bindings::GameStdString hooked_cloud_scores(void* manager) {
    return run_filtered_cloud_export(
        manager,
        load_chained_next<CloudExportFn>(isolator_hook_state().next_cloud_scores),
        false);
}

bindings::GameStdString hooked_cloud_clears(void* manager) {
    return run_filtered_cloud_export(
        manager,
        load_chained_next<CloudExportFn>(isolator_hook_state().next_cloud_clears),
        true);
}

void* hooked_score_manager_get_score(void* manager, const bindings::GameStdString* song_id, int32_t difficulty) {
    auto& st = isolator_hook_state();
    if (auto* iso = st.instance.load(std::memory_order_acquire)) {
        const std::string sid = read_game_string_safe(song_id);
        if (!sid.empty() && iso->should_isolate_native_scores(sid)) {
            if (auto entry = iso->query_isolated_score_for_native(sid, difficulty)) {
                return iso->get_or_build_synthetic_game_result(*entry);
            }
            return nullptr;
        }
    }
    if (auto next = load_chained_next<ScoreMgrGetScoreFn>(st.next_sm_get_score)) {
        return next(manager, song_id, difficulty);
    }
    return nullptr;
}

int32_t hooked_score_manager_get_clear_type(void* manager, const bindings::GameStdString* song_id, int32_t difficulty) {
    auto& st = isolator_hook_state();
    if (auto* iso = st.instance.load(std::memory_order_acquire)) {
        const std::string sid = read_game_string_safe(song_id);
        if (!sid.empty() && iso->should_isolate_native_scores(sid)) {
            return iso->query_isolated_clear_type_for_native(sid, difficulty);
        }
    }
    if (auto next = load_chained_next<ScoreMgrGetClearFn>(st.next_sm_get_clear)) {
        return next(manager, song_id, difficulty);
    }
    return -1;
}

bool hooked_score_manager_save_score(void* manager, void* game_result, bool flag) {
    auto& st = isolator_hook_state();
    if (auto* iso = st.instance.load(std::memory_order_acquire); iso && game_result) {
        const bindings::ResultDataView rv(game_result, st.bindings.get());
        const std::string sid = extract_result_song_id(rv);
        if (iso->block_native_write(sid)) {
            const int64_t date = rv.date();
            (void)iso->intercept_native_save_score(
                sid, rv.difficulty(), rv.score(), rv.max_pure(), rv.pure(), rv.far(), rv.lost(),
                rv.gauge_type(), static_cast<float>(rv.hp()), date);
            iso->log_isolation_event("score_manager_save_score_isolated", sid);
            return true;
        }
    }
    if (auto next = load_chained_next<ScoreMgrSaveScoreFn>(st.next_sm_save_score)) {
        return next(manager, game_result, flag);
    }
    return false;
}

bool hooked_score_manager_save_clear_type(void* manager, const bindings::GameStdString* song_id,
                                          int32_t difficulty, int32_t clear_type, int32_t ct) {
    auto& st = isolator_hook_state();
    if (auto* iso = st.instance.load(std::memory_order_acquire)) {
        const std::string sid = read_game_string_safe(song_id);
        if (iso->block_native_write(sid)) {
            (void)iso->intercept_native_save_clear_type(sid, difficulty, clear_type);
            iso->log_isolation_event("score_manager_save_clear_isolated", sid);
            return true;
        }
    }
    if (auto next = load_chained_next<ScoreMgrSaveClearFn>(st.next_sm_save_clear)) {
        return next(manager, song_id, difficulty, clear_type, ct);
    }
    return false;
}

} // namespace

OnlineSyncIsolator::OnlineSyncIsolator(core::ILogger* logger) : logger_(logger) {}

OnlineSyncIsolator::~OnlineSyncIsolator() {
    uninstall_inline_hooks();
    drain_retired_synthetic_results(/*include_active=*/true);
}

bool is_valid_custom_song_id(std::string_view song_id) noexcept {
    if (song_id.empty() || song_id.size() > 96) return false;
    for (unsigned char c : song_id) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                        (c >= '0' && c <= '9') || c == '_' || c == '-';
        if (!ok) return false;
    }
    return true;
}

bool OnlineSyncIsolator::is_valid_song_id(std::string_view song_id) noexcept {
    return is_valid_custom_song_id(song_id);
}

bool OnlineSyncIsolator::is_result_upload_check_rva(uintptr_t return_rva,
                                                    const bindings::ResolvedBindings& bindings) noexcept {
    for (uintptr_t rva : bindings.online_isolation.result_upload_check_return_rvas) {
        if (return_rva == rva) return true;
    }
    return false;
}

bool OnlineSyncIsolator::is_result_upload_check_rva(uintptr_t return_rva) noexcept {
    return is_result_upload_check_rva(return_rva, bindings::ResolvedBindings::baseline());
}

bool OnlineSyncIsolator::is_score_upload_http_request(int32_t req_type,
                                                     std::string_view url) noexcept {
    // Only intercept POST (req_type == 1) score submissions (`.../score/song`),
    // never GET leaderboard fetches (`/score/song/me`, `/score/song/friend`).
    if (req_type != 1 || url.empty()) return false;
    const size_t cut = url.find_first_of("?#");
    std::string_view path = url.substr(0, cut);
    while (!path.empty() && path.back() == '/') {
        path.remove_suffix(1);
    }
    return path == "score/song" || path.ends_with("/score/song");
}

namespace {
std::string_view partner_endpoint(std::string_view url) noexcept {
    auto path = url.substr(0, url.find_first_of("?#"));
    while (path.ends_with('/')) path.remove_suffix(1);
    const auto pos = path.rfind("/user/me/");
    if (pos != std::string_view::npos) path.remove_prefix(pos + 1);
    return path;
}
constexpr std::string_view kFavoriteCharacter = "user/me/setting/favorite_character";
} // namespace

bool OnlineSyncIsolator::is_character_sync_http_request(int32_t req_type,
                                                        std::string_view url) noexcept {
    // Cocos POST, PUT and DELETE. Leave profile reads and unrelated settings alone.
    if (req_type < 1 || req_type > 3) return false;
    const auto path = partner_endpoint(url);
    return path == kFavoriteCharacter || path == "user/me/character" ||
           path.starts_with("user/me/character/");
}

OnlineIsolationSignatureStatus OnlineSyncIsolator::verify_host_signatures(
    const core::IBinaryImage& image) const {
    using S = bindings::OnlineIsolationSignatures;
    core::SignatureResolver sig(image);

    OnlineIsolationSignatureStatus st{};
    st.online_eligible_ok       = sig.verify_entry(S::kOnlineEligible).has_value();
    st.cloud_scores_ok          = sig.verify_entry(S::kCloudScores).has_value();
    st.cloud_clears_ok          = sig.verify_entry(S::kCloudClears).has_value();
    st.reload_score_rows_ok     = sig.verify_entry(S::kReloadScoreRows).has_value();
    st.rebuild_score_objects_ok = sig.verify_entry(S::kRebuildScoreObjects).has_value();
    st.score_manager_get_score_ok  = sig.verify_entry(S::kScoreManagerGetScore).has_value();
    st.score_manager_get_clear_ok  = sig.verify_entry(S::kScoreManagerGetClearType).has_value();
    st.score_manager_save_score_ok = sig.verify_entry(S::kScoreManagerSaveScore).has_value();
    st.score_manager_save_clear_ok = sig.verify_entry(S::kScoreManagerSaveClearType).has_value();
    st.game_result_create_ok       = sig.verify_entry(S::kGameResultCreate).has_value();
    st.normal_submit_ok         = sig.verify_entry(S::kNormalSubmit).has_value();
    st.normal_offline_ok        = sig.verify_entry(S::kNormalOffline).has_value();
    st.http_send_ok             = sig.verify_entry(bindings::HttpClientSignatures::kSend).has_value();
    for (const auto& entry : S::kResultSubmits) {
        if (sig.verify_entry(entry).has_value()) {
            ++st.result_submits_matched;
        }
    }
    for (const auto& entry : S::kResultOfflines) {
        if (sig.verify_entry(entry).has_value()) {
            ++st.result_offlines_matched;
        }
    }
    for (const auto& builder : S::kResultBuilders) {
        if (sig.verify_entry(builder).has_value()) {
            ++st.result_builders_matched;
        }
    }
    st.result_builders_ok = (st.result_builders_matched == S::kResultBuilders.size());
    return st;
}

void OnlineSyncIsolator::bind_host_sqlite_and_helpers(const core::IBinaryImage& image) {
    using S = bindings::OnlineIsolationSignatures;
    bindings_.set_from_image(image);
    host_base_ = image.base_address();
    core::SignatureResolver sig(image);

    result_offline_addrs_.fill(0);
    for (size_t i = 0; i < S::kResultOfflines.size(); ++i) {
        if (auto addr = sig.verify_entry(S::kResultOfflines[i])) {
            result_offline_addrs_[i] = *addr;
        }
    }
    if (auto addr = sig.verify_entry(S::kReloadScoreRows)) {
        reload_score_rows_addr_ = *addr;
    }
    if (auto addr = sig.verify_entry(S::kRebuildScoreObjects)) {
        rebuild_score_objects_addr_ = *addr;
    }
    if (auto addr = sig.verify_entry(S::kGameResultCreate)) {
        game_result_create_addr_ = *addr;
    }
    if (auto addr = sig.verify_entry(bindings::CocosFactorySignatures::kRefRetain)) {
        ref_retain_addr_ = *addr;
    }
    if (auto addr = sig.verify_entry(bindings::CocosFactorySignatures::kRefRelease)) {
        ref_release_addr_ = *addr;
    }

    sqlite_.exec         = reinterpret_cast<SqliteApi::ExecFn>(image.find_exported_symbol("sqlite3_exec"));
    sqlite_.prepare      = reinterpret_cast<SqliteApi::PrepareFn>(image.find_exported_symbol("sqlite3_prepare_v2"));
    sqlite_.bind_text    = reinterpret_cast<SqliteApi::BindTextFn>(image.find_exported_symbol("sqlite3_bind_text"));
    sqlite_.step         = reinterpret_cast<SqliteApi::StepFn>(image.find_exported_symbol("sqlite3_step"));
    sqlite_.finalize     = reinterpret_cast<SqliteApi::FinalizeFn>(image.find_exported_symbol("sqlite3_finalize"));
    sqlite_.column_text  = reinterpret_cast<SqliteApi::ColumnTextFn>(image.find_exported_symbol("sqlite3_column_text"));
    sqlite_.column_int   = reinterpret_cast<SqliteApi::ColumnIntFn>(image.find_exported_symbol("sqlite3_column_int"));
    sqlite_.column_int64 = reinterpret_cast<SqliteApi::ColumnInt64Fn>(image.find_exported_symbol("sqlite3_column_int64"));
}

bool OnlineSyncIsolator::install_chained_hooks(const core::IBinaryImage& image,
                                               core::NativeHookRegistry& registry) {
    if (inline_installed_) return true;
    bind_host_sqlite_and_helpers(image);
    if (!registry.is_inline_hooking_available()) {
        return false;
    }

    using S = bindings::OnlineIsolationSignatures;
    constexpr std::string_view kOwner = "ark:online_sync_isolator";
    constexpr int32_t kSafetyPriority = 1000;

    auto& st = isolator_hook_state();
    st.bindings.set(bindings_.shared());
    st.instance.store(this, std::memory_order_release);
    st.image_base.store(image.base_address(), std::memory_order_release);
    for (size_t i = 0; i < result_offline_addrs_.size(); ++i) {
        st.result_offline_addrs[i].store(result_offline_addrs_[i], std::memory_order_release);
    }

    registry_ = &registry;
    chained_handles_.clear();
    online_eligible_hooked_ = false;
    normal_submit_hooked_ = false;
    result_submits_hooked_ = 0;
    http_send_guard_hooked_ = false;
    cloud_scores_hooked_ = false;
    cloud_clears_hooked_ = false;
    result_builders_hooked_ = 0;
    score_manager_get_score_hooked_ = false;
    score_manager_get_clear_hooked_ = false;
    score_manager_save_score_hooked_ = false;
    score_manager_save_clear_hooked_ = false;
    native_isolated_scores_hooked_.store(false, std::memory_order_release);

    // 1. ScorePolicy::online_eligible (0x184D530) covering all 9 upload checks across 8 ResultScenes
    ArkHookResult res{};
    if (registry.hook_inline_verified(kOwner, S::kOnlineEligible,
                                      reinterpret_cast<void*>(&hooked_online_eligible),
                                      kSafetyPriority, &res, &st.next_online_eligible)) {
        chained_handles_.push_back(res.handle);
        online_eligible_hooked_ = true;
    }

    // 2. All 7 ResultScene online-submit -> offline-completion hooks (Normal, Parallel, Beyond,
    //    World, Breached, ParallelLinkPlay, LinkPlay)
    static constexpr std::array<ResultSubmitFn, 7> kSubmitHooks = {
        &hooked_result_submit<0>, &hooked_result_submit<1>, &hooked_result_submit<2>,
        &hooked_result_submit<3>, &hooked_result_submit<4>, &hooked_result_submit<5>,
        &hooked_result_submit<6>
    };
    for (size_t i = 0; i < S::kResultSubmits.size(); ++i) {
        if (result_offline_addrs_[i] != 0 &&
            registry.hook_inline_verified(kOwner, S::kResultSubmits[i],
                                          reinterpret_cast<void*>(kSubmitHooks[i]),
                                          kSafetyPriority, &res, &st.next_result_submits[i])) {
            chained_handles_.push_back(res.handle);
            ++result_submits_hooked_;
            if (i == 0) normal_submit_hooked_ = true;
        }
    }

    // 3. Defense-in-depth transport guard on HttpClient::send (0x12D8BCC) blocking POST /score/song
    if (registry.hook_inline_verified(kOwner, bindings::HttpClientSignatures::kSend,
                                      reinterpret_cast<void*>(&hooked_http_send),
                                      kSafetyPriority, &res, &st.next_http_send)) {
        chained_handles_.push_back(res.handle);
        http_send_guard_hooked_ = true;
    }

    // 4. ScorePolicy::cloud_scores (0x106F5CC) & cloud_clears (0x0FDB150) 336B shadow filter
    if (registry.hook_inline_verified(kOwner, S::kCloudScores,
                                      reinterpret_cast<void*>(&hooked_cloud_scores),
                                      kSafetyPriority, &res, &st.next_cloud_scores)) {
        chained_handles_.push_back(res.handle);
        cloud_scores_hooked_ = true;
    }
    if (registry.hook_inline_verified(kOwner, S::kCloudClears,
                                      reinterpret_cast<void*>(&hooked_cloud_clears),
                                      kSafetyPriority, &res, &st.next_cloud_clears)) {
        chained_handles_.push_back(res.handle);
        cloud_clears_hooked_ = true;
    }

    // 5. All 5 NOT SAVED result-panel builders (ResultData + 172)
    static constexpr std::array<ResultBuilderFn, 5> kBuilderHooks = {
        &hooked_result_builder<0>, &hooked_result_builder<1>, &hooked_result_builder<2>,
        &hooked_result_builder<3>, &hooked_result_builder<4>
    };
    for (size_t i = 0; i < S::kResultBuilders.size(); ++i) {
        if (registry.hook_inline_verified(kOwner, S::kResultBuilders[i],
                                          reinterpret_cast<void*>(kBuilderHooks[i]),
                                          kSafetyPriority, &res, &st.next_result_builders[i])) {
            chained_handles_.push_back(res.handle);
            ++result_builders_hooked_;
        }
    }

    // 6. Phase 2A/2B (Route A2): ScoreManager read/write hooks for zero-pollution st3 custom scores
    if (registry.hook_inline_verified(kOwner, S::kScoreManagerGetScore,
                                      reinterpret_cast<void*>(&hooked_score_manager_get_score),
                                      kSafetyPriority, &res, &st.next_sm_get_score)) {
        chained_handles_.push_back(res.handle);
        score_manager_get_score_hooked_ = true;
    }
    if (registry.hook_inline_verified(kOwner, S::kScoreManagerGetClearType,
                                      reinterpret_cast<void*>(&hooked_score_manager_get_clear_type),
                                      kSafetyPriority, &res, &st.next_sm_get_clear)) {
        chained_handles_.push_back(res.handle);
        score_manager_get_clear_hooked_ = true;
    }
    if (registry.hook_inline_verified(kOwner, S::kScoreManagerSaveScore,
                                      reinterpret_cast<void*>(&hooked_score_manager_save_score),
                                      kSafetyPriority, &res, &st.next_sm_save_score)) {
        chained_handles_.push_back(res.handle);
        score_manager_save_score_hooked_ = true;
    }
    if (registry.hook_inline_verified(kOwner, S::kScoreManagerSaveClearType,
                                      reinterpret_cast<void*>(&hooked_score_manager_save_clear_type),
                                      kSafetyPriority, &res, &st.next_sm_save_clear)) {
        chained_handles_.push_back(res.handle);
        score_manager_save_clear_hooked_ = true;
    }
    const bool all_sm_hooked = score_manager_get_score_hooked_ && score_manager_get_clear_hooked_ &&
                               score_manager_save_score_hooked_ && score_manager_save_clear_hooked_ &&
                               game_result_create_addr_ != 0 && ref_retain_addr_ != 0;
    native_isolated_scores_hooked_.store(all_sm_hooked, std::memory_order_release);

    inline_installed_ = online_eligible_hooked_ || result_submits_hooked_ > 0 ||
                        http_send_guard_hooked_ || cloud_scores_hooked_ ||
                        cloud_clears_hooked_ || result_builders_hooked_ > 0 || all_sm_hooked;
    if (!inline_installed_) {
        st.instance.store(nullptr, std::memory_order_release);
        registry_ = nullptr;
        return false;
    }

    if (logger_) {
        logger_->log(ARK_LOG_INFO, "OnlineIsolator",
                     "Installed M5.4/Phase2 chained isolation hooks: eligible=" +
                         std::string(online_eligible_hooked_ ? "1" : "0") +
                         " submits=" + std::to_string(result_submits_hooked_) + "/7" +
                         " http_guard=" + (http_send_guard_hooked_ ? "1" : "0") +
                         " cloud_scores=" + (cloud_scores_hooked_ ? "1" : "0") +
                         " cloud_clears=" + (cloud_clears_hooked_ ? "1" : "0") +
                         " not_saved_builders=" + std::to_string(result_builders_hooked_) + "/5" +
                         " score_mgr_isolated=" + (all_sm_hooked ? "1" : "0") +
                         " sqlite=" + (sqlite_.ready() ? "ready" : "unavailable"));
    }
    return true;
}

void OnlineSyncIsolator::uninstall_inline_hooks() {
    if (!inline_installed_) return;
    if (registry_) {
        for (uint64_t h : chained_handles_) {
            registry_->unhook(h);
        }
        chained_handles_.clear();
        registry_ = nullptr;
    }
    inline_installed_ = false;
    online_eligible_hooked_ = false;
    normal_submit_hooked_ = false;
    result_submits_hooked_ = 0;
    http_send_guard_hooked_ = false;
    cloud_scores_hooked_ = false;
    cloud_clears_hooked_ = false;
    result_builders_hooked_ = 0;
    score_manager_get_score_hooked_ = false;
    score_manager_get_clear_hooked_ = false;
    score_manager_save_score_hooked_ = false;
    score_manager_save_clear_hooked_ = false;
    native_isolated_scores_hooked_.store(false, std::memory_order_release);

    auto& st = isolator_hook_state();
    st.next_online_eligible.store(nullptr, std::memory_order_release);
    for (auto& s : st.next_result_submits) {
        s.store(nullptr, std::memory_order_release);
    }
    st.next_http_send.store(nullptr, std::memory_order_release);
    st.next_cloud_scores.store(nullptr, std::memory_order_release);
    st.next_cloud_clears.store(nullptr, std::memory_order_release);
    for (auto& b : st.next_result_builders) {
        b.store(nullptr, std::memory_order_release);
    }
    st.next_sm_get_score.store(nullptr, std::memory_order_release);
    st.next_sm_get_clear.store(nullptr, std::memory_order_release);
    st.next_sm_save_score.store(nullptr, std::memory_order_release);
    st.next_sm_save_clear.store(nullptr, std::memory_order_release);
    st.instance.store(nullptr, std::memory_order_release);
    st.image_base.store(0, std::memory_order_release);
    for (auto& a : st.result_offline_addrs) {
        a.store(0, std::memory_order_release);
    }
    drain_retired_synthetic_results(/*include_active=*/true);
}

bool OnlineSyncIsolator::is_official_server_url(std::string_view url) noexcept {
    const size_t scheme = url.find("://");
    if (scheme == std::string_view::npos) return false;
    const auto rest = url.substr(scheme + 3);
    auto authority = rest.substr(0, rest.find_first_of("/?#\\"));
    if (const size_t at = authority.rfind('@'); at != std::string_view::npos) {
        authority = authority.substr(at + 1);
    }
    const auto host_raw = authority.substr(0, authority.find(':'));
    return core::is_official_http_host(host_raw);
}

namespace {

bool url_matches_origin_prefix(std::string_view url, std::string_view prefix) noexcept {
    if (prefix.empty() || url.size() < prefix.size()) return false;
    if (!url.starts_with(prefix)) return false;
    if (url.size() == prefix.size()) return true;
    const char next_ch = url[prefix.size()];
    return next_ch == '/' || next_ch == '?';
}

int64_t protection_time_us() {
    return std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}

} // namespace

IsolationRuntimeStatus OnlineSyncIsolator::runtime_status() const {
    std::lock_guard lock(mutex_);
    IsolationRuntimeStatus st{};
    st.online_eligible_hooked = online_eligible_hooked_;
    st.normal_submit_hooked = normal_submit_hooked_;
    st.result_submits_hooked = result_submits_hooked_;
    st.http_send_guard_hooked = http_send_guard_hooked_;
    st.cloud_scores_hooked = cloud_scores_hooked_;
    st.cloud_clears_hooked = cloud_clears_hooked_;
    st.result_builders_hooked = result_builders_hooked_;
    st.score_manager_get_score_hooked = score_manager_get_score_hooked_;
    st.score_manager_get_clear_hooked = score_manager_get_clear_hooked_;
    st.score_manager_save_score_hooked = score_manager_save_score_hooked_;
    st.score_manager_save_clear_hooked = score_manager_save_clear_hooked_;
    st.native_isolated_scores_hooked = native_isolated_scores_hooked_.load(std::memory_order_acquire);
    st.sqlite_ready = sqlite_.ready() && reload_score_rows_addr_ != 0 && rebuild_score_objects_addr_ != 0;
    st.pending_purge_count = pending_purges_.size();
    st.custom_song_policy = custom_song_policy_;
    st.sandbox_mode = sandbox_mode_.load(std::memory_order_acquire);
    st.network_mode = network_mode_.load(std::memory_order_acquire);
    st.community_mode_active =
        (st.network_mode == ARK_NET_MODE_COMMUNITY) && community_policy_.active;
    return st;
}

void OnlineSyncIsolator::set_network_mode(ArkNetworkMode mode,
                                          const CommunityIsolationPolicy& policy) {
    CommunityIsolationPolicy sanitized = policy;
    if (mode != ARK_NET_MODE_COMMUNITY || !sanitized.active ||
        sanitized.api_origin.empty() || is_official_server_url(sanitized.api_origin)) {
        sanitized.active = false;
        sanitized.allow_custom_song_scores = false;
        sanitized.allow_modified_gameplay_scores = false;
        sanitized.allow_cloud_sync_custom_songs = false;
    } else {
        while (!sanitized.api_origin.empty() && sanitized.api_origin.back() == '/') {
            sanitized.api_origin.pop_back();
        }
    }
    const ArkNetworkMode effective_mode =
        (mode == ARK_NET_MODE_COMMUNITY && !sanitized.active) ? ARK_NET_MODE_OFFICIAL : mode;
    {
        std::lock_guard lock(mutex_);
        community_policy_ = std::move(sanitized);
        network_mode_.store(effective_mode, std::memory_order_release);
        if (current_.run_id && !current_.ended && !current_.generated && effective_mode != ARK_NET_MODE_OFFICIAL)
            current_.official_sync = Destination::Blocked;
    }
    if (logger_) {
        const char* label = (effective_mode == ARK_NET_MODE_COMMUNITY) ? "COMMUNITY"
                            : (effective_mode == ARK_NET_MODE_OFFLINE) ? "OFFLINE"
                                                                       : "OFFICIAL";
        logger_->log(ARK_LOG_INFO, "OnlineIsolator",
                     std::string("Network mode updated: ") + label +
                         (effective_mode == ARK_NET_MODE_COMMUNITY
                              ? (" server=" + policy.server_id +
                                 " custom_scores=" + (policy.allow_custom_song_scores ? "1" : "0") +
                                 " mod_scores=" + (policy.allow_modified_gameplay_scores ? "1" : "0") +
                                 " cloud_custom=" + (policy.allow_cloud_sync_custom_songs ? "1" : "0"))
                              : std::string{}));
    }
}

ArkNetworkMode OnlineSyncIsolator::network_mode() const noexcept {
    return network_mode_.load(std::memory_order_acquire);
}

CommunityIsolationPolicy OnlineSyncIsolator::community_policy() const {
    std::lock_guard lock(mutex_);
    return community_policy_;
}

void OnlineSyncIsolator::set_sandbox_mode(ArkSandboxMode mode) {
    ArkSandboxMode prev;
    {
        std::lock_guard lock(mutex_);
        prev = sandbox_mode_.exchange(mode, std::memory_order_acq_rel);
        if (current_.run_id && !current_.ended && !current_.generated && mode == ARK_SANDBOX_OFFLINE)
            current_.official_sync = Destination::Blocked;
    }
    if (logger_ && prev != mode) {
        logger_->log(ARK_LOG_INFO, "OnlineIsolator",
                     std::string("Sandbox mode updated: ") +
                         (mode == ARK_SANDBOX_OFFLINE ? "OFFLINE (all score uploads blocked)" : "STANDARD"));
    }
}

ArkSandboxMode OnlineSyncIsolator::sandbox_mode() const noexcept {
    return sandbox_mode_.load(std::memory_order_acquire);
}

void OnlineSyncIsolator::log_isolation_event(std::string_view stage,
                                             std::string_view detail) const {
    if (!logger_) return;
    const bool offline = sandbox_mode_.load(std::memory_order_acquire) == ARK_SANDBOX_OFFLINE;
    logger_->log(ARK_LOG_INFO, "OnlineIsolator",
                 std::string(stage) + ": " + std::string(detail) +
                     " [sandbox=" + (offline ? "offline" : "standard") + "]");
}

void OnlineSyncIsolator::set_custom_song_score_policy(CustomSongScorePolicy policy) {
    std::lock_guard lock(mutex_);
    custom_song_policy_ = policy;
}

CustomSongScorePolicy OnlineSyncIsolator::custom_song_score_policy() const {
    std::lock_guard lock(mutex_);
    return custom_song_policy_;
}

void OnlineSyncIsolator::set_official_song_ids(std::set<std::string> official_ids) {
    std::lock_guard lock(mutex_);
    official_songs_ = std::move(official_ids);
    official_songs_known_ = true;
    const auto removed = std::erase_if(local_score_songs_, [&](const auto& id) {
        if (!official_songs_.contains(id)) return false;
        protected_songs_.erase(id);
        return true;
    });
    const auto reclassified = std::erase_if(local_chart_songs_, [&](const auto& id) {
        return official_songs_.contains(id);
    });
    if (removed || reclassified) (void)write_song_ids(local_score_ids_path_, "local_score_song_ids", local_score_songs_, &local_chart_songs_);
}

bool OnlineSyncIsolator::is_official_song(std::string_view song_id) const {
    if (song_id.empty()) return false;
    std::lock_guard lock(mutex_);
    return official_songs_.find(std::string(song_id)) != official_songs_.end();
}

bool OnlineSyncIsolator::register_protected_song(std::string_view song_id, bool keep_local_scores) {
    if (!is_valid_song_id(song_id)) return false;
    std::lock_guard lock(mutex_);
    const std::string id(song_id);
    if (official_songs_.contains(id)) return false;
    if (keep_local_scores && local_score_songs_.emplace(id).second &&
        !write_song_ids(local_score_ids_path_, "local_score_song_ids", local_score_songs_, &local_chart_songs_)) {
        local_score_songs_.erase(id);
        return false;
    }
    protected_songs_.emplace(song_id);
    return true;
}

std::vector<bool> OnlineSyncIsolator::register_protected_songs_batch(
    const std::vector<std::pair<std::string, bool>>& entries) {
    std::vector<bool> ok(entries.size(), false);
    if (entries.empty()) return ok;
    std::lock_guard lock(mutex_);
    std::vector<std::string> newly_added_local;
    std::vector<size_t> local_indices;
    for (size_t i = 0; i < entries.size(); ++i) {
        const auto& [id, keep_local] = entries[i];
        if (!is_valid_song_id(id) || official_songs_.contains(id)) continue;
        if (keep_local) {
            if (local_score_songs_.emplace(id).second) {
                newly_added_local.push_back(id);
            }
            local_indices.push_back(i);
        } else {
            protected_songs_.insert(id);
            ok[i] = true;
        }
    }
    if (!newly_added_local.empty()) {
        if (!write_song_ids(local_score_ids_path_, "local_score_song_ids", local_score_songs_, &local_chart_songs_)) {
            for (const auto& id : newly_added_local) {
                local_score_songs_.erase(id);
            }
            return ok;
        }
    }
    for (size_t idx : local_indices) {
        protected_songs_.insert(entries[idx].first);
        ok[idx] = true;
    }
    return ok;
}

void OnlineSyncIsolator::set_local_score_ids_path(std::string file_path) {
    std::lock_guard lock(mutex_);
    local_score_ids_path_ = std::move(file_path);
    LocalOnlyIds local_only;
    const auto persisted = read_song_ids(local_score_ids_path_, "local_score_song_ids", &local_only);
    for (const auto& id : local_only) {
        if (!official_songs_.contains(id)) local_chart_songs_.insert(id);
    }
    for (const auto& id : persisted) {
        if (official_songs_.contains(id)) continue;
        protected_songs_.insert(id);
        local_score_songs_.insert(id);
    }
}

void OnlineSyncIsolator::set_st3_backup_dir(std::string dir_path) {
    std::lock_guard lock(mutex_);
    st3_backup_dir_ = std::move(dir_path);
}

void OnlineSyncIsolator::register_protected_songs(const std::vector<std::string>& song_ids) {
    std::lock_guard lock(mutex_);
    for (const auto& id : song_ids) {
        if (is_valid_song_id(id)) {
            protected_songs_.insert(id);
        }
    }
}

bool OnlineSyncIsolator::unregister_protected_song(std::string_view song_id) {
    if (song_id.empty()) return false;
    std::lock_guard lock(mutex_);
    if (local_score_songs_.erase(std::string(song_id)) > 0) {
        (void)write_song_ids(local_score_ids_path_, "local_score_song_ids", local_score_songs_, &local_chart_songs_);
    }
    return protected_songs_.erase(std::string(song_id)) > 0;
}

bool OnlineSyncIsolator::is_protected_song(std::string_view song_id) const {
    if (song_id.empty()) return false;
    std::lock_guard lock(mutex_);
    return protected_songs_.find(std::string(song_id)) != protected_songs_.end();
}

size_t OnlineSyncIsolator::protected_song_count() const {
    std::lock_guard lock(mutex_);
    return protected_songs_.size();
}

namespace {
bool is_chart_presenter() noexcept {
    const auto& owner = core::current_owner();
    return owner && owner->presents_charts();
}
} // namespace

void OnlineSyncIsolator::bind_presented_chart(std::string_view song, int32_t difficulty) {
    const auto& owner = core::current_owner();
    if (!is_chart_presenter() || song.empty() || difficulty < 0 || difficulty > 4) return;
    std::lock_guard lock(mutex_);
    if (sandbox_mode_ != ARK_SANDBOX_OFFLINE || (!preparing_scene_ &&
        (!session_scene_ || current_.generated || current_.ended))) return;
    auto& slot = preparing_scene_ ? preparing_presentation_ : presented_;
    if (slot.owner && slot.owner != owner->instance_id) {
        latch_build_locked("conflicting_chart_presenter", false);
        return;
    }
    slot = {std::string(song), difficulty, owner->instance_id};
    if (!preparing_scene_) remember_local_chart_locked();
    latch_build_locked("chart_presentation", true);
}

// Community servers may normally accept custom scores. Persist the stricter
// exclusion with the score registry before allowing a presented result, so
// even a cold-start export before the next chart load excludes these songs.
void OnlineSyncIsolator::remember_local_chart_locked() {
    if (!current_.custom || active_song_id_.empty() || active_song_id_ != presented_.song ||
        official_songs_.contains(active_song_id_)) return;
    if (local_chart_songs_.insert(active_song_id_).second &&
        !write_song_ids(local_score_ids_path_, "local_score_song_ids", local_score_songs_, &local_chart_songs_)) {
        local_chart_songs_.erase(active_song_id_);
        protect_locked("local_score_registry_unavailable", true, false);
    }
}

bool OnlineSyncIsolator::local_chart_locked(std::string_view song) const noexcept {
    if (song.empty()) song = active_song_id_;
    return local_chart_songs_.contains(song) ||
           (!presented_.song.empty() && (song.empty() || song == presented_.song));
}

bool OnlineSyncIsolator::can_save_presented_chart_locked() const noexcept {
    return current_.custom && !active_song_id_.empty() && presented_.song == active_song_id_ &&
           (current_.difficulty < 0 || presented_.difficulty == current_.difficulty) &&
           local_chart_songs_.contains(active_song_id_) && !official_songs_.contains(active_song_id_) &&
           current_.policy == CustomSongScorePolicy::IsolatedNative &&
           native_isolated_scores_hooked_;
}

void OnlineSyncIsolator::protect_locked(std::string_view reason, bool modified, bool authored) {
    if (current_.run_id && (current_.generated || current_.ended)) return;
    if (reason.empty()) reason = "mod_gameplay_mutation";
    reason = reason.substr(0, 160);
    if (session_reasons_.size() < 32) session_reasons_.emplace(reason);
    if (!current_.first_protection_us) current_.first_protection_us = protection_time_us();
    if (modified && authored) {
        if (chart_native_reasons_.size() < 32) chart_native_reasons_.emplace(reason);
        current_.native = current_.official_sync = Destination::Blocked;
        if (can_save_presented_chart_locked()) {
            if (current_.reason.empty()) current_.reason = "isolated_native";
            return;
        }
        // Song identity may not be bound yet during GameScene::init chart build; defer the
        // modified/not_saved decision until begin_gameplay_session() binds the song.
        // Fail-closed: should_force_result_not_saved() still returns true while unresolved.
        if (active_song_id_.empty()) {
            return;
        }
    }
    if (current_.reason.empty() || (modified && !current_.modified)) current_.reason = reason;
    current_.modified |= modified;
    current_.not_saved = true;
    current_.native = current_.official_sync = Destination::Blocked;
    if (modified) current_.aggregate = current_.best = current_.progress = Destination::Blocked;
}

void OnlineSyncIsolator::reset_session_locked(void* scene) {
    if (current_.run_id) {
        current_.ended = true;
        if (previous_.size() >= kReceiptLimit) previous_.pop_front();
        previous_.push_back(std::move(current_));
    }
    current_ = {};
    session_scene_ = scene;
    active_song_id_.clear();
    last_result_song_id_.clear();
    session_reasons_.clear();
    chart_native_reasons_.clear();
    presented_ = {};
    pre_run_score_snapshot_.clear();
    pre_run_snapshot_song_id_.clear();
    pre_run_snapshot_active_ = false;
    if (reflect_isolation_latched_) protect_locked("engine_reflect:latched", true, false);
    if (scene && preparing_scene_ == scene) {
        presented_ = std::move(preparing_presentation_);
        if (!preparing_reasons_.empty() || !preparing_chart_native_reasons_.empty()) {
            current_.first_protection_us = preparing_since_;
        }
        for (const auto& reason : preparing_reasons_) protect_locked(reason, true, false);
        for (const auto& reason : preparing_chart_native_reasons_) {
            if (session_reasons_.size() < 32) session_reasons_.emplace(reason);
            if (chart_native_reasons_.size() < 32) chart_native_reasons_.emplace(reason);
            current_.native = current_.official_sync = Destination::Blocked;
        }
    }
    preparing_scene_ = nullptr;
    preparing_reasons_.clear();
    preparing_chart_native_reasons_.clear();
    preparing_presentation_ = {};
    preparing_since_ = 0;
}

void OnlineSyncIsolator::begin_gameplay_session_for_scene(void* scene) {
    std::lock_guard lock(mutex_);
    if (scene && scene == session_scene_) return;
    if (session_scene_ && current_.run_id && !current_.ended) {
        if (!scene) return;
        if (preparing_scene_ != scene) {
            preparing_scene_ = scene;
            preparing_reasons_.clear();
            preparing_chart_native_reasons_.clear();
            preparing_presentation_ = {};
            preparing_since_ = 0;
        }
        return;
    }
    reset_session_locked(scene);
}

void OnlineSyncIsolator::begin_gameplay_session(std::string_view song_id, void* scene) {
    std::lock_guard lock(mutex_);
    if (current_.run_id && !current_.ended && (!scene || scene != session_scene_)) return;
    if (!scene || scene != session_scene_) reset_session_locked(scene);
    if (song_id.empty() || !active_song_id_.empty()) return;
    active_song_id_ = song_id;
    last_result_song_id_ = active_song_id_;
    current_.song_id = active_song_id_;
    current_.policy = custom_song_policy_;
    current_.custom = protected_songs_.contains(active_song_id_) && !official_songs_.contains(active_song_id_);
    remember_local_chart_locked();
    if (!chart_native_reasons_.empty() && !can_save_presented_chart_locked()) {
        protect_locked(*chart_native_reasons_.begin(), true, false);
    }
    if (!current_.custom) return;
    current_.native = current_.official_sync = Destination::Blocked;
    current_.first_protection_us = current_.first_protection_us ? current_.first_protection_us : protection_time_us();
    if (current_.policy != CustomSongScorePolicy::IsolatedNative || !native_isolated_scores_hooked_) {
        protect_locked("protected_custom_song", false, false);
        return;
    }
    if (current_.reason.empty()) current_.reason = "isolated_native";
    pre_run_snapshot_song_id_ = active_song_id_;
    pre_run_snapshot_active_ = true;
    for (int32_t d = 0; d <= 4; ++d) {
        const auto it = isolated_scores_.find(make_isolated_score_key(active_song_id_, d));
        if (it != isolated_scores_.end()) pre_run_score_snapshot_[d] = it->second;
    }
}

void OnlineSyncIsolator::bind_result_run(const void* scene, uint64_t id, uint64_t generation,
                                          int32_t difficulty, uint64_t revision) {
    const bool ready = result_isolation_ready(runtime_status());
    std::lock_guard lock(mutex_);
    if (!scene || scene != session_scene_ || !id || (current_.run_id && current_.run_id != id)) return;
    if (current_.generated || current_.ended) return;
    current_.run_id = id;
    current_.scene_generation = generation;
    current_.chart_revision = revision;
    current_.difficulty = difficulty;
    current_.isolation_ready = ready;
    if (sandbox_mode_ == ARK_SANDBOX_OFFLINE || network_mode_ != ARK_NET_MODE_OFFICIAL)
        current_.official_sync = Destination::Blocked;
}

void OnlineSyncIsolator::bind_result_profile(uint64_t id, uint64_t scope) {
    std::lock_guard lock(mutex_);
    if (id && current_.run_id == id && !current_.profile_scope && !current_.generated)
        current_.profile_scope = scope;
}

std::optional<ResultReceipt> OnlineSyncIsolator::claim_result(
    uint64_t id, std::string_view song, int32_t difficulty, uint64_t revision) {
    std::lock_guard lock(mutex_);
    if (!id || current_.run_id != id || current_.generated || current_.ended ||
        current_.song_id != song || current_.difficulty != difficulty) return {};
    if (revision && revision < current_.chart_revision) return {};
    if (!chart_native_reasons_.empty() && !can_save_presented_chart_locked())
        protect_locked("unresolved_chart_presentation", true);
    current_.generated = true;
    if (revision) current_.chart_revision = revision;
    if (current_.reason.empty()) current_.reason = "unmodified";
    if (current_.official_sync == Destination::Unknown) current_.official_sync = Destination::Planned;
    current_.history = Destination::Planned;
    if (!current_.modified) current_.best = current_.progress = Destination::Planned;
    return current_;
}

void OnlineSyncIsolator::complete_result(const ResultReceipt& evidence) {
    std::lock_guard lock(mutex_);
    const auto finish = [&](ResultReceipt& r) {
        if (r.run_id != evidence.run_id || !r.generated || r.history != Destination::Planned) return false;
        r.history = evidence.history;
        r.aggregate = evidence.aggregate;
        r.best = evidence.best;
        r.progress = evidence.progress;
        r.progress_saved = evidence.progress_saved;
        r.progress_failed = evidence.progress_failed;
        r.request_id = evidence.request_id;
        r.catalog_revision = evidence.catalog_revision;
        r.asset_revision = evidence.asset_revision;
        if (evidence.reason == "profile_changed" || evidence.reason == "profile_unknown")
            r.reason = evidence.reason;
        return true;
    };
    if (!finish(current_)) for (auto& r : previous_) if (finish(r)) break;
}

std::optional<ResultReceipt> OnlineSyncIsolator::result_receipt(uint64_t id) const {
    std::lock_guard lock(mutex_);
    if (current_.run_id && (!id || current_.run_id == id)) return current_;
    for (auto it = previous_.rbegin(); it != previous_.rend(); ++it)
        if (it->run_id == id) return *it;
    return {};
}

bool OnlineSyncIsolator::has_result_session() const {
    std::lock_guard lock(mutex_);
    return session_scene_ || (current_.run_id && current_.modified);
}

void OnlineSyncIsolator::end_gameplay_session(const void* expected_scene) {
    {
        std::lock_guard lock(mutex_);
        if (expected_scene && session_scene_ != expected_scene) {
            if (preparing_scene_ == expected_scene) {
                preparing_scene_ = nullptr;
                preparing_reasons_.clear();
                preparing_chart_native_reasons_.clear();
                preparing_presentation_ = {};
            }
            return;
        }
        session_scene_ = nullptr;
        current_.ended = true;
        last_result_song_id_.clear();
    }
    drain_retired_synthetic_results(/*include_active=*/false);
}

std::string OnlineSyncIsolator::active_song_id() const {
    std::lock_guard lock(mutex_);
    return active_song_id_;
}

void OnlineSyncIsolator::set_last_result_song_id(std::string_view song_id) {
    std::lock_guard lock(mutex_);
    last_result_song_id_.assign(song_id.data(), song_id.size());
}

std::string OnlineSyncIsolator::last_result_song_id() const {
    std::lock_guard lock(mutex_);
    return last_result_song_id_;
}

void OnlineSyncIsolator::drain_retired_synthetic_results(bool include_active) {
    std::vector<void*> to_release;
    {
        std::lock_guard lock(synthetic_cache_mutex_);
        to_release.swap(retired_synthetic_results_);
        if (include_active) {
            for (auto& [_, cached] : synthetic_game_results_) {
                if (cached.native_result_ptr) to_release.push_back(cached.native_result_ptr);
            }
            synthetic_game_results_.clear();
        }
    }
    if (ref_release_addr_ != 0) {
        auto release_fn = reinterpret_cast<RefRetainFn>(ref_release_addr_);
        for (void* ptr : to_release) {
            if (ptr) release_fn(ptr);
        }
    }
}

bool OnlineSyncIsolator::protect_write(const void* scene, uint64_t run, std::string_view reason) {
    const bool ready = result_isolation_ready(runtime_status());
    std::lock_guard lock(mutex_);
    if (!ready || sandbox_mode_ != ARK_SANDBOX_OFFLINE ||
        (scene && session_scene_ != scene) || (run && run != current_.run_id) ||
        current_.generated || current_.ended) return false;
    current_.isolation_ready = true;
    const auto& owner = core::current_owner();
    // During the source callback the presenter releases its previous
    // visual targets and stages the next chart before returning success.
    // Defer those writes until the same instance confirms the source.
    if (is_chart_presenter() && !presented_.owner && active_song_id_.empty())
        presented_.owner = owner->instance_id;
    protect_locked(reason, true, is_chart_presenter() && owner->instance_id == presented_.owner);
    return true;
}

void OnlineSyncIsolator::mark_session_modified(std::string_view reason) {
    std::lock_guard lock(mutex_);
    protect_locked(reason, true, false);
}

bool OnlineSyncIsolator::protect_build(std::string_view reason) {
    return protect_build_impl(reason, is_chart_presenter());
}

bool OnlineSyncIsolator::protect_chart_feature(std::string_view reason) {
    return protect_build_impl(reason, !core::current_owner() || is_chart_presenter());
}

bool OnlineSyncIsolator::protect_build_impl(std::string_view reason, bool authored) {
    if (!result_isolation_ready(runtime_status())) return false;
    std::lock_guard lock(mutex_);
    if (sandbox_mode_ != ARK_SANDBOX_OFFLINE ||
        (!preparing_scene_ && (!session_scene_ || current_.generated || current_.ended))) return false;
    latch_build_locked(reason, authored);
    return true;
}

void OnlineSyncIsolator::latch_chart_not_saved(std::string_view reason) {
    std::lock_guard lock(mutex_);
    latch_build_locked(reason, is_chart_presenter());
}

void OnlineSyncIsolator::latch_chart_feature(std::string_view reason) {
    std::lock_guard lock(mutex_);
    latch_build_locked(reason, !core::current_owner() || is_chart_presenter());
}

void OnlineSyncIsolator::latch_build_locked(std::string_view reason, bool authored) {
    if (preparing_scene_) {
        if (!preparing_since_) preparing_since_ = protection_time_us();
        if (authored) {
            if (preparing_chart_native_reasons_.size() < 32) {
                preparing_chart_native_reasons_.emplace(reason.substr(0, 160));
            }
        } else if (preparing_reasons_.size() < 32) {
            preparing_reasons_.emplace(reason.substr(0, 160));
        }
    } else {
        protect_locked(reason, true, authored);
    }
}

void OnlineSyncIsolator::set_force_not_saved(bool force) {
    if (force) mark_session_modified("explicit_not_saved");
}

bool OnlineSyncIsolator::is_session_modified() const {
    std::lock_guard lock(mutex_);
    return current_.modified || (!chart_native_reasons_.empty() && !can_save_presented_chart_locked());
}

bool OnlineSyncIsolator::is_force_not_saved() const {
    return should_force_result_not_saved();
}

std::vector<std::string> OnlineSyncIsolator::modification_reasons() const {
    std::lock_guard lock(mutex_);
    return {session_reasons_.begin(), session_reasons_.end()};
}

bool OnlineSyncIsolator::custom_locked(std::string_view song) const {
    return (current_.custom && (song.empty() || song == active_song_id_)) || (!song.empty() && protected_songs_.contains(std::string(song)));
}

bool OnlineSyncIsolator::should_force_result_not_saved(std::string_view song, const void* scene) const {
    std::lock_guard lock(mutex_);
    if (scene && session_scene_ != scene) return false;
    if (current_.not_saved || reflect_isolation_latched_) return true;
    if (!chart_native_reasons_.empty() && !can_save_presented_chart_locked()) return true;
    const auto policy = current_.custom ? current_.policy : custom_song_policy_;
    return custom_locked(song) && (policy != CustomSongScorePolicy::IsolatedNative || !native_isolated_scores_hooked_);
}

bool OnlineSyncIsolator::is_gameplay_modified_not_saved(std::string_view) const {
    std::lock_guard lock(mutex_);
    return current_.modified || reflect_isolation_latched_ ||
           (!chart_native_reasons_.empty() && !can_save_presented_chart_locked());
}

bool OnlineSyncIsolator::should_isolate_native_scores(std::string_view song_id) const {
    std::lock_guard lock(mutex_);
    if (song_id.empty() || official_songs_.contains(std::string(song_id))) return false;
    if (song_id == active_song_id_ && current_.custom)
        return current_.policy == CustomSongScorePolicy::IsolatedNative;
    return custom_song_policy_ == CustomSongScorePolicy::IsolatedNative &&
           protected_songs_.contains(std::string(song_id));
}

bool OnlineSyncIsolator::block_native_write(std::string_view song_id) const {
    std::lock_guard lock(mutex_);
    const bool modified = current_.modified || (!chart_native_reasons_.empty() && !can_save_presented_chart_locked());
    return (modified && (song_id.empty() || active_song_id_.empty() || song_id == active_song_id_)) ||
           custom_locked(song_id) || reflect_isolation_latched_;
}

int32_t OnlineSyncIsolator::lamp_to_native_clear_type(int32_t clear_lamp) noexcept {
    switch (clear_lamp) {
        case 1: return 0; // TrackLost
        case 2: return 4; // EasyClear
        case 3: return 1; // NormalClear
        case 4: return 5; // HardClear
        case 5: return 2; // FullRecall
        case 6: return 3; // PureMemory
        default: return -1; // None / unplayed
    }
}

int32_t OnlineSyncIsolator::native_clear_type_to_lamp(int32_t native_clear_type) noexcept {
    switch (native_clear_type) {
        case 0: return 1; // TrackLost
        case 4: return 2; // EasyClear
        case 1: return 3; // NormalClear
        case 5: return 4; // HardClear
        case 2: return 5; // FullRecall
        case 3: return 6; // PureMemory
        default: return 0; // None
    }
}

bool OnlineSyncIsolator::should_block_online_submit(std::string_view song_id,
                                                    uintptr_t return_rva) const {
    if (return_rva != 0 && !is_result_upload_check_rva(return_rva, bindings_.get())) {
        return false;
    }
    std::lock_guard lock(mutex_);
    if (local_chart_locked(song_id) || current_.modified || reflect_isolation_latched_ ||
        network_mode_ == ARK_NET_MODE_OFFLINE) return true;
    if (network_mode_ == ARK_NET_MODE_COMMUNITY && community_policy_.active)
        return custom_locked(song_id) && !community_policy_.allow_custom_song_scores;
    if (custom_partner_active_.load(std::memory_order_acquire)) return true;
    return current_.official_sync == Destination::Blocked ||
           sandbox_mode_ == ARK_SANDBOX_OFFLINE || custom_locked(song_id);
}

bool OnlineSyncIsolator::should_block_http_score_upload(std::string_view target_url,
                                                        std::string_view song_id) const {
    std::lock_guard lock(mutex_);
    if (local_chart_locked(song_id) || current_.modified || reflect_isolation_latched_ ||
        network_mode_ == ARK_NET_MODE_OFFLINE) return true;
    const bool custom = custom_locked(song_id);
    if (network_mode_ == ARK_NET_MODE_COMMUNITY && community_policy_.active &&
        !target_url.empty() && !is_official_server_url(target_url) &&
        url_matches_origin_prefix(target_url, community_policy_.api_origin))
        return custom && !community_policy_.allow_custom_song_scores;
    if (custom_partner_active_.load(std::memory_order_acquire)) return true;
    return custom || current_.official_sync == Destination::Blocked || sandbox_mode_ == ARK_SANDBOX_OFFLINE;
}

void OnlineSyncIsolator::set_custom_partner_active(bool active, int32_t native_partner_id) {
    const bool eff_active = active && native_partner_id >= 150;
    custom_partner_active_.store(eff_active, std::memory_order_release);
    active_custom_partner_native_id_.store(eff_active ? native_partner_id : -1, std::memory_order_release);
    if (logger_) {
        logger_->log(ARK_LOG_INFO, "OnlineIsolator",
                     eff_active ? ("Custom partner isolation armed: native_id=" + std::to_string(native_partner_id))
                                : "Custom partner isolation disarmed");
    }
}

bool OnlineSyncIsolator::is_custom_partner_active() const noexcept {
    return custom_partner_active_.load(std::memory_order_acquire);
}

int32_t OnlineSyncIsolator::active_custom_partner_native_id() const noexcept {
    return active_custom_partner_native_id_.load(std::memory_order_acquire);
}

bool OnlineSyncIsolator::should_block_http_character_sync(std::string_view target_url) const {
    // Protect both favorite_character AND user/me/character* whenever custom
    // partner catalog slots are exposed (including the very first selection
    // switch before custom_partner_active_ is armed).
    const bool catalog_or_custom =
        partner_catalog_active_.load(std::memory_order_acquire) ||
        custom_partner_active_.load(std::memory_order_acquire);
    if (partner_endpoint(target_url) == kFavoriteCharacter) {
        return catalog_or_custom;
    }
    if (!catalog_or_custom) {
        return false;
    }
    if (target_url.empty() || is_official_server_url(target_url)) {
        return true;
    }
    std::lock_guard lock(mutex_);
    if (network_mode_ == ARK_NET_MODE_COMMUNITY && community_policy_.active &&
        url_matches_origin_prefix(target_url, community_policy_.api_origin)) {
        return false;
    }
    return true;
}

bool OnlineSyncIsolator::should_exclude_from_cloud_sync(std::string_view song_id) const {
    if (song_id.empty()) return false;
    std::lock_guard lock(mutex_);
    const auto net_mode = network_mode_.load(std::memory_order_acquire);
    if (local_chart_locked(song_id) || reflect_isolation_latched_ || (current_.modified && song_id == active_song_id_)) {
        return true;
    }
    if (!custom_locked(song_id)) return false;
    if (net_mode == ARK_NET_MODE_COMMUNITY && community_policy_.active &&
        community_policy_.allow_cloud_sync_custom_songs) {
        return false;
    }
    return true;
}

bool OnlineSyncIsolator::is_reflect_isolation_latched() const {
    std::lock_guard lock(mutex_);
    return reflect_isolation_latched_;
}

bool OnlineSyncIsolator::should_block_official_http_request(std::string_view target_url) const {
    if (target_url.empty() || !is_official_server_url(target_url)) {
        return false;
    }
    std::lock_guard lock(mutex_);
    return reflect_isolation_latched_;
}

bool OnlineSyncIsolator::enforce_offline_reflect_guard(std::string_view mod_id,
                                                       std::string_view action,
                                                       bool require_native_hooks,
                                                       std::string* out_error) {
    if (!allows_playfield_mutation(mod_id)) {
        if (out_error) *out_error = "A scene controller owns the active playfield";
        return false;
    }
    if (sandbox_mode_.load(std::memory_order_acquire) != ARK_SANDBOX_OFFLINE) {
        if (out_error) {
            *out_error = "engine reflection mutation requires ARK_SANDBOX_OFFLINE";
        }
        return false;
    }
    std::string reason = "engine_reflect:";
    reason.append(mod_id.empty() ? "unknown" : mod_id);
    if (!action.empty()) {
        reason.push_back(':');
        reason.append(action);
    }
    {
        std::lock_guard lock(mutex_);
        if (sandbox_mode_ != ARK_SANDBOX_OFFLINE) return false;
        if (require_native_hooks &&
            !(http_send_guard_hooked_ && normal_submit_hooked_ && result_builders_hooked_ != 0)) {
            if (out_error) {
                *out_error = "OnlineSyncIsolator native isolation hooks are not active";
            }
            return false;
        }
        reflect_isolation_latched_ = true;
        protect_locked(reason, true);
    }
    log_isolation_event("engine_reflect_offline_lock", reason);
    return true;
}

void OnlineSyncIsolator::set_purge_queue_path(std::string file_path) {
    std::lock_guard lock(mutex_);
    purge_queue_path_ = std::move(file_path);
    load_purge_queue_locked();
}

void OnlineSyncIsolator::load_purge_queue_locked() {
    pending_purges_ = read_song_ids(purge_queue_path_, "score_purge_queue");
}

void OnlineSyncIsolator::save_purge_queue_locked() const {
    (void)write_song_ids(purge_queue_path_, "score_purge_queue", pending_purges_);
}

bool OnlineSyncIsolator::validate_purgeable_custom_id_locked(std::string_view song_id,
                                                             std::string* out_error) const {
    if (!is_valid_song_id(song_id)) {
        if (out_error) *out_error = "Invalid song_id for score purge: " + std::string(song_id);
        return false;
    }
    const std::string id(song_id);
    // HARD SAFETY BOUNDARY: NEVER delete scores belonging to an official song!
    if (official_songs_.count(id) > 0) {
        if (out_error) *out_error = "Refused SQLite score purge for official song_id: " + id;
        return false;
    }
    // If official catalog hasn't been indexed yet, require the song_id to be explicitly registered as custom.
    if (!official_songs_known_ && protected_songs_.count(id) == 0) {
        if (out_error) {
            *out_error = "Refused SQLite score purge for unregistered song_id before official catalog is loaded: " + id;
        }
        return false;
    }
    return true;
}

bool OnlineSyncIsolator::execute_sqlite_purge_locked(const std::vector<std::string>& song_ids,
                                                     bool* out_db_unavailable,
                                                     std::string* out_error) {
    if (out_db_unavailable) *out_db_unavailable = false;
    if (song_ids.empty()) return true;

    if (!sqlite_.ready() || host_base_ == 0 ||
        reload_score_rows_addr_ == 0 || rebuild_score_objects_addr_ == 0) {
        if (out_db_unavailable) *out_db_unavailable = true;
        if (out_error) *out_error = "Host SQLite score purge symbols unavailable on this platform";
        return false;
    }
    std::lock_guard sqlite_lock(sqlite_mutex_);

    const auto& b = bindings_.get();
    const auto score_mgr_view = bindings::GameManagerView::from_isolation_global(host_base_, b).score_manager();
    void* score_mgr = score_mgr_view.raw();
    void* db = score_mgr_view.db();
    if (!db) {
        if (out_db_unavailable) *out_db_unavailable = true;
        if (out_error) *out_error = "Native ScoreManager SQLite database is not yet open";
        return false;
    }

    if (sqlite_.exec(db, "SAVEPOINT ark_custom_score_purge", nullptr, nullptr, nullptr) != 0) {
        if (out_error) *out_error = "Failed to open SQLite SAVEPOINT for custom score purge";
        return false;
    }

    static constexpr const char* kQueries[] = {
        "DELETE FROM scores WHERE songId=?1",
        "DELETE FROM cleartypes WHERE songId=?1"
    };
    bool ok = true;
    for (const char* sql_text : kQueries) {
        for (const auto& id : song_ids) {
            void* stmt = nullptr;
            if (sqlite_.prepare(db, sql_text, -1, &stmt, nullptr) != 0 || !stmt) {
                if (stmt) sqlite_.finalize(stmt);
                ok = false;
                break;
            }
            const int bound = sqlite_.bind_text(
                stmt, 1, id.c_str(), static_cast<int>(id.size()),
                reinterpret_cast<void (*)(void*)>(-1)); // SQLITE_TRANSIENT
            const int stepped = (bound == 0) ? sqlite_.step(stmt) : bound;
            const int finalized = sqlite_.finalize(stmt);
            // SQLITE_DONE == 101
            if (stepped != 101 || finalized != 0) {
                ok = false;
                break;
            }
        }
        if (!ok) break;
    }

    if (!ok) {
        (void)sqlite_.exec(db, "ROLLBACK TO ark_custom_score_purge", nullptr, nullptr, nullptr);
        (void)sqlite_.exec(db, "RELEASE ark_custom_score_purge", nullptr, nullptr, nullptr);
        if (out_error) *out_error = "SQLite custom score purge rolled back after statement error";
        return false;
    }

    if (sqlite_.exec(db, "RELEASE ark_custom_score_purge", nullptr, nullptr, nullptr) != 0) {
        (void)sqlite_.exec(db, "ROLLBACK TO ark_custom_score_purge", nullptr, nullptr, nullptr);
        (void)sqlite_.exec(db, "RELEASE ark_custom_score_purge", nullptr, nullptr, nullptr);
        if (out_error) *out_error = "Failed to release SQLite SAVEPOINT for custom score purge";
        return false;
    }

    // Rebuild live ScoreManager caches in exact native startup order.
    reinterpret_cast<ScoreManagerFn>(reload_score_rows_addr_)(score_mgr);
    reinterpret_cast<ScoreManagerFn>(rebuild_score_objects_addr_)(score_mgr);
    if (logger_) {
        logger_->log(ARK_LOG_INFO, "OnlineIsolator",
                     "Purged native local SQLite scores for " + std::to_string(song_ids.size()) +
                         " custom song(s) and rebuilt ScoreManager caches");
    }
    return true;
}

bool OnlineSyncIsolator::queue_custom_song_score_purge(const std::vector<std::string>& song_ids,
                                                       std::string* out_error) {
    if (song_ids.empty()) return true;
    std::lock_guard lock(mutex_);
    for (const auto& id : song_ids) {
        if (!validate_purgeable_custom_id_locked(id, out_error)) {
            return false;
        }
    }
    for (const auto& id : song_ids) {
        pending_purges_.insert(id);
    }
    save_purge_queue_locked();
    return true;
}

bool OnlineSyncIsolator::purge_custom_song_scores(const std::vector<std::string>& song_ids,
                                                  std::string* out_error) {
    if (song_ids.empty()) return true;
    std::lock_guard lock(mutex_);
    for (const auto& id : song_ids) {
        if (!validate_purgeable_custom_id_locked(id, out_error)) {
            return false;
        }
    }

    bool db_unavailable = false;
    if (execute_sqlite_purge_locked(song_ids, &db_unavailable, out_error)) {
        bool queue_changed = false;
        for (const auto& id : song_ids) {
            if (pending_purges_.erase(id) > 0) queue_changed = true;
        }
        if (queue_changed) save_purge_queue_locked();
        return true;
    }

    if (db_unavailable) {
        for (const auto& id : song_ids) {
            pending_purges_.insert(id);
        }
        save_purge_queue_locked();
    }
    return false;
}

size_t OnlineSyncIsolator::flush_pending_score_purges(std::string* out_error) {
    std::lock_guard lock(mutex_);
    if (pending_purges_.empty()) return 0;

    std::vector<std::string> valid_ids;
    std::vector<std::string> rejected_ids;
    for (const auto& id : pending_purges_) {
        if (validate_purgeable_custom_id_locked(id, nullptr)) {
            valid_ids.push_back(id);
        } else {
            rejected_ids.push_back(id);
        }
    }
    // Drop any queued entry that later became an official song ID!
    for (const auto& bad : rejected_ids) {
        pending_purges_.erase(bad);
    }
    if (!rejected_ids.empty()) {
        save_purge_queue_locked();
    }
    if (valid_ids.empty()) return 0;

    bool db_unavailable = false;
    if (execute_sqlite_purge_locked(valid_ids, &db_unavailable, out_error)) {
        for (const auto& id : valid_ids) {
            pending_purges_.erase(id);
        }
        save_purge_queue_locked();
        return valid_ids.size();
    }
    return 0;
}

std::vector<std::string> OnlineSyncIsolator::pending_score_purges() const {
    std::lock_guard lock(mutex_);
    return {pending_purges_.begin(), pending_purges_.end()};
}

std::vector<NativeLocalScoreRecord> OnlineSyncIsolator::read_native_local_scores() const {
    std::vector<NativeLocalScoreRecord> out;
    if (!sqlite_.read_ready() || host_base_ == 0) return out;
    std::lock_guard sqlite_lock(sqlite_mutex_);

    const auto& b = bindings_.get();
    const auto score_mgr_view = bindings::GameManagerView::from_isolation_global(host_base_, b).score_manager();
    void* db = score_mgr_view.db();
    if (!db) return out;

    auto clear_rank = [](int32_t ct) noexcept -> int32_t {
        switch (ct) {
            case 3: return 6; // Pure Memory
            case 2: return 5; // Full Recall
            case 5: return 4; // Hard Clear
            case 1: return 3; // Normal Clear
            case 4: return 2; // Easy Clear
            case 0: return 1; // Track Lost
            default: return 0;
        }
    };

    std::unordered_map<std::string, NativeLocalScoreRecord> bests;

    {
        static constexpr const char* kScoreSql =
            "SELECT songId, songDifficulty, score, shinyPerfectCount, perfectCount, nearCount, missCount, date FROM scores";
        void* stmt = nullptr;
        if (sqlite_.prepare(db, kScoreSql, -1, &stmt, nullptr) == 0 && stmt) {
            while (sqlite_.step(stmt) == 100) { // SQLITE_ROW
                const unsigned char* raw_id = sqlite_.column_text(stmt, 0);
                if (!raw_id || !raw_id[0]) continue;
                std::string sid(reinterpret_cast<const char*>(raw_id));
                const int32_t diff = sqlite_.column_int(stmt, 1);
                const int32_t score = sqlite_.column_int(stmt, 2);
                if (diff < 0 || diff > 4 || score <= 0) continue;

                const std::string key = sid + "#" + std::to_string(diff);
                auto& rec = bests[key];
                if (rec.song_id.empty() || score > rec.score) {
                    rec.song_id = std::move(sid);
                    rec.difficulty = diff;
                    rec.score = score;
                    rec.max_pure = sqlite_.column_int(stmt, 3);
                    rec.pure = sqlite_.column_int(stmt, 4);
                    rec.far = sqlite_.column_int(stmt, 5);
                    rec.lost = sqlite_.column_int(stmt, 6);
                    rec.date = sqlite_.column_int64 ? sqlite_.column_int64(stmt, 7)
                                                     : static_cast<int64_t>(sqlite_.column_int(stmt, 7));
                }
            }
            (void)sqlite_.finalize(stmt);
        }
    }

    {
        static constexpr const char* kClearSql =
            "SELECT songId, songDifficulty, clearType FROM cleartypes";
        void* stmt = nullptr;
        if (sqlite_.prepare(db, kClearSql, -1, &stmt, nullptr) == 0 && stmt) {
            while (sqlite_.step(stmt) == 100) { // SQLITE_ROW
                const unsigned char* raw_id = sqlite_.column_text(stmt, 0);
                if (!raw_id || !raw_id[0]) continue;
                std::string sid(reinterpret_cast<const char*>(raw_id));
                const int32_t diff = sqlite_.column_int(stmt, 1);
                const int32_t ct = sqlite_.column_int(stmt, 2);
                if (diff < 0 || diff > 4) continue;

                const std::string key = sid + "#" + std::to_string(diff);
                auto it = bests.find(key);
                if (it != bests.end()) {
                    if (clear_rank(ct) > clear_rank(it->second.clear_type)) {
                        it->second.clear_type = ct;
                    }
                }
            }
            (void)sqlite_.finalize(stmt);
        }
    }

    out.reserve(bests.size());
    for (auto& [_, rec] : bests) {
        out.push_back(std::move(rec));
    }
    std::sort(out.begin(), out.end(), [](const NativeLocalScoreRecord& a, const NativeLocalScoreRecord& b) {
        if (a.song_id != b.song_id) return a.song_id < b.song_id;
        return a.difficulty < b.difficulty;
    });
    return out;
}

void OnlineSyncIsolator::sync_isolated_custom_scores(const std::vector<IsolatedScoreEntry>& entries) {
    std::lock_guard lock(mutex_);
    isolated_scores_.clear();
    isolated_scores_.reserve(entries.size());
    for (const auto& e : entries) {
        if (e.song_id.empty() || e.difficulty < 0 || e.difficulty > 4) continue;
        isolated_scores_[make_isolated_score_key(e.song_id, e.difficulty)] = e;
    }
}

void OnlineSyncIsolator::upsert_isolated_custom_score(const IsolatedScoreEntry& entry) {
    if (entry.song_id.empty() || entry.difficulty < 0 || entry.difficulty > 4) return;
    std::lock_guard lock(mutex_);
    isolated_scores_[make_isolated_score_key(entry.song_id, entry.difficulty)] = entry;
}

void OnlineSyncIsolator::remove_isolated_custom_score(std::string_view song_id, int32_t difficulty) {
    if (song_id.empty()) return;
    std::lock_guard lock(mutex_);
    isolated_scores_.erase(make_isolated_score_key(song_id, difficulty));
}

std::optional<IsolatedScoreEntry> OnlineSyncIsolator::get_isolated_custom_score(
    std::string_view song_id, int32_t difficulty) const {
    if (song_id.empty()) return std::nullopt;
    std::lock_guard lock(mutex_);
    auto it = isolated_scores_.find(make_isolated_score_key(song_id, difficulty));
    if (it == isolated_scores_.end()) return std::nullopt;
    return it->second;
}

size_t OnlineSyncIsolator::isolated_custom_score_count() const {
    std::lock_guard lock(mutex_);
    return isolated_scores_.size();
}

std::optional<IsolatedScoreEntry> OnlineSyncIsolator::query_isolated_score_for_native(
    std::string_view song_id, int32_t difficulty) const {
    if (song_id.empty() || difficulty < 0 || difficulty > 4) return std::nullopt;
    std::lock_guard lock(mutex_);
    if (pre_run_snapshot_active_ && song_id == pre_run_snapshot_song_id_) {
        auto sit = pre_run_score_snapshot_.find(difficulty);
        if (sit == pre_run_score_snapshot_.end()) return std::nullopt;
        return sit->second;
    }
    auto it = isolated_scores_.find(make_isolated_score_key(song_id, difficulty));
    if (it == isolated_scores_.end()) return std::nullopt;
    return it->second;
}

int32_t OnlineSyncIsolator::query_isolated_clear_type_for_native(
    std::string_view song_id, int32_t difficulty) const {
    const auto rec = query_isolated_score_for_native(song_id, difficulty);
    if (!rec) return -1;
    return lamp_to_native_clear_type(rec->clear_lamp);
}

bool OnlineSyncIsolator::intercept_native_save_score(std::string_view song_id, int32_t difficulty,
                                                     int32_t score, int32_t max_pure, int32_t pure,
                                                     int32_t far, int32_t lost, int32_t gauge_type,
                                                     float hp, int64_t date) {
    if (song_id.empty() || difficulty < 0 || difficulty > 4) return false;
    std::lock_guard lock(mutex_);
    const std::string id(song_id);
    if (!custom_locked(id) && !reflect_isolation_latched_ &&
        (!current_.modified || (!active_song_id_.empty() && id != active_song_id_))) return false;
    // A native save carries no authenticated Ark run ID. With a real run,
    // only the history commit callback is allowed to update the display cache.
    const bool gameplay_mod = current_.run_id || current_.modified || reflect_isolation_latched_ ||
                              current_.policy != CustomSongScorePolicy::IsolatedNative ||
                              !current_.custom || id != active_song_id_ || official_songs_.contains(id);
    if (gameplay_mod) {
        return true; // Intercepted (do not write st3), and do not overwrite best cache.
    }
    const bool survival = (gauge_type == 2) || (gauge_type >= 6 && gauge_type <= 13);
    int32_t lamp = 1; // TrackLost
    if (survival ? (hp > 0.0f) : (hp >= 70.0f)) {
        if (lost == 0 && far == 0) lamp = 6;      // PureMemory
        else if (lost == 0) lamp = 5;             // FullRecall
        else if (survival) lamp = 4;              // HardClear
        else if (gauge_type == 1 || gauge_type == 5) lamp = 2; // EasyClear
        else lamp = 3;                            // NormalClear
    }
    const std::string key = make_isolated_score_key(song_id, difficulty);
    auto& cur = isolated_scores_[key];
    if (cur.song_id.empty() || score > cur.score) {
        cur.song_id = id;
        cur.difficulty = difficulty;
        cur.score = score;
        cur.max_pure = max_pure;
        cur.pure = pure;
        cur.far = far;
        cur.lost = lost;
        cur.updated_epoch = date > 0 ? date
                                     : std::chrono::duration_cast<std::chrono::seconds>(
                                           std::chrono::system_clock::now().time_since_epoch())
                                           .count();
    }
    if (lamp > cur.clear_lamp) {
        cur.clear_lamp = lamp;
    }
    return true;
}

bool OnlineSyncIsolator::intercept_native_save_clear_type(std::string_view song_id, int32_t difficulty,
                                                          int32_t native_clear_type) {
    if (song_id.empty() || difficulty < 0 || difficulty > 4) return false;
    std::lock_guard lock(mutex_);
    const std::string id(song_id);
    if (!custom_locked(id) && !reflect_isolation_latched_ &&
        (!current_.modified || (!active_song_id_.empty() && id != active_song_id_))) return false;
    // A native save carries no authenticated Ark run ID. With a real run,
    // only the history commit callback is allowed to update the display cache.
    const bool gameplay_mod = current_.run_id || current_.modified || reflect_isolation_latched_ ||
                              current_.policy != CustomSongScorePolicy::IsolatedNative ||
                              !current_.custom || id != active_song_id_ || official_songs_.contains(id);
    if (gameplay_mod) return true;
    const int32_t lamp = native_clear_type_to_lamp(native_clear_type);
    const std::string key = make_isolated_score_key(song_id, difficulty);
    auto& cur = isolated_scores_[key];
    if (cur.song_id.empty()) {
        cur.song_id = id;
        cur.difficulty = difficulty;
    }
    if (lamp > cur.clear_lamp) {
        cur.clear_lamp = lamp;
    }
    return true;
}

void OnlineSyncIsolator::clear_pre_run_score_snapshot() {
    std::lock_guard lock(mutex_);
    pre_run_snapshot_active_ = false;
    pre_run_score_snapshot_.clear();
    pre_run_snapshot_song_id_.clear();
}

void* OnlineSyncIsolator::get_or_build_synthetic_game_result(const IsolatedScoreEntry& entry) {
    if (game_result_create_addr_ == 0 || ref_retain_addr_ == 0) return nullptr;
    const std::string key = make_isolated_score_key(entry.song_id, entry.difficulty);
    std::lock_guard lock(synthetic_cache_mutex_);
    auto it = synthetic_game_results_.find(key);
    if (it != synthetic_game_results_.end()) {
        const auto& prev = it->second.entry;
        if (it->second.native_result_ptr &&
            prev.score == entry.score && prev.clear_lamp == entry.clear_lamp &&
            prev.max_pure == entry.max_pure && prev.pure == entry.pure &&
            prev.far == entry.far && prev.lost == entry.lost &&
            prev.updated_epoch == entry.updated_epoch) {
            return it->second.native_result_ptr;
        }
        if (it->second.native_result_ptr) {
            // Keep retired synthetic GameResult* alive to avoid dangling raw pointers in active UI.
            retired_synthetic_results_.push_back(it->second.native_result_ptr);
        }
    }
    int32_t gauge_type = 0;
    float hp = 100.0f;
    if (entry.clear_lamp == 1) {
        gauge_type = 0;
        hp = 0.0f;
    } else if (entry.clear_lamp == 2) {
        gauge_type = 1;
        hp = 100.0f;
    } else if (entry.clear_lamp == 4) {
        gauge_type = 2;
        hp = 100.0f;
    }
    const bindings::GameStdString borrowed_id = bindings::GameStdString::make_borrowed(entry.song_id);
    auto create_fn = reinterpret_cast<GameResultCreateFn>(game_result_create_addr_);
    void* obj = create_fn(
        /*db_id=*/0, entry.score, entry.max_pure, entry.pure, entry.far, entry.lost,
        /*modifier=*/0, gauge_type, hp, entry.updated_epoch, &borrowed_id,
        entry.difficulty, /*ct_flag=*/0,
        /*z1=*/0, /*z2=*/0, /*z3=*/false, /*neg1=*/-1, /*z4=*/false, /*z5=*/0);
    if (!obj) return nullptr;
    reinterpret_cast<RefRetainFn>(ref_retain_addr_)(obj);
    synthetic_game_results_[key] = CachedSyntheticScore{entry, obj};
    return obj;
}

void OnlineSyncIsolator::set_native_isolated_scores_hooked_for_test(bool hooked) noexcept {
    native_isolated_scores_hooked_.store(hooked, std::memory_order_release);
}

std::vector<std::string> OnlineSyncIsolator::list_custom_st3_song_ids() const {
    const auto rows = read_native_local_scores();
    std::set<std::string> matched;
    {
        std::lock_guard lock(mutex_);
        for (const auto& r : rows) {
            if (r.song_id.empty()) continue;
            if (official_songs_.contains(r.song_id)) continue;
            if (protected_songs_.contains(r.song_id) || local_score_songs_.contains(r.song_id)) {
                matched.insert(r.song_id);
            }
        }
    }
    return {matched.begin(), matched.end()};
}

bool OnlineSyncIsolator::backup_st3_database(std::string* out_backup_path, std::string* out_error) const {
    if (out_backup_path) out_backup_path->clear();
    if (!sqlite_.read_ready() || host_base_ == 0) {
        if (out_error) *out_error = "SQLite database handle unavailable";
        return false;
    }
    std::string backup_dir;
    {
        std::lock_guard lock(mutex_);
        backup_dir = st3_backup_dir_;
    }
    if (backup_dir.empty()) {
        if (out_error) *out_error = "st3 backup directory not configured";
        return false;
    }
    std::lock_guard sqlite_lock(sqlite_mutex_);
    const auto& b = bindings_.get();
    void* db = bindings::GameManagerView::from_isolation_global(host_base_, b).score_manager().db();
    if (!db) {
        if (out_error) *out_error = "Native ScoreManager SQLite database is not open";
        return false;
    }
    std::string db_file;
    void* stmt = nullptr;
    if (sqlite_.prepare(db, "PRAGMA database_list", -1, &stmt, nullptr) == 0 && stmt) {
        while (sqlite_.step(stmt) == 100) {
            const unsigned char* name = sqlite_.column_text(stmt, 1);
            const unsigned char* file = sqlite_.column_text(stmt, 2);
            if (name && std::strcmp(reinterpret_cast<const char*>(name), "main") == 0 && file && file[0]) {
                db_file = reinterpret_cast<const char*>(file);
                break;
            }
        }
        (void)sqlite_.finalize(stmt);
    }
    if (db_file.empty()) {
        if (out_error) *out_error = "Could not resolve active st3 file path";
        return false;
    }
    std::error_code ec;
    const auto dst_dir = core::path_from_utf8(backup_dir);
    std::filesystem::create_directories(dst_dir, ec);
    if (ec) {
        if (out_error) *out_error = "Failed to create st3 backup directory: " + ec.message();
        return false;
    }
    const auto epoch = std::chrono::duration_cast<std::chrono::seconds>(
                           std::chrono::system_clock::now().time_since_epoch())
                           .count();
    const auto dst_file = dst_dir / ("st3_backup_" + std::to_string(epoch) + ".db");
    if (sqlite_.exec) {
        (void)sqlite_.exec(db, "PRAGMA wal_checkpoint(TRUNCATE)", nullptr, nullptr, nullptr);
    }
    std::filesystem::copy_file(core::path_from_utf8(db_file), dst_file,
                               std::filesystem::copy_options::overwrite_existing, ec);
    if (ec) {
        if (out_error) *out_error = "Failed to copy st3 backup: " + ec.message();
        return false;
    }
    if (out_backup_path) *out_backup_path = core::path_to_utf8(dst_file);
    return true;
}

} // namespace ark::runtime
