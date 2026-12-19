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

std::set<std::string> read_song_ids(const std::string& path, std::string_view doc_ns) {
    std::set<std::string> ids;
    if (path.empty()) return ids;
    const auto doc = data::load_versioned_document(
        core::path_from_utf8(path), doc_ns, /*current_schema_version=*/1);
    if (doc.ok() && doc.payload.is_obj()) {
        if (const auto* arr = doc.payload.find("song_ids"); arr && arr->is_arr()) {
            for (const auto& item : *arr->as_arr()) {
                if (item.is_str()) {
                    const std::string s = item.as_str();
                    if (OnlineSyncIsolator::is_valid_song_id(s)) ids.insert(s);
                }
            }
        }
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

bool write_song_ids(const std::string& path, std::string_view doc_ns, const std::set<std::string>& ids) {
    if (path.empty()) return true;
    core::json::JsonArray arr;
    arr.reserve(ids.size());
    for (const auto& id : ids) arr.emplace_back(core::json::JsonVal{id});
    core::json::JsonObject root;
    root.emplace_back("song_ids", core::json::JsonVal{std::move(arr)});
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

thread_local std::string t_result_song_id;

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
        t_result_song_id = song_id;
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
        if (iso->should_block_online_submit(t_result_song_id, return_rva)) {
            char buf[64]{};
            std::snprintf(buf, sizeof(buf), "rva=0x%zx song=%s",
                          static_cast<size_t>(return_rva),
                          t_result_song_id.empty() ? "<none>" : t_result_song_id.c_str());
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
        if (song_id.empty()) song_id = t_result_song_id;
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
                iso->should_block_http_score_upload(*url_sv, t_result_song_id)) {
                iso->log_isolation_event("http_send_blocked", url_sv->substr(0, url_sv->find_first_of("?#")));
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
    if (!iso || !manager || iso->protected_song_count() == 0) {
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
        if (!sid.empty() && iso->should_isolate_native_scores(sid)) {
            const int64_t date = *reinterpret_cast<const int64_t*>(
                static_cast<const uint8_t*>(game_result) + 0x30);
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
        if (!sid.empty() && iso->should_isolate_native_scores(sid)) {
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
                                      kSafetyPriority, &res)) {
        st.next_online_eligible.store(res.next_fn_slot, std::memory_order_release);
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
                                          kSafetyPriority, &res)) {
            st.next_result_submits[i].store(res.next_fn_slot, std::memory_order_release);
            chained_handles_.push_back(res.handle);
            ++result_submits_hooked_;
            if (i == 0) normal_submit_hooked_ = true;
        }
    }

    // 3. Defense-in-depth transport guard on HttpClient::send (0x12D8BCC) blocking POST /score/song
    if (registry.hook_inline_verified(kOwner, bindings::HttpClientSignatures::kSend,
                                      reinterpret_cast<void*>(&hooked_http_send),
                                      kSafetyPriority, &res)) {
        st.next_http_send.store(res.next_fn_slot, std::memory_order_release);
        chained_handles_.push_back(res.handle);
        http_send_guard_hooked_ = true;
    }

    // 4. ScorePolicy::cloud_scores (0x106F5CC) & cloud_clears (0x0FDB150) 336B shadow filter
    if (registry.hook_inline_verified(kOwner, S::kCloudScores,
                                      reinterpret_cast<void*>(&hooked_cloud_scores),
                                      kSafetyPriority, &res)) {
        st.next_cloud_scores.store(res.next_fn_slot, std::memory_order_release);
        chained_handles_.push_back(res.handle);
        cloud_scores_hooked_ = true;
    }
    if (registry.hook_inline_verified(kOwner, S::kCloudClears,
                                      reinterpret_cast<void*>(&hooked_cloud_clears),
                                      kSafetyPriority, &res)) {
        st.next_cloud_clears.store(res.next_fn_slot, std::memory_order_release);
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
                                          kSafetyPriority, &res)) {
            st.next_result_builders[i].store(res.next_fn_slot, std::memory_order_release);
            chained_handles_.push_back(res.handle);
            ++result_builders_hooked_;
        }
    }

    // 6. Phase 2A/2B (Route A2): ScoreManager read/write hooks for zero-pollution st3 custom scores
    if (registry.hook_inline_verified(kOwner, S::kScoreManagerGetScore,
                                      reinterpret_cast<void*>(&hooked_score_manager_get_score),
                                      kSafetyPriority, &res)) {
        st.next_sm_get_score.store(res.next_fn_slot, std::memory_order_release);
        chained_handles_.push_back(res.handle);
        score_manager_get_score_hooked_ = true;
    }
    if (registry.hook_inline_verified(kOwner, S::kScoreManagerGetClearType,
                                      reinterpret_cast<void*>(&hooked_score_manager_get_clear_type),
                                      kSafetyPriority, &res)) {
        st.next_sm_get_clear.store(res.next_fn_slot, std::memory_order_release);
        chained_handles_.push_back(res.handle);
        score_manager_get_clear_hooked_ = true;
    }
    if (registry.hook_inline_verified(kOwner, S::kScoreManagerSaveScore,
                                      reinterpret_cast<void*>(&hooked_score_manager_save_score),
                                      kSafetyPriority, &res)) {
        st.next_sm_save_score.store(res.next_fn_slot, std::memory_order_release);
        chained_handles_.push_back(res.handle);
        score_manager_save_score_hooked_ = true;
    }
    if (registry.hook_inline_verified(kOwner, S::kScoreManagerSaveClearType,
                                      reinterpret_cast<void*>(&hooked_score_manager_save_clear_type),
                                      kSafetyPriority, &res)) {
        st.next_sm_save_clear.store(res.next_fn_slot, std::memory_order_release);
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
}

bool OnlineSyncIsolator::is_official_server_url(std::string_view url) noexcept {
    const size_t scheme = url.find("://");
    if (scheme == std::string_view::npos) return false;
    const auto rest = url.substr(scheme + 3);
    auto authority = rest.substr(0, rest.find_first_of("/?#"));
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

bool is_automated_play_reason(std::string_view reason) noexcept {
    return reason == "input_pipeline_autoplay" ||
           reason == "input_pipeline_controller" ||
           reason == "replay:playback" ||
           reason == "modes:autoplay" ||
           reason.find("autoplay") != std::string_view::npos ||
           reason.find("replay:playback") != std::string_view::npos ||
           reason.find("replay_playback") != std::string_view::npos;
}

bool has_automated_play_reason(const std::set<std::string>& reasons) noexcept {
    for (const auto& r : reasons) {
        if (is_automated_play_reason(r)) return true;
    }
    return false;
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
    }
    network_mode_.store(effective_mode, std::memory_order_release);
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
    const auto prev = sandbox_mode_.exchange(mode, std::memory_order_acq_rel);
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
    if (removed > 0) (void)write_song_ids(local_score_ids_path_, "local_score_song_ids", local_score_songs_);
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
        !write_song_ids(local_score_ids_path_, "local_score_song_ids", local_score_songs_)) {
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
        if (!write_song_ids(local_score_ids_path_, "local_score_song_ids", local_score_songs_)) {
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
    const auto persisted = read_song_ids(local_score_ids_path_, "local_score_song_ids");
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
        (void)write_song_ids(local_score_ids_path_, "local_score_song_ids", local_score_songs_);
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

void OnlineSyncIsolator::begin_gameplay_session_for_scene(void* scene_ptr) {
    std::lock_guard lock(mutex_);
    if (scene_ptr && session_scene_ == scene_ptr) return;
    session_scene_ = scene_ptr;
    active_song_id_.clear();
    t_result_song_id.clear();
    session_reasons_.clear();
    force_not_saved_ = reflect_isolation_latched_;
    if (reflect_isolation_latched_) {
        session_reasons_.insert("engine_reflect:latched");
    }
}

void OnlineSyncIsolator::begin_gameplay_session(std::string_view song_id, void* scene_ptr) {
    std::lock_guard lock(mutex_);
    const bool continuing_pre_init = (scene_ptr != nullptr && scene_ptr == session_scene_);
    if (!continuing_pre_init) {
        session_scene_ = scene_ptr;
        session_reasons_.clear();
        force_not_saved_ = reflect_isolation_latched_;
        if (reflect_isolation_latched_) {
            session_reasons_.insert("engine_reflect:latched");
        }
    }
    if (!song_id.empty() || !continuing_pre_init) {
        active_song_id_ = std::string(song_id);
        t_result_song_id = active_song_id_;
    }
    pre_run_score_snapshot_.clear();
    pre_run_snapshot_song_id_.clear();
    pre_run_snapshot_active_ = false;
    if (!active_song_id_.empty() && protected_songs_.count(active_song_id_) > 0) {
        if (custom_song_policy_ == CustomSongScorePolicy::NotSaved &&
            !local_score_songs_.contains(active_song_id_)) {
            session_reasons_.insert("protected_custom_song");
            force_not_saved_ = true;
        } else if (custom_song_policy_ == CustomSongScorePolicy::IsolatedNative) {
            if (!native_isolated_scores_hooked_.load(std::memory_order_acquire)) {
                // Fail-safe: never leak writes into st3 when ScoreManager hooks are absent.
                session_reasons_.insert("protected_custom_song");
                force_not_saved_ = true;
            } else {
                pre_run_snapshot_song_id_ = active_song_id_;
                pre_run_snapshot_active_ = true;
                for (int32_t d = 0; d <= 4; ++d) {
                    auto it = isolated_scores_.find(make_isolated_score_key(active_song_id_, d));
                    if (it != isolated_scores_.end()) {
                        pre_run_score_snapshot_[d] = it->second;
                    }
                }
            }
        }
    }
}

void OnlineSyncIsolator::end_gameplay_session(const void* expected_scene) {
    std::lock_guard lock(mutex_);
    if (expected_scene && session_scene_ != expected_scene) return;
    session_scene_ = nullptr; // The result latch survives, the native identity does not.
    // Intentionally keep session_reasons_ and force_not_saved_ latched through
    // all Result scenes until the next begin_gameplay_session() starts!
}

std::string OnlineSyncIsolator::active_song_id() const {
    std::lock_guard lock(mutex_);
    return active_song_id_;
}

void OnlineSyncIsolator::mark_session_modified(std::string_view reason) {
    {
        std::lock_guard lock(mutex_);
        session_reasons_.emplace(reason.empty() ? "mod_gameplay_mutation" : reason);
        force_not_saved_ = true;
    }
    if (logger_) {
        logger_->log(ARK_LOG_INFO, "OnlineIsolator",
                     "Session isolated (NOT SAVED / offline): " + std::string(reason));
    }
}

void OnlineSyncIsolator::latch_chart_not_saved(std::string_view reason) {
    mark_session_modified(reason.empty() ? "chart_build_not_saved" : reason);
}

void OnlineSyncIsolator::set_force_not_saved(bool force) {
    std::lock_guard lock(mutex_);
    if (force) {
        force_not_saved_ = true;
        session_reasons_.insert("explicit_not_saved");
    } else if (!reflect_isolation_latched_ && session_reasons_.empty() &&
               (active_song_id_.empty() || protected_songs_.count(active_song_id_) == 0 ||
                custom_song_policy_ == CustomSongScorePolicy::LocalOnly ||
                (custom_song_policy_ == CustomSongScorePolicy::NotSaved &&
                 local_score_songs_.contains(active_song_id_)) ||
                (custom_song_policy_ == CustomSongScorePolicy::IsolatedNative &&
                 native_isolated_scores_hooked_.load(std::memory_order_acquire)))) {
        // Only allow clearing if no gameplay or reflection mutation occurred
        force_not_saved_ = false;
    }
}

bool OnlineSyncIsolator::is_session_modified() const {
    std::lock_guard lock(mutex_);
    return !session_reasons_.empty();
}

bool OnlineSyncIsolator::is_force_not_saved() const {
    std::lock_guard lock(mutex_);
    return force_not_saved_ || !session_reasons_.empty();
}

std::vector<std::string> OnlineSyncIsolator::modification_reasons() const {
    std::lock_guard lock(mutex_);
    return {session_reasons_.begin(), session_reasons_.end()};
}

bool OnlineSyncIsolator::should_force_result_not_saved(std::string_view song_id, const void* expected_scene) const {
    const auto net_mode = network_mode_.load(std::memory_order_acquire);
    std::lock_guard lock(mutex_);
    if (expected_scene && session_scene_ != expected_scene) return false;
    // Controlled engine reflection mutations and automated play ALWAYS force NOT SAVED!
    if (reflect_isolation_latched_ || has_automated_play_reason(session_reasons_)) {
        return true;
    }
    const bool community_active = (net_mode == ARK_NET_MODE_COMMUNITY) && community_policy_.active;
    const bool is_custom_song =
        (!song_id.empty() && protected_songs_.contains(std::string(song_id))) ||
        (!active_song_id_.empty() && protected_songs_.contains(active_song_id_));
    const bool has_gameplay_mutation = [&]() {
        for (const auto& r : session_reasons_) {
            if (r != "protected_custom_song") return true;
        }
        return force_not_saved_ && session_reasons_.empty();
    }();

    if (community_active) {
        if (has_gameplay_mutation) {
            if (!community_policy_.allow_modified_gameplay_scores) return true;
            if (is_custom_song && !community_policy_.allow_custom_song_scores) return true;
            return false;
        }
        if (is_custom_song && community_policy_.allow_custom_song_scores) {
            return false;
        }
    }

    // Tier A: any explicit NOT SAVED latch or gameplay/chart/practice/challenge mutation ALWAYS forces NOT SAVED.
    if (force_not_saved_ || !session_reasons_.empty()) {
        return true;
    }
    // Tier B: for clean runs on protected custom songs, respect custom_song_policy_
    // (NotSaved / LocalOnly / IsolatedNative). Under NotSaved, per-song local_score_songs_
    // opt-in (register_protected_song(id, true)) remains respected for legacy compatibility;
    // under IsolatedNative, local_score_songs_ NEVER overrides zero-pollution isolation.
    if (custom_song_policy_ == CustomSongScorePolicy::NotSaved) {
        const std::string id(song_id);
        if (!id.empty() && protected_songs_.contains(id) && !local_score_songs_.contains(id)) {
            return true;
        }
        if (!active_song_id_.empty() && protected_songs_.contains(active_song_id_) &&
            !local_score_songs_.contains(active_song_id_)) {
            return true;
        }
    } else if (custom_song_policy_ == CustomSongScorePolicy::IsolatedNative) {
        if (is_custom_song && !native_isolated_scores_hooked_.load(std::memory_order_acquire)) {
            return true;
        }
    }
    return false;
}

bool OnlineSyncIsolator::is_gameplay_modified_not_saved(std::string_view /*song_id*/) const {
    std::lock_guard lock(mutex_);
    if (reflect_isolation_latched_) return true;
    for (const auto& r : session_reasons_) {
        if (r != "protected_custom_song") return true;
    }
    return force_not_saved_ && session_reasons_.empty();
}

bool OnlineSyncIsolator::should_isolate_native_scores(std::string_view song_id) const {
    if (song_id.empty()) return false;
    std::lock_guard lock(mutex_);
    if (custom_song_policy_ != CustomSongScorePolicy::IsolatedNative) return false;
    const std::string id(song_id);
    if (official_songs_.contains(id)) return false;
    return protected_songs_.contains(id);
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
    const auto net_mode = network_mode_.load(std::memory_order_acquire);
    if (net_mode == ARK_NET_MODE_OFFLINE) {
        return true;
    }

    std::lock_guard lock(mutex_);
    // Controlled engine reflection mutations and automated play ALWAYS block online score submission!
    if (reflect_isolation_latched_ || has_automated_play_reason(session_reasons_)) {
        return true;
    }
    const bool community_active = (net_mode == ARK_NET_MODE_COMMUNITY) && community_policy_.active;
    const bool is_custom_song =
        (!song_id.empty() && protected_songs_.find(std::string(song_id)) != protected_songs_.end()) ||
        (!active_song_id_.empty() && protected_songs_.count(active_song_id_) > 0);
    const bool has_gameplay_mutation = [&]() {
        for (const auto& r : session_reasons_) {
            if (r != "protected_custom_song") return true;
        }
        return force_not_saved_ && session_reasons_.empty();
    }();

    if (community_active) {
        if (has_gameplay_mutation && !community_policy_.allow_modified_gameplay_scores) {
            return true;
        }
        if (is_custom_song && !community_policy_.allow_custom_song_scores) {
            return true;
        }
        return false;
    }

    // Official mode: strict zero-contamination isolation wall
    if (sandbox_mode_.load(std::memory_order_acquire) == ARK_SANDBOX_OFFLINE) {
        return true;
    }
    if (force_not_saved_ || !session_reasons_.empty()) {
        return true;
    }
    if (is_custom_song) {
        return true;
    }
    return false;
}

bool OnlineSyncIsolator::should_block_http_score_upload(std::string_view target_url,
                                                        std::string_view song_id) const {
    const auto net_mode = network_mode_.load(std::memory_order_acquire);
    const auto sb_mode = sandbox_mode_.load(std::memory_order_acquire);
    std::lock_guard lock(mutex_);
    // Controlled engine reflection mutations and automated play ALWAYS block score upload HTTP traffic!
    if (reflect_isolation_latched_ || has_automated_play_reason(session_reasons_)) {
        return true;
    }

    const bool is_custom_song =
        (!song_id.empty() && protected_songs_.find(std::string(song_id)) != protected_songs_.end()) ||
        (!active_song_id_.empty() && protected_songs_.count(active_song_id_) > 0);
    const bool has_gameplay_mutation = [&]() {
        for (const auto& r : session_reasons_) {
            if (r != "protected_custom_song") return true;
        }
        return force_not_saved_ && session_reasons_.empty();
    }();

    // IRONCLAD OFFICIAL WALL: Any score upload still targeting *.lowiro.com (or empty URL)
    // ALWAYS enforces strict official isolation regardless of Community Mode settings!
    if (target_url.empty() || is_official_server_url(target_url)) {
        if (net_mode == ARK_NET_MODE_OFFLINE || sb_mode == ARK_SANDBOX_OFFLINE) return true;
        if (force_not_saved_ || !session_reasons_.empty()) return true;
        if (is_custom_song) return true;
        return false;
    }

    if (net_mode == ARK_NET_MODE_OFFLINE) {
        return true;
    }

    // Verified community server destination: apply explicit community policy.
    if (net_mode == ARK_NET_MODE_COMMUNITY && community_policy_.active &&
        url_matches_origin_prefix(target_url, community_policy_.api_origin)) {
        if (has_gameplay_mutation && !community_policy_.allow_modified_gameplay_scores) {
            return true;
        }
        if (is_custom_song && !community_policy_.allow_custom_song_scores) {
            return true;
        }
        return false;
    }

    // Any other non-configured host: fail-closed in offline sandbox or modified/custom sessions.
    if (sb_mode == ARK_SANDBOX_OFFLINE) return true;
    if (force_not_saved_ || !session_reasons_.empty()) return true;
    if (is_custom_song) return true;
    return false;
}

bool OnlineSyncIsolator::should_exclude_from_cloud_sync(std::string_view song_id) const {
    if (song_id.empty()) return false;
    const auto net_mode = network_mode_.load(std::memory_order_acquire);
    std::lock_guard lock(mutex_);
    if (reflect_isolation_latched_) {
        return true;
    }
    if (protected_songs_.find(std::string(song_id)) == protected_songs_.end()) {
        return false;
    }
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
        if (require_native_hooks &&
            !(http_send_guard_hooked_ && normal_submit_hooked_ && result_builders_hooked_ != 0)) {
            if (out_error) {
                *out_error = "OnlineSyncIsolator native isolation hooks are not active";
            }
            return false;
        }
        reflect_isolation_latched_ = true;
        force_not_saved_ = true;
        session_reasons_.insert(reason);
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
    if (custom_song_policy_ != CustomSongScorePolicy::IsolatedNative ||
        official_songs_.contains(id) || !protected_songs_.contains(id)) {
        return false;
    }
    const bool gameplay_mod = reflect_isolation_latched_ ||
                              std::any_of(session_reasons_.begin(), session_reasons_.end(),
                                          [](const std::string& r) { return r != "protected_custom_song"; }) ||
                              (force_not_saved_ && session_reasons_.empty());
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
    if (custom_song_policy_ != CustomSongScorePolicy::IsolatedNative ||
        official_songs_.contains(id) || !protected_songs_.contains(id)) {
        return false;
    }
    const bool gameplay_mod = reflect_isolation_latched_ ||
                              std::any_of(session_reasons_.begin(), session_reasons_.end(),
                                          [](const std::string& r) { return r != "protected_custom_song"; }) ||
                              (force_not_saved_ && session_reasons_.empty());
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
