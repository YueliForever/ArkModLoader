#include "host/host_diagnostics_service.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstring>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "ark/core/loader.hpp"
#include "ark/core/resource_budget.hpp"
#include "audio_service/audio_port.hpp"
#include "chart_service/live_catalog_port.hpp"
#include "gameplay_service/gameplay_port.hpp"
#include "hook_service/hook_arbitration_port.hpp"
#include "host/capability_graph.hpp"
#include "host/main_thread_dispatcher.hpp"
#include "host/module_registry.hpp"
#include "host/runtime_host.hpp"
#include "host/runtime_services_port.hpp"
#include "host/service_locator.hpp"
#include "mod_discovery/hot_reload_manager.hpp"
#include "safety_service/crash_guard.hpp"
#include "song_select_service/song_select_service.hpp"
#include "ui_service/scene_lifecycle_port.hpp"
#include "ui_service/touch_router_service.hpp"

namespace ark::runtime {
namespace {

using core::json::JsonArray;
using core::json::JsonObject;
using core::json::JsonVal;

constexpr size_t kMaxMods = 128u;
constexpr size_t kMaxCapabilities = 128u;
constexpr size_t kMaxRequests = 32u;
constexpr size_t kMaxPublishReceipts = 8u;
constexpr size_t kMaxHookClaims = 32u;
constexpr size_t kMaxRestartReasons = 32u;
constexpr size_t kMaxConstrainedInstances = 32u;

const char* sandbox_mode_name(ArkSandboxMode mode) noexcept {
    return mode == ARK_SANDBOX_OFFLINE ? "offline" : "standard";
}

const char* instance_stage_name(InstanceStage stage) noexcept {
    switch (stage) {
        case InstanceStage::Preparing: return "preparing";
        case InstanceStage::Activating: return "activating";
        case InstanceStage::Ready: return "ready";
        case InstanceStage::Stopping: return "stopping";
        case InstanceStage::Releasing: return "releasing";
        case InstanceStage::Stopped: return "stopped";
    }
    return "stopped";
}

const char* request_phase_name(RequestPhase phase) noexcept {
    switch (phase) {
        case RequestPhase::Preparing: return "preparing";
        case RequestPhase::Committed: return "committed";
        case RequestPhase::AwaitingConfirmation: return "awaiting_confirmation";
        case RequestPhase::Succeeded: return "succeeded";
        case RequestPhase::Failed: return "failed";
        case RequestPhase::Cancelled: return "cancelled";
        case RequestPhase::TimedOut: return "timed_out";
        case RequestPhase::Unconfirmed: return "unconfirmed";
    }
    return "preparing";
}

const char* scene_phase_name(ScenePhase phase) noexcept {
    switch (phase) {
        case ScenePhase::Absent: return "absent";
        case ScenePhase::Entered: return "entered";
        case ScenePhase::Posted: return "posted";
        case ScenePhase::Visible: return "visible";
        case ScenePhase::Ready: return "ready";
        case ScenePhase::Exited: return "exited";
    }
    return "absent";
}

const char* transition_state_name(TransitionState st) noexcept {
    switch (st) {
        case TransitionState::None: return "none";
        case TransitionState::Pending: return "pending";
        case TransitionState::Completed: return "completed";
        case TransitionState::Cancelled: return "cancelled";
        case TransitionState::Superseded: return "superseded";
    }
    return "none";
}

const char* focus_block_name(FocusBlock b) noexcept {
    switch (b) {
        case FocusBlock::None: return "none";
        case FocusBlock::Unknown: return "unknown";
        case FocusBlock::Background: return "background";
        case FocusBlock::Picker: return "picker";
        case FocusBlock::WebView: return "webview";
        case FocusBlock::Modal: return "modal";
        case FocusBlock::Layer: return "layer";
        case FocusBlock::NotReady: return "not_ready";
    }
    return "unknown";
}

const char* run_phase_name(RunPhase phase) noexcept {
    switch (phase) {
        case RunPhase::None: return "none";
        case RunPhase::Preparing: return "preparing";
        case RunPhase::Entered: return "entered";
        case RunPhase::Playing: return "playing";
        case RunPhase::Settled: return "settled";
        case RunPhase::Exited: return "exited";
    }
    return "none";
}

const char* audio_scope_name(AudioScope scope) noexcept {
    switch (scope) {
        case AudioScope::Unknown: return "unknown";
        case AudioScope::MenuBgm: return "menu_bgm";
        case AudioScope::GameplaySong: return "gameplay_song";
        case AudioScope::Preview: return "preview";
        case AudioScope::UiSfx: return "ui_sfx";
    }
    return "unknown";
}

const char* publish_stage_name(CatalogPublishStage stage) noexcept {
    switch (stage) {
        case CatalogPublishStage::None: return "none";
        case CatalogPublishStage::Parsed: return "parsed";
        case CatalogPublishStage::PreflightFailed: return "preflight_failed";
        case CatalogPublishStage::Staged: return "staged";
        case CatalogPublishStage::Committed: return "committed";
        case CatalogPublishStage::NativePending: return "native_pending";
        case CatalogPublishStage::NativeApplied: return "native_applied";
        case CatalogPublishStage::NativeFailed: return "native_failed";
        case CatalogPublishStage::RolledBack: return "rolled_back";
    }
    return "none";
}

const char* native_apply_name(CatalogNativeApplyState st) noexcept {
    switch (st) {
        case CatalogNativeApplyState::NotApplicable: return "not_applicable";
        case CatalogNativeApplyState::Pending: return "pending";
        case CatalogNativeApplyState::Applied: return "applied";
        case CatalogNativeApplyState::Failed: return "failed";
    }
    return "not_applicable";
}

const char* posture_name(core::ExecutionPosture p) noexcept {
    switch (p) {
        case core::ExecutionPosture::Active: return "active";
        case core::ExecutionPosture::Throttled: return "throttled";
        case core::ExecutionPosture::Paused: return "paused";
    }
    return "active";
}

// Only bounded identifiers, enums and pre-classified errors belong in this
// view. In particular, never copy free-form script, network or loader errors.
std::string label(std::string_view value, size_t limit) {
    if (value.size() > limit || !std::ranges::all_of(value, [](unsigned char c) {
            return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                   (c >= '0' && c <= '9') || c == '_' || c == '.' || c == '-' || c == '+' || c == '#';
        })) return "redacted";
    return std::string(value);
}

std::string failure_code(std::string_view error, std::string_view fallback) {
    if (error.empty()) return {};
    for (std::string_view code : {"cancelled", "retired", "timeout", "timed_out", "unconfirmed",
         "unavailable", "stale_scene", "not_ready", "busy", "denied", "unsupported",
         "not_offline", "superseded", "shutdown", "owner_retired", "queue_full"}) {
        if (error == code) return std::string(code);
    }
    return std::string(fallback);
}

JsonObject encode_buckets(const std::array<core::BudgetCounterSnapshot, core::kBudgetBucketCount>& buckets) {
    using core::BudgetBucket;
    static constexpr std::array<std::pair<BudgetBucket, const char*>, core::kBudgetBucketCount> kNames = {{
        {BudgetBucket::LuaVmBytes, "lua_vm_bytes"},
        {BudgetBucket::WasmVmBytes, "wasm_vm_bytes"},
        {BudgetBucket::UiNodes, "ui_nodes"},
        {BudgetBucket::UiOverlays, "ui_overlays"},
        {BudgetBucket::MountsAndSubscriptions, "mounts_and_subscriptions"},
        {BudgetBucket::TextureBytes, "texture_bytes"},
        {BudgetBucket::AudioWaveformBytes, "audio_waveform_bytes"},
        {BudgetBucket::AudioWaveformItems, "audio_waveform_items"},
        {BudgetBucket::AudioPreloadSfx, "audio_preload_sfx"},
        {BudgetBucket::MainQueueTasks, "main_queue_tasks"},
        {BudgetBucket::AsyncRequests, "async_requests"},
        {BudgetBucket::WebViewSessions, "webview_sessions"},
        {BudgetBucket::WebViewVirtualBytes, "webview_virtual_bytes"},
        {BudgetBucket::StorageBytes, "storage_bytes"},
        {BudgetBucket::StorageFiles, "storage_files"},
        {BudgetBucket::CallbackRefs, "callback_refs"},
        {BudgetBucket::PlatformWorkerTasks, "platform_worker_tasks"},
        {BudgetBucket::StoreWatches, "store_watches"},
    }};
    JsonObject out;
    for (const auto& [b, name] : kNames) {
        const auto& c = buckets[static_cast<size_t>(b)];
        out.emplace_back(name, JsonVal{JsonObject{
            {"current", JsonVal{static_cast<double>(c.current)}},
            {"peak", JsonVal{static_cast<double>(c.peak)}},
            {"limit", JsonVal{static_cast<double>(c.limit)}},
            {"rejections", JsonVal{static_cast<double>(c.rejections)}},
        }});
    }
    return out;
}

JsonVal* find_mut(JsonObject& obj, std::string_view key) noexcept {
    for (auto& [k, v] : obj) {
        if (k == key) return &v;
    }
    return nullptr;
}

bool trim_array_field(JsonVal& root, std::string_view parent_key, std::string_view arr_key, size_t target_max) {
    if (!root.is_obj()) return false;
    auto& root_obj = std::get<JsonObject>(root.v);
    JsonVal* container = parent_key.empty() ? &root : find_mut(root_obj, parent_key);
    if (!container || !container->is_obj()) return false;
    auto* arr_val = find_mut(std::get<JsonObject>(container->v), arr_key);
    if (!arr_val || !arr_val->is_arr()) return false;
    auto& arr = std::get<JsonArray>(arr_val->v);
    if (arr.size() <= target_max) return false;
    arr.resize(target_max);
    return true;
}

void set_truncated_flag(JsonVal& root) {
    if (!root.is_obj()) return;
    auto& root_obj = std::get<JsonObject>(root.v);
    if (auto* t = find_mut(root_obj, "truncated")) {
        *t = JsonVal{true};
    } else {
        root_obj.emplace_back("truncated", JsonVal{true});
    }
}

void copy_cstr_out(char* dst, size_t cap, std::string_view src) noexcept {
    if (!dst || cap == 0) return;
    const size_t n = std::min(src.size(), cap - 1);
    if (n > 0) std::memcpy(dst, src.data(), n);
    dst[n] = '\0';
}

} // namespace

HostDiagnosticsService::HostDiagnosticsService(ServiceLocator& services,
                                               IRuntimeServicesRegistryPort* facade,
                                               const RuntimeHostSummary& summary,
                                               const core::ArkLoader* loader,
                                               const ModuleRegistry& modules,
                                               const MainThreadDispatcher* main_thread,
                                               const CrashGuard* crash_guard,
                                               std::weak_ptr<HotReloadManager> manager)
    : services_(services),
      facade_(facade),
      summary_(summary),
      loader_(loader),
      modules_(modules),
      main_thread_(main_thread),
      crash_guard_(crash_guard),
      manager_(std::move(manager)) {
    services_.provide_port_raw(IHostDiagnosticsPort::kPortName,
                               std::type_index(typeid(IHostDiagnosticsPort*)),
                               static_cast<IHostDiagnosticsPort*>(this),
                               this);
    if (facade_) {
        RuntimeServicesDiagnosticsOps dops{};
        dops.ctx = this;
        dops.get_snapshot_json = [](void* ctx, bool shareable_redacted,
                                    char* out_json, size_t out_cap, size_t* out_len) -> bool {
            if (!ctx) return false;
            auto* self = static_cast<const HostDiagnosticsService*>(ctx);
            const std::string json = self->collect_snapshot_json(shareable_redacted);
            if (out_len) *out_len = json.size();
            if (!out_json || out_cap == 0) return true;
            if (out_cap <= json.size()) {
                copy_cstr_out(out_json, out_cap, json);
                return false;
            }
            copy_cstr_out(out_json, out_cap, json);
            return true;
        };
        facade_->register_diagnostics_ops(dops);
    }
}

HostDiagnosticsService::~HostDiagnosticsService() {
    if (facade_) facade_->withdraw(this);
    services_.withdraw_owner(this);
}

core::json::JsonVal HostDiagnosticsService::collect_snapshot(bool shareable_redacted) const {
    bool truncated = false;
    std::unordered_map<std::string, std::string> anon_map;
    const auto publisher = modules_.capability_snapshot();
    const auto revision = publisher ? publisher->load() : nullptr;
    const CapabilityGraph empty_graph;
    const auto& graph = revision ? *revision : empty_graph;
    std::unordered_set<std::string> trusted_ids{"ark", "host"};
    for (const auto& node : graph.modules) {
        if (!node.user_mod) trusted_ids.insert(node.module_id);
    }

    auto anon_mod = [&](const std::string& id, bool force_user = false) -> std::string {
        if (id.empty()) return {};
        if (!shareable_redacted) return label(id, 96);
        if (!force_user && trusted_ids.contains(id)) {
            return label(id, 96);
        }
        auto it = anon_map.find(id);
        if (it != anon_map.end()) return it->second;
        std::string alias = "mod#" + std::to_string(anon_map.size() + 1);
        anon_map.emplace(id, alias);
        return alias;
    };

    const auto mgr = manager_.lock();
    const auto mods = mgr ? mgr->list_mods() : std::vector<ModRuntimeState>{};
    const auto inst_diags = mgr ? mgr->list_instance_diagnostics() : std::vector<InstanceLifecycleDiagnostics>{};
    std::unordered_map<std::string, const InstanceLifecycleDiagnostics*> inst_by_mod;
    for (const auto& d : inst_diags) {
        inst_by_mod.emplace(d.mod_id, &d);
    }
    for (const auto& m : mods) {
        if (m.protected_mod) trusted_ids.insert(m.id);
    }

    // 1. Restart requirement aggregation & activated instances
    bool requires_restart = false;
    JsonArray restart_reasons;
    auto push_restart_reason = [&](std::string reason) {
        requires_restart = true;
        if (restart_reasons.size() < kMaxRestartReasons) {
            restart_reasons.emplace_back(JsonVal{std::move(reason)});
        } else {
            truncated = true;
        }
    };

    const auto crash = crash_guard_ ? crash_guard_->status() : BootGuardStatus{};
    const size_t quarantined_count = crash_guard_ ? crash_guard_->quarantined_mods().size() : 0u;
    if (crash.safe_mode_exit_scheduled) {
        push_restart_reason("safe_mode_exit_scheduled");
    }
    if (loader_ && loader_->native_restart_required()) {
        push_restart_reason("native_backend_resident");
    }

    JsonArray instances_arr;
    for (size_t i = 0; i < mods.size(); ++i) {
        const auto& m = mods[i];
        const bool is_user = !m.protected_mod;
        const std::string shown_id = anon_mod(m.id, is_user);
        if (m.requires_restart) {
            push_restart_reason(shown_id + ": requires_restart");
        } else if (m.staged) {
            push_restart_reason(shown_id + ": staged_pending_cold_boot");
        } else if (m.cleanup_failures > 0) {
            push_restart_reason(shown_id + ": cleanup_failures=" + std::to_string(m.cleanup_failures));
        }

        if (instances_arr.size() >= kMaxMods) {
            truncated = true;
            continue;
        }

        const auto* idg = inst_by_mod.contains(m.id) ? inst_by_mod.at(m.id) : nullptr;
        const std::string stage = idg ? instance_stage_name(idg->stage)
                                      : (m.loaded ? "ready" : "stopped");
        std::string blocking_reason;
        if (m.quarantined) blocking_reason = "quarantined";
        else if (m.incompatible_api) blocking_reason = "incompatible_loader_api";
        else if (m.awaiting_consent) blocking_reason = "awaiting_permission_consent";
        else if (!m.blocked_stage.empty()) blocking_reason = label(m.blocked_stage, 64);
        else if (!m.enabled) blocking_reason = "disabled";
        else if (!m.last_error.empty()) {
            blocking_reason = (shareable_redacted && is_user) ? "script_or_load_error"
                                                              : failure_code(m.last_error, "script_or_load_error");
        }

        JsonObject row{
            {"mod_id", JsonVal{shown_id}},
            {"instance_id", JsonVal{static_cast<double>(m.instance_id)}},
            {"stage", JsonVal{stage}},
            {"enabled", JsonVal{m.enabled}},
            {"loaded", JsonVal{m.loaded}},
            {"protected", JsonVal{m.protected_mod}},
            {"quarantined", JsonVal{m.quarantined}},
            {"is_native", JsonVal{m.is_native_binary}},
            {"native_active", JsonVal{m.native_active}},
            {"staged", JsonVal{m.staged}},
            {"requires_restart", JsonVal{m.requires_restart}},
            {"cleanup_failures", JsonVal{static_cast<double>(m.cleanup_failures)}},
            {"installed_version", JsonVal{label(m.installed_version, 48)}},
            {"desired_version", JsonVal{label(m.desired_version, 48)}},
            {"running_version", JsonVal{label(m.running_version, 48)}},
            {"resident_version", JsonVal{label(m.resident_version, 48)}},
            {"blocked_stage", JsonVal{label(m.blocked_stage, 64)}},
            {"blocking_reason", JsonVal{blocking_reason}},
            {"posture", JsonVal{std::string(idg ? posture_name(idg->budget.posture) : "active")}},
            {"strikes", JsonVal{static_cast<double>(idg ? idg->budget.strikes : 0u)}},
            {"last_budget_reject", JsonVal{std::string(idg ? core::budget_reject_code_name(idg->budget.last_reject) : "ok")}},
        };
        instances_arr.emplace_back(JsonVal{std::move(row)});
    }

    // Native bundle providers have no user package record. Expose the same
    // activation identity as the capability publisher, without creating a VM.
    for (const auto& node : graph.modules) {
        if (!node.first_party_instance_id || node.user_mod) continue;
        if (instances_arr.size() >= kMaxMods) { truncated = true; break; }
        instances_arr.emplace_back(JsonVal{JsonObject{
            {"mod_id", JsonVal{anon_mod(node.module_id)}},
            {"instance_id", JsonVal{static_cast<double>(node.first_party_instance_id)}},
            {"stage", JsonVal{std::string(module_stage_name(node.stage))}},
            {"enabled", JsonVal{true}}, {"loaded", JsonVal{node.is_active()}},
            {"protected", JsonVal{true}}, {"is_native", JsonVal{true}},
            {"native_active", JsonVal{node.is_active()}}, {"requires_restart", JsonVal{false}},
        }});
    }

    // 2. Host & security summary
    const auto srv_env = mgr ? mgr->server_environment() : ServerEnvironmentInfo{};
    const auto sandbox = mgr ? mgr->effective_sandbox_mode() : ARK_SANDBOX_STANDARD;
    const auto sec = mgr ? mgr->platform_security_status() : PlatformSecurityStatus{};

    JsonObject host_obj{
        {"build_id", JsonVal{label(summary_.build_id, 64)}},
        {"binding_profile_id", JsonVal{label(summary_.binding_profile_id, 96)}},
        {"binding_profile_source", JsonVal{label(summary_.binding_profile_source, 48)}},
        {"healthy", JsonVal{summary_.healthy}},
        {"safe_mode", JsonVal{summary_.safe_mode || crash.safe_mode}},
        {"sandbox_mode", JsonVal{std::string(sandbox_mode_name(sandbox))}},
        {"network_mode", JsonVal{std::string(network_mode_name(srv_env.network_mode))}},
        {"server_is_official", JsonVal{srv_env.is_official}},
        {"native_bridge", JsonVal{summary_.native_bridge}},
        {"inline_hooks_ok", JsonVal{summary_.inline_hooks_ok}},
        {"requires_restart", JsonVal{requires_restart}},
        {"restart_reasons", JsonVal{std::move(restart_reasons)}},
    };

    JsonObject crash_obj{
        {"safe_mode", JsonVal{crash.safe_mode}},
        {"safe_mode_exit_scheduled", JsonVal{crash.safe_mode_exit_scheduled}},
        {"consecutive_crashes", JsonVal{static_cast<double>(crash.consecutive_crashes)}},
        {"last_crash_signal", JsonVal{static_cast<double>(crash.last_crash_signal)}},
        {"targeted_quarantine_applied", JsonVal{crash.targeted_quarantine_applied}},
        {"quarantined_count", JsonVal{static_cast<double>(quarantined_count)}},
        {"last_culprit_mod", JsonVal{anon_mod(crash.last_culprit_mod)}},
        {"last_crash_phase", JsonVal{label(crash.last_crash_phase, 64)}},
        {"safe_mode_reason", JsonVal{failure_code(crash.safe_mode_reason, "safe_mode")}},
    };

    JsonObject sec_obj{
        {"platform", JsonVal{label(sec.platform, 48)}},
        {"native_abi", JsonVal{label(sec.native_abi, 32)}},
        {"private_dcl_available", JsonVal{sec.private_dcl_available}},
        {"allow_unbundled_native_extensions", JsonVal{sec.allow_unbundled_native_extensions}},
        {"staged_dcl_count", JsonVal{static_cast<double>(sec.staged_dcl_count)}},
        {"ios_cs_debugged", JsonVal{sec.ios_cs_debugged}},
        {"ios_execution_mode", JsonVal{label(sec.ios_execution_mode, 48)}},
        {"aot_static_bridge", JsonVal{sec.aot_static_bridge}},
    };

    // 3. A05 Main-thread queue & async requests
    const auto mt_stats = main_thread_ ? main_thread_->stats() : MainThreadTaskStats{};
    const auto req_diag = main_thread_ ? main_thread_->request_diagnostics(kMaxRequests) : AsyncRequestDiagnostics{};
    if (req_diag.truncated) truncated = true;
    JsonArray req_entries;
    for (const auto& r : req_diag.entries) {
        const bool user_mod = !trusted_ids.contains(r.mod_id);
        req_entries.emplace_back(JsonVal{JsonObject{
            {"id", JsonVal{static_cast<double>(r.id)}},
            {"domain", JsonVal{label(r.domain, 48)}},
            {"mod_id", JsonVal{anon_mod(r.mod_id, user_mod)}},
            {"phase", JsonVal{std::string(request_phase_name(r.phase))}},
            {"retryable", JsonVal{r.retryable}},
            {"error", JsonVal{(shareable_redacted && user_mod && !r.error.empty())
                                  ? std::string("redacted")
                                  : failure_code(r.error, "request_failed")}},
        }});
    }
    JsonObject async_obj{
        {"main_thread", JsonVal{JsonObject{
            {"pending", JsonVal{static_cast<double>(mt_stats.pending)}},
            {"posted_total", JsonVal{static_cast<double>(mt_stats.posted_total)}},
            {"executed_total", JsonVal{static_cast<double>(mt_stats.executed_total)}},
            {"cancelled_total", JsonVal{static_cast<double>(mt_stats.cancelled_total)}},
            {"dropped_total", JsonVal{static_cast<double>(mt_stats.dropped_total)}},
            {"exceptions_caught", JsonVal{static_cast<double>(mt_stats.exceptions_caught)}},
        }}},
        {"requests", JsonVal{JsonObject{
            {"active_count", JsonVal{static_cast<double>(req_diag.active_count)}},
            {"terminal_retained_count", JsonVal{static_cast<double>(req_diag.terminal_retained_count)}},
            {"preparing", JsonVal{static_cast<double>(req_diag.preparing)}},
            {"committed", JsonVal{static_cast<double>(req_diag.committed)}},
            {"awaiting_confirmation", JsonVal{static_cast<double>(req_diag.awaiting_confirmation)}},
            {"succeeded", JsonVal{static_cast<double>(req_diag.succeeded)}},
            {"failed", JsonVal{static_cast<double>(req_diag.failed)}},
            {"cancelled", JsonVal{static_cast<double>(req_diag.cancelled)}},
            {"timed_out", JsonVal{static_cast<double>(req_diag.timed_out)}},
            {"unconfirmed", JsonVal{static_cast<double>(req_diag.unconfirmed)}},
            {"truncated", JsonVal{req_diag.truncated}},
            {"recent", JsonVal{std::move(req_entries)}},
        }}},
    };

    // 4. A08 / A13 Scene, transition, active gameplay run & song select
    const auto* scene_port = services_.get<ISceneLifecyclePort>();
    const auto scene_snap = scene_port ? scene_port->scene_snapshot() : SceneSnapshot{};
    JsonObject scene_obj{
        {"name", JsonVal{label(scene_snap.name, 64)}},
        {"top_name", JsonVal{label(scene_snap.top_name, 64)}},
        {"phase", JsonVal{std::string(scene_phase_name(scene_snap.phase))}},
        {"sequence", JsonVal{static_cast<double>(scene_snap.sequence)}},
        {"scene_generation", JsonVal{static_cast<double>(scene_snap.scene_generation)}},
        {"top_generation", JsonVal{static_cast<double>(scene_snap.top_generation)}},
        {"initialized", JsonVal{scene_snap.initialized}},
        {"mounted", JsonVal{scene_snap.mounted}},
        {"visible", JsonVal{scene_snap.visible}},
        {"paused", JsonVal{scene_snap.paused}},
        {"interactive", JsonVal{scene_snap.interactive}},
        {"blocked_reason", JsonVal{std::string(focus_block_name(scene_snap.blocked))}},
        {"transition_state", JsonVal{std::string(transition_state_name(scene_snap.transition.state))}},
        {"transition_id", JsonVal{static_cast<double>(scene_snap.transition.id)}},
    };

    const auto* gameplay_port = services_.get<IGameplayPort>();
    const auto run = gameplay_port ? gameplay_port->run_snapshot() : GameRun{};
    const auto gp_owners = gameplay_port ? gameplay_port->control_owners() : GameplayControlOwners{};
    const auto gp_elig = gameplay_port ? gameplay_port->get_eligibility(true) : GameplayEligibilitySnapshot{};
    JsonObject gameplay_obj{
        {"active", JsonVal{gameplay_port && gameplay_port->is_active()}},
        {"run_id", JsonVal{static_cast<double>(run.run_id)}},
        {"game_generation", JsonVal{static_cast<double>(run.game_generation)}},
        {"scene_generation", JsonVal{static_cast<double>(run.scene_generation)}},
        {"phase", JsonVal{std::string(run_phase_name(run.phase))}},
        {"song_id", JsonVal{label(run.chart.song_id, 96)}},
        {"difficulty", JsonVal{static_cast<double>(run.chart.difficulty)}},
        {"chart_revision", JsonVal{static_cast<double>(run.chart_revision)}},
        {"catalog_revision", JsonVal{static_cast<double>(run.catalog_revision)}},
        {"asset_revision", JsonVal{label(run.asset_revision, 64)}},
        {"provider_mod_id", JsonVal{anon_mod(run.provider_mod_id)}},
        {"asset_epoch", JsonVal{static_cast<double>(run.asset_epoch)}},
        {"snapshot_pinned", JsonVal{run.snapshot_pin_handle != 0}},
        {"settled", JsonVal{run.settled}},
        {"isolation_ready", JsonVal{run.isolation_ready}},
        {"not_saved_latched", JsonVal{run.not_saved_latched}},
        {"offline", JsonVal{run.offline}},
        {"mode_name", JsonVal{label(gp_elig.mode_name, 48)}},
        {"deny_code", JsonVal{label(gp_elig.deny_code, 64)}},
        {"deny_reason", JsonVal{label(gp_elig.deny_code, 64)}},
    };

    const auto* ss_svc = services_.get<SongSelectService>();
    const auto sel = ss_svc ? ss_svc->current_selection() : SongSelectionState{};
    JsonObject song_select_obj{
        {"active", JsonVal{sel.active}},
        {"song_id", JsonVal{label(sel.song_id, 96)}},
        {"pack_id", JsonVal{label(sel.pack_id, 96)}},
        {"difficulty", JsonVal{static_cast<double>(sel.difficulty)}},
        {"scene_generation", JsonVal{static_cast<double>(sel.scene_generation)}},
        {"selection_seq", JsonVal{static_cast<double>(sel.selection_seq)}},
        {"catalog_revision", JsonVal{static_cast<double>(sel.catalog_revision)}},
        {"asset_revision", JsonVal{static_cast<double>(sel.asset_revision)}},
        {"launch_in_progress", JsonVal{ss_svc && ss_svc->launch_in_progress()}},
        {"last_launch_request_id", JsonVal{static_cast<double>(ss_svc ? ss_svc->last_launch_request_id() : 0u)}},
    };

    // 5. A12 Catalog & VFS revisions
    const auto* live_cat = services_.get<ILiveCatalogPort>();
    const auto cat_diag = live_cat ? live_cat->diagnostics_summary(kMaxPublishReceipts) : LiveCatalogDiagnosticsSummary{};
    if (cat_diag.truncated) truncated = true;
    JsonArray receipts_arr;
    for (const auto& rcpt : cat_diag.recent_receipts) {
        const bool user_mod = !trusted_ids.contains(rcpt.owner_mod_id);
        receipts_arr.emplace_back(JsonVal{JsonObject{
            {"receipt_id", JsonVal{static_cast<double>(rcpt.receipt_id)}},
            {"owner_mod_id", JsonVal{anon_mod(rcpt.owner_mod_id, user_mod)}},
            {"ok", JsonVal{rcpt.ok}},
            {"catalog_revision", JsonVal{static_cast<double>(rcpt.catalog_revision)}},
            {"stage", JsonVal{std::string(publish_stage_name(rcpt.stage))}},
            {"native_state", JsonVal{std::string(native_apply_name(rcpt.native_state))}},
            {"committed_count", JsonVal{static_cast<double>(rcpt.committed_count)}},
            {"failed_count", JsonVal{static_cast<double>(rcpt.failed_count)}},
            {"diagnostic_code", JsonVal{label(rcpt.diagnostic_code, 64)}},
            {"error", JsonVal{(shareable_redacted && user_mod && !rcpt.error.empty())
                                  ? std::string("redacted")
                                  : failure_code(rcpt.error, "publish_failed")}},
        }});
    }
    const size_t vfs_mounts = loader_ ? loader_->vfs().mount_count() : 0u;
    JsonObject catalog_obj{
        {"catalog_revision", JsonVal{static_cast<double>(cat_diag.catalog_revision)}},
        {"vfs_mount_count", JsonVal{static_cast<double>(vfs_mounts)}},
        {"active_custom_songs", JsonVal{static_cast<double>(cat_diag.active_custom_songs)}},
        {"active_custom_packs", JsonVal{static_cast<double>(cat_diag.active_custom_packs)}},
        {"pinned_snapshot_count", JsonVal{static_cast<double>(cat_diag.pinned_snapshot_count)}},
        {"deferred_retired_count", JsonVal{static_cast<double>(cat_diag.deferred_retired_count)}},
        {"retired_index_bytes", JsonVal{static_cast<double>(cat_diag.retired_index_bytes)}},
        {"collision_count", JsonVal{static_cast<double>(cat_diag.collision_count)}},
        {"index_swaps", JsonVal{static_cast<double>(cat_diag.index_swaps)}},
        {"recent_publish_receipts", JsonVal{std::move(receipts_arr)}},
    };

    // 6. A03 / A09 Capability 5-dimension view (explains WHY unavailable)
    std::unordered_map<std::string, const ModuleCapabilityStatus*> mod_nodes;
    for (const auto& node : graph.modules) {
        mod_nodes.emplace(node.module_id, &node);
    }

    size_t degraded_caps = 0;
    size_t private_cap_idx = 0;
    JsonArray cap_items;
    for (const auto& cs : graph.capability_statuses) {
        const GameplayAvailability* operation = nullptr;
        if (gameplay_port && cs.owner_module_id == "gameplay") {
            if (cs.capability == "gameplay_preview") operation = &gp_elig.preview;
            if (cs.capability == "gameplay_no_fail") operation = &gp_elig.no_fail;
        } else if (gameplay_port && cs.owner_module_id == "timing" && cs.capability == "gameplay_timeline") {
            operation = &gp_elig.practice;
        }
        // Never combine permission facts with a different graph generation.
        if (gp_elig.capability_version != graph.version) operation = nullptr;
        if (!cs.active || (operation && !operation->allows())) ++degraded_caps;
        if (cap_items.size() >= kMaxCapabilities) {
            truncated = true;
            continue;
        }
        const auto* owner_node = mod_nodes.contains(cs.owner_module_id) ? mod_nodes.at(cs.owner_module_id) : nullptr;
        const bool is_user_owner = owner_node && owner_node->user_mod;
        const std::string cap_name = (shareable_redacted && is_user_owner)
            ? ("capability#" + std::to_string(++private_cap_idx))
            : label(cs.capability, 96);
        const std::string owner_name = anon_mod(cs.owner_module_id, is_user_owner);

        if (cs.missing_bindings.size() > 8 || cs.missing_prerequisites.size() > 8) truncated = true;
        JsonArray missing_b;
        for (size_t k = 0; k < cs.missing_bindings.size() && k < 8u; ++k) {
            missing_b.emplace_back(JsonVal{shareable_redacted && is_user_owner ? std::string("redacted") : label(cs.missing_bindings[k], 64)});
        }
        JsonArray missing_p;
        for (size_t k = 0; k < cs.missing_prerequisites.size() && k < 8u; ++k) {
            missing_p.emplace_back(JsonVal{shareable_redacted && is_user_owner ? std::string("redacted") : label(cs.missing_prerequisites[k], 64)});
        }
        std::string reason;
        if (!cs.supported) reason = "unsupported";
        else if (!cs.active && !missing_b.empty()) reason = "missing_bindings";
        else if (!cs.active && !missing_p.empty()) reason = "missing_prerequisites";
        else if (!cs.active) reason = owner_node && !owner_node->is_active()
            ? std::string(module_activation_state_name(owner_node->state)) : "not_ready";
        if (operation && !operation->allows() && !operation->reason.empty() && cs.active)
            reason = label(operation->reason, 64);

        JsonObject row{
            {"capability", JsonVal{cap_name}},
            {"owner_module", JsonVal{owner_name}},
            {"active", JsonVal{cs.active}},
            {"supported", JsonVal{operation ? operation->supported : cs.supported}},
            {"ready", JsonVal{operation ? operation->ready : cs.active}},
            {"reason", JsonVal{reason}},
            {"binding_coverage", JsonVal{cs.coverage_ratio()}},
            {"missing_bindings", JsonVal{std::move(missing_b)}},
            {"missing_prerequisites", JsonVal{std::move(missing_p)}},
        };
        if (operation) {
            row.emplace_back("permitted", JsonVal{operation->permitted});
            row.emplace_back("eligible", JsonVal{operation->eligible});
            row.emplace_back("busy", JsonVal{operation->busy});
        }
        cap_items.emplace_back(JsonVal{std::move(row)});
    }
    JsonObject caps_obj{
        {"version", JsonVal{static_cast<double>(graph.version)}},
        {"scene_generation", JsonVal{static_cast<double>(graph.scene_generation)}},
        {"scene_active", JsonVal{graph.scene_active}},
        {"binding_enforcement_active", JsonVal{graph.binding_enforcement_active}},
        {"binding_coverage_ratio", JsonVal{graph.binding_coverage_ratio}},
        {"total_count", JsonVal{static_cast<double>(graph.capability_statuses.size())}},
        {"degraded_count", JsonVal{static_cast<double>(degraded_caps)}},
        {"items", JsonVal{std::move(cap_items)}},
    };

    // 7. Exclusive resource owners (explains WHO holds)
    const auto* audio_port = services_.get<IAudioPort>();
    const auto audio_st = audio_port ? audio_port->audio_status() : AudioStatusSnapshot{};
    const auto* touch_svc = services_.get<TouchRouterService>();
    const auto* hook_arb = services_.get<IHookArbitrationPort>();
    JsonArray hook_claims;
    if (hook_arb) {
        const auto pts = hook_arb->list_points();
        for (const auto& pt : pts) {
            if (!pt.active_claim) continue;
            if (hook_claims.size() >= kMaxHookClaims) {
                truncated = true;
                break;
            }
            const bool user_mod = !trusted_ids.contains(pt.active_claim->owner_mod_id);
            hook_claims.emplace_back(JsonVal{JsonObject{
                {"point_id", JsonVal{label(pt.descriptor.id, 96)}},
                {"owner_mod_id", JsonVal{anon_mod(pt.active_claim->owner_mod_id, user_mod)}},
                {"priority", JsonVal{static_cast<double>(pt.active_claim->priority)}},
                {"reason", JsonVal{(shareable_redacted && user_mod)
                                       ? std::string{}
                                       : failure_code(pt.active_claim->reason, "claimed")}},
            }});
        }
    }
    JsonObject owners_obj{
        {"timeline_preview", JsonVal{anon_mod(gp_owners.preview)}},
        {"gameplay_no_fail", JsonVal{anon_mod(gp_owners.no_fail)}},
        {"gameplay_pause", JsonVal{anon_mod(gp_owners.pause)}},
        {"gameplay_finish", JsonVal{anon_mod(gp_owners.finish)}},
        {"gameplay_gates", JsonVal{anon_mod(gp_owners.gates)}},
        {"gameplay_blank", JsonVal{anon_mod(gp_owners.blank)}},
        {"gameplay_gauge", JsonVal{anon_mod(gp_owners.gauge)}},
        {"audio_bgm_control", JsonVal{anon_mod(audio_port ? audio_port->bgm_control_owner() : std::string{})}},
        {"audio_song_control", JsonVal{anon_mod(audio_port ? audio_port->song_control_owner() : std::string{})}},
        {"audio_scope", JsonVal{std::string(audio_scope_name(audio_st.scope))}},
        {"audio_interrupted", JsonVal{audio_st.interrupted}},
        {"modal_input_id", JsonVal{touch_svc ? label(touch_svc->top_modal_id(), 96) : std::string{}}},
        {"modal_input_owner", JsonVal{anon_mod(touch_svc ? touch_svc->top_modal_owner() : std::string{})}},
        {"game_input_blocked", JsonVal{touch_svc && touch_svc->is_game_input_blocked()}},
        {"external_focus", JsonVal{!touch_svc || touch_svc->external_focus()}},
        {"hook_replacements", JsonVal{std::move(hook_claims)}},
    };

    // 8. A14 4-tier resource budgets & native heap boundary
    const auto glob_budget = core::GlobalResourceBudget::instance().snapshot();
    JsonArray constrained;
    for (const auto& d : inst_diags) {
        uint64_t total_rejects = 0;
        for (const auto& b : d.budget.buckets) total_rejects += b.rejections;
        if (d.budget.posture == core::ExecutionPosture::Active &&
            d.budget.strikes == 0 && total_rejects == 0) {
            continue;
        }
        if (constrained.size() >= kMaxConstrainedInstances) {
            truncated = true;
            break;
        }
        const bool is_user = !trusted_ids.contains(d.mod_id);
        constrained.emplace_back(JsonVal{JsonObject{
            {"mod_id", JsonVal{anon_mod(d.mod_id, is_user)}},
            {"instance_id", JsonVal{static_cast<double>(d.budget.instance_id)}},
            {"posture", JsonVal{std::string(posture_name(d.budget.posture))}},
            {"strikes", JsonVal{static_cast<double>(d.budget.strikes)}},
            {"throttle_divisor", JsonVal{static_cast<double>(d.budget.throttle_divisor)}},
            {"last_reject", JsonVal{std::string(core::budget_reject_code_name(d.budget.last_reject))}},
            {"total_rejections", JsonVal{static_cast<double>(total_rejects)}},
        }});
    }
    JsonObject budget_obj{
        {"total_throttled_events", JsonVal{static_cast<double>(glob_budget.total_throttled_events)}},
        {"total_paused_events", JsonVal{static_cast<double>(glob_budget.total_paused_events)}},
        {"native_heap_unbounded_caveat", JsonVal{glob_budget.native_heap_unbounded_caveat}},
        {"native_heap_boundary", JsonVal{std::string(
            "Tiered budgets govern Script VM allocators, host-proxied mod resources, texture/audio caches, "
            "and queues/files/callbacks. Arbitrary in-process native heap allocations (malloc/new/mmap) "
            "by native C/C++ plugins are outside host budget enforcement.")}},
        {"buckets", JsonVal{encode_buckets(glob_budget.buckets)}},
        {"constrained_instances", JsonVal{std::move(constrained)}},
    };

    JsonVal root{JsonObject{
        {"schema_version", JsonVal{1.0}},
        {"shareable_redacted", JsonVal{shareable_redacted}},
        {"truncated", JsonVal{truncated}},
        {"max_json_bytes", JsonVal{static_cast<double>(kMaxJsonBytes)}},
        {"host", JsonVal{std::move(host_obj)}},
        {"crash_guard", JsonVal{std::move(crash_obj)}},
        {"platform_security", JsonVal{std::move(sec_obj)}},
        {"instances", JsonVal{std::move(instances_arr)}},
        {"async", JsonVal{std::move(async_obj)}},
        {"session", JsonVal{JsonObject{
            {"scene", JsonVal{std::move(scene_obj)}},
            {"gameplay", JsonVal{std::move(gameplay_obj)}},
            {"song_select", JsonVal{std::move(song_select_obj)}},
        }}},
        {"catalog", JsonVal{std::move(catalog_obj)}},
        {"capabilities", JsonVal{std::move(caps_obj)}},
        {"owners", JsonVal{std::move(owners_obj)}},
        {"resource_budget", JsonVal{std::move(budget_obj)}},
    }};

    // Enforce hard byte ceiling by progressively trimming bounded lists while keeping valid JSON.
    std::string serialized = core::json::serialize(root);
    if (serialized.size() > kMaxJsonBytes) {
        set_truncated_flag(root);
        struct TrimStep {
            std::string_view parent;
            std::string_view key;
            size_t cap;
        };
        static constexpr std::array<TrimStep, 13> kTrimPlan = {{
            {"capabilities", "items", 32u},
            {"", "instances", 32u},
            {"async", "requests", 0u},
            {"owners", "hook_replacements", 8u},
            {"catalog", "recent_publish_receipts", 4u},
            {"capabilities", "items", 8u},
            {"", "instances", 8u},
            {"capabilities", "items", 0u},
            {"", "instances", 0u},
            {"catalog", "recent_publish_receipts", 0u},
            {"resource_budget", "constrained_instances", 0u},
            {"host", "restart_reasons", 0u},
            {"owners", "hook_replacements", 0u},
        }};
        for (const auto& step : kTrimPlan) {
            if (serialized.size() <= kMaxJsonBytes) break;
            if (step.parent == "async" && step.key == "requests") {
                if (auto* async_v = find_mut(std::get<JsonObject>(root.v), "async");
                    async_v && async_v->is_obj()) {
                    if (auto* req_v = find_mut(std::get<JsonObject>(async_v->v), "requests");
                        req_v && req_v->is_obj()) {
                        if (auto* rec_v = find_mut(std::get<JsonObject>(req_v->v), "recent");
                            rec_v && rec_v->is_arr() && rec_v->as_arr()->size() > 8u) {
                            std::get<JsonArray>(rec_v->v).resize(8u);
                        }
                    }
                }
            } else {
                (void)trim_array_field(root, step.parent, step.key, step.cap);
            }
            serialized = core::json::serialize(root);
        }
    }
    if (serialized.size() > kMaxJsonBytes) {
        return JsonVal{JsonObject{{"schema_version", JsonVal{1.0}},
            {"shareable_redacted", JsonVal{shareable_redacted}}, {"truncated", JsonVal{true}},
            {"max_json_bytes", JsonVal{static_cast<double>(kMaxJsonBytes)}}}};
    }
    return root;
}

std::string HostDiagnosticsService::collect_snapshot_json(bool shareable_redacted) const {
    return core::json::serialize(collect_snapshot(shareable_redacted));
}

} // namespace ark::runtime
