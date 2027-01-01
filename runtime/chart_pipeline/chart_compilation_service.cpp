#include "chart_pipeline/chart_compilation_service.hpp"
#include "chart_pipeline/chart_compilation_internal.hpp"
#include "host/generated/ark_chart_pipeline_api.generated.hpp"
#include "chart_pipeline/chart_sky_geometry.hpp"

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstdlib>
#include <cstring>

#include "ark/core/signature_resolver.hpp"
#include "game/targets.hpp"

namespace ark::runtime {

namespace {

ChartCompilationService* chart_writer() {
    const auto& caller = core::current_owner();
    return caller && caller->permits(ARK_CAP_CUSTOM_CHART)
        ? chart_pipeline_detail::active_chart_pipeline_instance() : nullptr;
}

int parse_hex_nibble(char c) noexcept {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

bool parse_i32_prefix(std::string_view sv, int32_t& out) noexcept {
    if (sv.empty() || sv.size() > 32) return false;
    char buf[40]{};
    std::memcpy(buf, sv.data(), sv.size());
    char* end = nullptr;
    errno = 0;
    const long long val = std::strtoll(buf, &end, 10);
    if (end == buf || errno == ERANGE || val < INT32_MIN || val > INT32_MAX) return false;
    out = static_cast<int32_t>(val);
    return true;
}

} // namespace

ArkTimingGroupProps ChartCompilationService::parse_standard_timinggroup_attrs(
    std::string_view raw_attrs) noexcept {
    ArkTimingGroupProps p{};
    bool have_x = false;
    bool have_y = false;
    bool have_col = false;
    for (size_t pos = 0; pos <= raw_attrs.size();) {
        size_t end = raw_attrs.find_first_of("_,", pos);
        if (end == std::string_view::npos) end = raw_attrs.size();
        const std::string_view tok = raw_attrs.substr(pos, end - pos);
        if (!have_x && tok.size() > 6 && tok.substr(0, 6) == "anglex") {
            have_x = true;
            (void)parse_i32_prefix(tok.substr(6), p.anglex_tenths);
        } else if (!have_y && tok.size() > 6 && tok.substr(0, 6) == "angley") {
            have_y = true;
            (void)parse_i32_prefix(tok.substr(6), p.angley_tenths);
        } else if (!have_col && tok.size() == 14 && tok.substr(0, 8) == "tracecol") {
            have_col = true;
            const int r0 = parse_hex_nibble(tok[8]),  r1 = parse_hex_nibble(tok[9]);
            const int g0 = parse_hex_nibble(tok[10]), g1 = parse_hex_nibble(tok[11]);
            const int b0 = parse_hex_nibble(tok[12]), b1 = parse_hex_nibble(tok[13]);
            if (r0 >= 0 && r1 >= 0 && g0 >= 0 && g1 >= 0 && b0 >= 0 && b1 >= 0) {
                p.has_trace_color = 1;
                p.trace_r = static_cast<uint8_t>((r0 << 4) | r1);
                p.trace_g = static_cast<uint8_t>((g0 << 4) | g1);
                p.trace_b = static_cast<uint8_t>((b0 << 4) | b1);
            }
        }
        if (end == raw_attrs.size()) break;
        pos = end + 1;
    }
    return p;
}

ChartCompilationService::ChartCompilationService(ISandboxIsolationPort* isolator, core::ILogger* logger)
    : isolator_(isolator), logger_(logger) {
    init_exported_api_table();
}

ChartCompilationService::~ChartCompilationService() {
    uninstall();
}

void ChartCompilationService::set_ignore_mirror_provider(IgnoreMirrorLookupFn provider) {
    std::lock_guard lock(mutex_);
    ignore_mirror_provider_ = std::move(provider);
}

void ChartCompilationService::collect_ignore_mirror_groups_for_build(
    size_t total_groups,
    bool& out_all_groups_ignore,
    std::vector<uint32_t>& out_ignored_groups) const {
    out_all_groups_ignore = false;
    out_ignored_groups.clear();
    if (total_groups == 0u) return;

    IgnoreMirrorLookupFn provider;
    {
        std::lock_guard lock(mutex_);
        provider = ignore_mirror_provider_;
    }
    if (!provider) return;

    const size_t clamped = std::min<size_t>(total_groups, 4096u);
    for (size_t g = 0; g < clamped; ++g) {
        if (provider(static_cast<uint32_t>(g), clamped)) {
            out_ignored_groups.push_back(static_cast<uint32_t>(g));
        }
    }
    out_all_groups_ignore = (!out_ignored_groups.empty() && out_ignored_groups.size() == clamped);
}

void ChartCompilationService::apply_ignore_mirror_to_logic_chart(
    void* logic_chart,
    const std::vector<uint32_t>& ignored_groups,
    size_t total_groups,
    const bindings::ResolvedBindings& bindings,
    const std::function<void()>& build_fn,
    const std::function<bool(const void*)>& is_arc_fn) {
    if (!logic_chart || !build_fn) {
        if (build_fn) build_fn();
        return;
    }
    const bindings::LogicChartView chart_view(logic_chart, bindings);
    if (!chart_view.is_mirror() || ignored_groups.empty()) {
        build_fn();
        return;
    }

    // When every timing group ignores mirror, toggle LogicChart::is_mirror off for the
    // duration of LogicChart::setupNotes with an RAII guard so native construction preserves
    // unmirrored lanes, arcs, colors, and camera orientations natively.
    const bool all_ignore = (total_groups > 0u && ignored_groups.size() >= total_groups);
    if (all_ignore) {
        struct MirrorScopeGuard {
            bindings::LogicChartView view;
            bool prev = true;
            ~MirrorScopeGuard() { view.set_is_mirror(prev); }
        } guard{chart_view, true};
        chart_view.set_is_mirror(false);
        build_fn();
        return;
    }

    // Mixed mirror chart: run native mirrored build, then un-mirror only the notes belonging
    // to timing groups marked ignoremirror without mid-function code patching.
    build_fn();

    auto is_ignored = [&](int32_t gid) noexcept -> bool {
        if (gid < 0) return false;
        const uint32_t ug = static_cast<uint32_t>(gid);
        return std::find(ignored_groups.begin(), ignored_groups.end(), ug) != ignored_groups.end();
    };

    auto unmirror_pos = [](const bindings::NotePositionView& pv) noexcept {
        if (!pv) return;
        // The first field is the lane mode tag. Both float ground
        // coordinates and sky X use the same normalized scalar slot.
        if (pv.lane_mode() == 1) {
            const int32_t tl = pv.touch_lane();
            if (tl >= 1 && tl <= 6) {
                pv.set_touch_lane(7 - tl);
                pv.set_lane((5.0f - static_cast<float>(tl)) * 0.5f);
            }
        } else if (std::isfinite(pv.lane())) {
            pv.set_lane(1.0f - pv.lane());
        }
    };

    void** begin = chart_view.all_notes_begin();
    void** end = chart_view.all_notes_end();
    if (!begin || !end || end <= begin) return;
    const size_t note_count = static_cast<size_t>(end - begin);
    if (note_count > 131072u) return;

    for (size_t i = 0; i < note_count; ++i) {
        void* note = begin[i];
        if (!note) continue;
        const bindings::LogicNoteView nv(note, bindings);
        if (!is_ignored(nv.timing_group_idx())) continue;
        unmirror_pos(nv.start_pos());
        if (nv.end_pos() && nv.end_pos().raw() != nv.start_pos().raw()) {
            unmirror_pos(nv.end_pos());
        }
        // Arc notes: restore authored color 0 <-> 1 and child ArcTap X positions when RTTI confirms LogicArcNote.
        const bool is_arc = is_arc_fn
                                ? is_arc_fn(note)
                                : (chart_pipeline_detail::rtti_name_of(note).find("LogicArcNote") != std::string::npos);
        if (is_arc) {
            const bindings::LogicArcNoteView av(note, bindings);
            const int32_t col = av.color();
            if (col == 0 || col == 1) {
                av.set_color(1 - col);
            }
            void* const* at_b = av.arctaps_begin();
            void* const* at_e = av.arctaps_end();
            if (at_b && at_e && at_e > at_b && static_cast<size_t>(at_e - at_b) <= 512u) {
                for (void* const* it = at_b; it != at_e; ++it) {
                    if (!*it) continue;
                    const bindings::LogicArcTapNoteView tv(*it, bindings);
                    unmirror_pos(tv.start_pos());
                    auto wp = tv.world_pos();
                    wp.x = -wp.x;
                    tv.set_world_pos(wp);
                }
            }
        }
    }
}

void ChartCompilationService::log(ArkLogLevel level, std::string_view msg) const {
    if (logger_) logger_->log(level, "ChartPipeline", msg);
}

ChartCompilationSignatureStatus ChartCompilationService::verify_host_signatures(
    const core::IBinaryImage& image) const {
    using S = bindings::ChartCompilationSignatures;
    core::SignatureResolver sig(image);
    ChartCompilationSignatureStatus st{};
    st.parse_ast_ok          = sig.verify_entry(S::kParseAst).has_value();
    st.aff_parse_ok          = sig.verify_entry(S::kAffParse).has_value();
    st.ast_destroy_ok        = sig.verify_entry(S::kAstDestroy).has_value();
    st.chart_destroy_ok      = sig.verify_entry(S::kChartDestroy).has_value();
    st.parse_statement_ok    = sig.verify_entry(S::kParseStatement).has_value();
    st.parse_note_ok         = sig.verify_entry(S::kParseNote).has_value();
    st.parse_group_ok        = sig.verify_entry(S::kParseGroup).has_value();
    st.string_split_ok       = sig.verify_entry(S::kStringSplit).has_value();
    st.logic_factory_ok      = sig.verify_entry(S::kLogicFactory).has_value();
    st.render_factory_ok     = sig.verify_entry(S::kRenderFactory).has_value();
    st.render_arctap_ctor_ok = sig.verify_entry(S::kRenderArcTapCtor).has_value();
    st.arc_mesh_init_ok      = sig.verify_entry(S::kArcMeshInit).has_value();
    st.arc_material_ok       = sig.verify_entry(S::kArcMaterial).has_value();
    st.arctap_position_ok    = sig.verify_entry(S::kArcTapPosition).has_value();
    st.helpers_ok = sig.verify_entry(S::kTokenReadInt).has_value() &&
                    sig.verify_entry(S::kTokenReadFloat).has_value() &&
                    sig.verify_entry(S::kTokenReadIdent).has_value() &&
                    sig.verify_entry(S::kTokenExpect).has_value() &&
                    sig.verify_entry(S::kTimingEventCtor).has_value() &&
                    sig.verify_entry(S::kTimingEventInit).has_value() &&
                    sig.verify_entry(S::kTimingVecPush).has_value() &&
                    sig.verify_entry(S::kRefAutorelease).has_value() &&
                    sig.verify_entry(S::kNotePosResolve).has_value();
    return st;
}


void ChartCompilationService::init_exported_api_table() {
    const auto chart_pipeline_is_ready = []() -> bool {
        auto* svc = chart_pipeline_detail::active_chart_pipeline_instance();
        return svc && svc->is_installed();
    };
    const auto chart_pipeline_set_extended_ast_mode = [](const char* mod, bool enabled) -> bool {
        core::OwnerScope executor(core::native_resource_owner(mod ? mod : ""));
        auto* svc = chart_writer();
        return svc && mod && svc->set_extended_ast_mode(mod, enabled);
    };
    const auto chart_pipeline_register_note_parser = [](const char* mod, const char* kw,
                                            ArkNativeNoteParserFn fn, void* ud) -> uint64_t {
        core::OwnerScope executor(core::native_resource_owner(mod ? mod : ""));
        auto* svc = chart_writer();
        return (svc && mod && kw) ? svc->register_native_note_parser(mod, kw, fn, ud) : 0;
    };
    const auto chart_pipeline_register_directive = [](const char* mod, const char* kw,
                                          ArkNativeDirectiveFn fn, void* ud) -> uint64_t {
        core::OwnerScope executor(core::native_resource_owner(mod ? mod : ""));
        auto* svc = chart_writer();
        return (svc && mod && kw) ? svc->register_native_directive(mod, kw, fn, ud) : 0;
    };
    const auto chart_pipeline_register_timinggroup_hook = [](const char* mod,
                                                 ArkTimingGroupAttrFn fn, void* ud) -> uint64_t {
        core::OwnerScope executor(core::native_resource_owner(mod ? mod : ""));
        auto* svc = chart_writer();
        return (svc && mod) ? svc->register_native_timinggroup_hook(mod, fn, ud) : 0;
    };
    const auto chart_pipeline_register_logic_pre_build = [](const char* mod, int32_t prio,
                                                ArkLogicPreBuildFn fn, void* ud) -> uint64_t {
        core::OwnerScope executor(core::native_resource_owner(mod ? mod : ""));
        auto* svc = chart_writer();
        return (svc && mod) ? svc->register_native_logic_pre_build(mod, prio, fn, ud) : 0;
    };
    const auto chart_pipeline_register_logic_post_build = [](const char* mod, int32_t prio,
                                                 ArkLogicPostBuildFn fn, void* ud) -> uint64_t {
        core::OwnerScope executor(core::native_resource_owner(mod ? mod : ""));
        auto* svc = chart_writer();
        return (svc && mod) ? svc->register_native_logic_post_build(mod, prio, fn, ud) : 0;
    };
    const auto chart_pipeline_register_ast_destroy = [](const char* mod,
                                            ArkChartLifetimeFn fn, void* ud) -> uint64_t {
        core::OwnerScope executor(core::native_resource_owner(mod ? mod : ""));
        auto* svc = chart_writer();
        return (svc && mod) ? svc->register_native_ast_destroy(mod, fn, ud) : 0;
    };
    const auto chart_pipeline_register_chart_destroy = [](const char* mod,
                                              ArkChartLifetimeFn fn, void* ud) -> uint64_t {
        core::OwnerScope executor(core::native_resource_owner(mod ? mod : ""));
        auto* svc = chart_writer();
        return (svc && mod) ? svc->register_native_chart_destroy(mod, fn, ud) : 0;
    };
    const auto chart_pipeline_register_render_arctap_hook = [](const char* mod,
                                                   ArkRenderArcTapBuiltFn fn, void* ud) -> uint64_t {
        core::OwnerScope executor(core::native_resource_owner(mod ? mod : ""));
        auto* svc = chart_writer();
        return (svc && mod) ? svc->register_native_render_arctap_hook(mod, fn, ud) : 0;
    };
    const auto chart_pipeline_register_note_opacity_hook = [](const char* mod,
                                                  ArkNoteOpacityFn fn, void* ud) -> uint64_t {
        core::OwnerScope executor(core::native_resource_owner(mod ? mod : ""));
        auto* svc = chart_writer();
        return (svc && mod) ? svc->register_native_note_opacity_hook(mod, fn, ud) : 0;
    };
    const auto chart_pipeline_unregister_callback = [](const char* mod, uint64_t h) -> bool {
        core::OwnerScope executor(core::native_resource_owner(mod ? mod : ""));
        auto* svc = chart_pipeline_detail::active_chart_pipeline_instance();
        return svc && mod && core::current_owner() && core::current_owner()->mod_id == mod &&
               svc->unregister_callback(mod, h);
    };
    const auto chart_pipeline_unregister_mod = [](const char* mod) {
        core::OwnerScope executor(core::native_resource_owner(mod ? mod : ""));
        if (auto* svc = chart_pipeline_detail::active_chart_pipeline_instance();
            svc && mod && core::current_owner() && core::current_owner()->mod_id == mod) {
            svc->unregister_mod(mod);
        }
    };
    const auto chart_pipeline_set_ast_flag = [](void* ast, const char* key, bool v) -> bool {
        auto* svc = chart_writer();
        return svc && key && svc->set_ast_flag(ast, key, v);
    };
    const auto chart_pipeline_get_chart_flag = [](void* chart, const char* key) -> bool {
        auto* svc = chart_pipeline_detail::active_chart_pipeline_instance();
        return svc && key && svc->get_chart_flag(chart, key);
    };
    const auto chart_pipeline_set_note_props = [](void* chart, void* note, const ArkTimingGroupProps* props) -> bool {
        auto* svc = chart_writer();
        return svc && props && svc->set_note_props(chart, note, *props);
    };
    const auto chart_pipeline_set_note_maya_hidden = [](void* chart, void* note, bool hidden) -> bool {
        auto* svc = chart_writer();
        return svc && svc->set_note_maya_hidden(chart, note, hidden);
    };
    const auto chart_pipeline_set_note_arctap_scale_x = [](void* chart, void* note, float scale_x) -> bool {
        auto* svc = chart_writer();
        return svc && svc->set_note_arctap_scale_x(chart, note, scale_x);
    };
    const auto chart_pipeline_inject_timing_events = [](void* chart, const ArkTimingInjectionEvent* ev, size_t n) -> bool {
        auto* svc = chart_writer();
        return svc && svc->inject_timing_events(chart, ev, n);
    };
    const auto chart_pipeline_resolve_note_position = [](void* num, bool mirror, float* x, float* y, float* lane) -> bool {
        auto* svc = chart_pipeline_detail::active_chart_pipeline_instance();
        return svc && svc->resolve_note_position(num, mirror, x, y, lane);
    };
    const auto chart_pipeline_parse_synthetic_aff = [](const char* aff, uint32_t mode) -> void* {
        auto* svc = chart_pipeline_detail::active_chart_pipeline_instance();
        return svc ? svc->parse_synthetic_aff(aff, mode) : nullptr;
    };
    const auto chart_pipeline_destroy_synthetic_ast = [](void* ast) {
        if (auto* svc = chart_pipeline_detail::active_chart_pipeline_instance()) {
            svc->destroy_synthetic_ast(ast);
        }
    };
    const auto chart_pipeline_register_aff_preprocessor = [](const char* mod, int32_t priority,
                                                             ArkAffPreprocessFn fn, void* ud) -> uint64_t {
        core::OwnerScope executor(core::native_resource_owner(mod ? mod : ""));
        auto* svc = chart_writer();
        return (svc && mod) ? svc->register_native_aff_preprocessor(mod, priority, fn, ud) : 0;
    };
    const auto register_source = [](const char* mod, int32_t priority,
                                    ArkAffSourcePreprocessFn fn, void* ud) -> uint64_t {
        core::OwnerScope executor(core::native_resource_owner(mod ? mod : ""));
        auto* svc = chart_writer();
        return (svc && mod && fn) ? svc->register_native_aff_preprocessor(mod, priority, nullptr, ud, fn) : 0;
    };
    const auto chart_pipeline_register_sky_ranges = [](const char* mod,
                                                       ArkSkyRangesFn fn, void* ud) -> uint64_t {
        core::OwnerScope executor(core::native_resource_owner(mod ? mod : ""));
        auto* svc = chart_writer();
        return (svc && mod) ? svc->register_native_sky_ranges(mod, fn, ud) : 0;
    };
    const auto chart_pipeline_get_logic_arctaps = [](void* chart, ArkLogicArcTapInfo* out_items,
                                                     size_t max_count) -> size_t {
        auto* svc = chart_pipeline_detail::active_chart_pipeline_instance();
        return (svc && chart) ? svc->get_logic_arctaps(chart, out_items, max_count) : 0u;
    };
    const auto chart_pipeline_get_build_caps = [](ArkChartBuildCaps* out_caps) -> bool {
        auto* svc = chart_pipeline_detail::active_chart_pipeline_instance();
        return svc && out_caps && svc->get_build_caps(out_caps);
    };
    const auto chart_pipeline_get_logic_notes = [](void* chart, ArkLogicNoteInfo* out_items,
                                                   size_t max_count) -> size_t {
        auto* svc = chart_pipeline_detail::active_chart_pipeline_instance();
        return (svc && chart) ? svc->get_logic_notes(chart, out_items, max_count) : 0u;
    };
    const auto chart_pipeline_get_logic_arctap_details = [](void* chart, ArkLogicArcTapDetail* out_items,
                                                            size_t max_count) -> size_t {
        auto* svc = chart_pipeline_detail::active_chart_pipeline_instance();
        return (svc && chart) ? svc->get_logic_arctap_details(chart, out_items, max_count) : 0u;
    };

    exported_api_ = idl::make_ArkChartPipelineAPI(
        chart_pipeline_is_ready,
        chart_pipeline_set_extended_ast_mode,
        chart_pipeline_register_note_parser,
        chart_pipeline_register_directive,
        chart_pipeline_register_timinggroup_hook,
        chart_pipeline_register_logic_pre_build,
        chart_pipeline_register_logic_post_build,
        chart_pipeline_register_ast_destroy,
        chart_pipeline_register_chart_destroy,
        chart_pipeline_register_render_arctap_hook,
        chart_pipeline_register_note_opacity_hook,
        chart_pipeline_unregister_callback,
        chart_pipeline_unregister_mod,
        chart_pipeline_set_ast_flag,
        chart_pipeline_get_chart_flag,
        chart_pipeline_set_note_props,
        chart_pipeline_set_note_maya_hidden,
        chart_pipeline_set_note_arctap_scale_x,
        chart_pipeline_inject_timing_events,
        chart_pipeline_resolve_note_position,
        chart_pipeline_parse_synthetic_aff,
        chart_pipeline_destroy_synthetic_ast,
        chart_pipeline_register_aff_preprocessor,
        chart_pipeline_register_sky_ranges,
        register_source,
        chart_pipeline_get_logic_arctaps,
        chart_pipeline_get_build_caps,
        chart_pipeline_get_logic_notes,
        chart_pipeline_get_logic_arctap_details);
}


ChartCompilationStatus ChartCompilationService::status() const {
    std::lock_guard lock(mutex_);
    ChartCompilationStatus s{hooks_};
    s.extended_ast_mode_active = !extended_ast_requesters_.empty();
    s.scene_control_gate_available = scene_control_gate_patch_.has_value();
    s.camera_control_gate_available = camera_control_gate_patch_.has_value();
    s.authored_arctap_gate_available = authored_arctap_gate_patch_.has_value();
    s.registered_directives = directives_.size();
    s.registered_note_parsers = note_parsers_.size();
    s.registered_timinggroup_hooks = timinggroup_hooks_.size();
    s.registered_logic_hooks = logic_pre_hooks_.size() + logic_post_hooks_.size();
    s.registered_opacity_hooks = opacity_hooks_.size();
    s.registered_aff_preprocessors = aff_preprocess_hooks_.size();
    return s;
}

bool ChartCompilationService::set_extended_ast_mode(std::string_view mod_id, bool enabled) {
    if (!track_owner(mod_id)) return false;
    if (mod_id.empty()) return false;
    std::lock_guard lock(mutex_);
    if (enabled) extended_ast_requesters_.emplace(core::resource_key(mod_id));
    else extended_ast_requesters_.erase(core::resource_key(mod_id));
    return true;
}

bool ChartCompilationService::is_extended_ast_mode_active() const {
    std::lock_guard lock(mutex_);
    return !extended_ast_requesters_.empty();
}

bool ChartCompilationService::set_authored_arctap_spans(std::string_view mod_id, bool enabled) {
    if (!track_owner(mod_id)) return false;
    if (mod_id.empty() || (enabled && (!authored_arctap_gate_ || !hooks_.logic_stage_hooked || !hooks_.render_stage_hooked))) {
        return false;
    }
    std::lock_guard lock(mutex_);
    if (enabled) authored_arctap_requesters_.emplace(core::resource_key(mod_id));
    else authored_arctap_requesters_.erase(core::resource_key(mod_id));
    return true;
}

uintptr_t ChartCompilationService::authored_arctap_gate() const {
    if (sandbox_mode() != ARK_SANDBOX_OFFLINE) return 0;
    std::lock_guard lock(mutex_);
    return authored_arctap_requesters_.empty() ? 0 : authored_arctap_gate_;
}

std::optional<core::CodeWordChange> ChartCompilationService::authored_arctap_gate_patch() const {
    if (sandbox_mode() != ARK_SANDBOX_OFFLINE) return std::nullopt;
    std::lock_guard lock(mutex_);
    return authored_arctap_requesters_.empty() ? std::nullopt : authored_arctap_gate_patch_;
}

bool ChartCompilationService::set_extended_chart_rules(std::string_view mod_id,
                                                       const ExtendedChartRulesConfig& cfg) {
    if (!track_owner(mod_id)) return false;
    if (mod_id.empty()) return false;
    std::lock_guard lock(mutex_);
    if ((cfg.all_scenecontrol && !scene_control_gate_patch_) ||
        (cfg.all_camera && !camera_control_gate_patch_)) {
        return false;
    }
    if (!cfg.any()) {
        extended_rules_requesters_.erase(core::resource_key(mod_id));
    } else {
        extended_rules_requesters_[core::resource_key(mod_id)] = cfg;
    }
    return true;
}

ExtendedChartRulesConfig ChartCompilationService::active_extended_chart_rules() const {
    ExtendedChartRulesConfig agg{};
    if (sandbox_mode() != ARK_SANDBOX_OFFLINE) return agg;
    std::lock_guard lock(mutex_);
    for (const auto& [_, cfg] : extended_rules_requesters_) {
        agg.all_scenecontrol    = agg.all_scenecontrol || cfg.all_scenecontrol;
        agg.all_camera          = agg.all_camera || cfg.all_camera;
        agg.extended_arc_colors = agg.extended_arc_colors || cfg.extended_arc_colors;
        agg.extended_arc_rules  = agg.extended_arc_rules || cfg.extended_arc_rules;
    }
    return agg;
}

uintptr_t ChartCompilationService::scene_control_gate() const {
    if (sandbox_mode() != ARK_SANDBOX_OFFLINE) return 0;
    return active_extended_chart_rules().all_scenecontrol ? scene_control_gate_ : 0;
}

uintptr_t ChartCompilationService::camera_control_gate() const {
    if (sandbox_mode() != ARK_SANDBOX_OFFLINE) return 0;
    return active_extended_chart_rules().all_camera ? camera_control_gate_ : 0;
}

std::optional<core::CodeWordChange> ChartCompilationService::scene_control_gate_patch() const {
    if (sandbox_mode() != ARK_SANDBOX_OFFLINE) return std::nullopt;
    return active_extended_chart_rules().all_scenecontrol ? scene_control_gate_patch_ : std::nullopt;
}

std::optional<core::CodeWordChange> ChartCompilationService::camera_control_gate_patch() const {
    if (sandbox_mode() != ARK_SANDBOX_OFFLINE) return std::nullopt;
    return active_extended_chart_rules().all_camera ? camera_control_gate_patch_ : std::nullopt;
}

void ChartCompilationService::set_authored_arctap_width(void* chart, void* tap, float width_px) {
    std::lock_guard lock(mutex_);
    chart_owned_notes_[chart].push_back(tap);
    authored_arctap_widths_[tap] = width_px;
    has_authored_arctap_widths_.store(true, std::memory_order_release);
}

std::optional<float> ChartCompilationService::authored_arctap_width(const void* tap) const {
    if (sandbox_mode() != ARK_SANDBOX_OFFLINE) return std::nullopt;
    if (!has_authored_arctap_widths_.load(std::memory_order_acquire)) return std::nullopt;
    std::lock_guard lock(mutex_);
    auto it = authored_arctap_widths_.find(tap);
    if (it == authored_arctap_widths_.end() || authored_arctap_requesters_.empty()) return std::nullopt;
    return it->second;
}

uint64_t ChartCompilationService::register_native_note_parser(std::string_view mod_id,
                                                              std::string_view keyword,
                                                              ArkNativeNoteParserFn fn,
                                                              void* user_data) {
    if (!track_owner(mod_id)) return 0;
    if (mod_id.empty() || keyword.empty() || !fn) return 0;
    std::lock_guard lock(mutex_);
    const uint64_t h = next_handle_++;
    note_parsers_.push_back({h, std::string(mod_id), std::string(keyword), fn, user_data});
    has_note_parsers_.store(true, std::memory_order_release);
    return h;
}

uint64_t ChartCompilationService::register_native_directive(std::string_view mod_id,
                                                            std::string_view keyword,
                                                            ArkNativeDirectiveFn fn,
                                                            void* user_data) {
    if (!track_owner(mod_id)) return 0;
    if (mod_id.empty() || keyword.empty() || !fn) return 0;
    std::lock_guard lock(mutex_);
    const uint64_t h = next_handle_++;
    directives_.push_back({h, std::string(mod_id), std::string(keyword), fn, user_data, {}});
    has_directives_.store(true, std::memory_order_release);
    return h;
}

uint64_t ChartCompilationService::register_native_timinggroup_hook(std::string_view mod_id,
                                                                   ArkTimingGroupAttrFn fn,
                                                                   void* user_data) {
    if (!track_owner(mod_id)) return 0;
    if (mod_id.empty() || !fn) return 0;
    std::lock_guard lock(mutex_);
    const uint64_t h = next_handle_++;
    timinggroup_hooks_.push_back({h, std::string(mod_id), fn, user_data, {}});
    has_timinggroup_hooks_.store(true, std::memory_order_release);
    return h;
}

uint64_t ChartCompilationService::register_native_logic_pre_build(std::string_view mod_id,
                                                                  int32_t priority,
                                                                  ArkLogicPreBuildFn fn,
                                                                  void* user_data) {
    if (!track_owner(mod_id)) return 0;
    if (mod_id.empty() || !fn) return 0;
    std::lock_guard lock(mutex_);
    const uint64_t h = next_handle_++;
    logic_pre_hooks_.push_back({h, std::string(mod_id), priority, fn, user_data});
    std::stable_sort(logic_pre_hooks_.begin(), logic_pre_hooks_.end(),
                     [](const LogicPreEntry& a, const LogicPreEntry& b) { return a.priority > b.priority; });
    return h;
}

uint64_t ChartCompilationService::register_native_logic_post_build(std::string_view mod_id,
                                                                   int32_t priority,
                                                                   ArkLogicPostBuildFn fn,
                                                                   void* user_data,
                                                                   bool (*should_run)(void*)) {
    if (!track_owner(mod_id)) return 0;
    if (mod_id.empty() || !fn) return 0;
    std::lock_guard lock(mutex_);
    const uint64_t h = next_handle_++;
    logic_post_hooks_.push_back({h, std::string(mod_id), priority, fn, user_data, {},
                                 core::current_owner(), should_run});
    std::stable_sort(logic_post_hooks_.begin(), logic_post_hooks_.end(),
                     [](const LogicPostEntry& a, const LogicPostEntry& b) { return a.priority > b.priority; });
    return h;
}

uint64_t ChartCompilationService::register_native_ast_destroy(std::string_view mod_id,
                                                              ArkChartLifetimeFn fn,
                                                              void* user_data) {
    if (!track_owner(mod_id)) return 0;
    if (mod_id.empty() || !fn) return 0;
    std::lock_guard lock(mutex_);
    const uint64_t h = next_handle_++;
    ast_destroy_hooks_.push_back({h, std::string(mod_id), fn, user_data});
    return h;
}

uint64_t ChartCompilationService::register_native_chart_destroy(std::string_view mod_id,
                                                                ArkChartLifetimeFn fn,
                                                                void* user_data) {
    if (!track_owner(mod_id)) return 0;
    if (mod_id.empty() || !fn) return 0;
    std::lock_guard lock(mutex_);
    const uint64_t h = next_handle_++;
    chart_destroy_hooks_.push_back({h, std::string(mod_id), fn, user_data});
    return h;
}

uint64_t ChartCompilationService::register_native_render_arctap_hook(std::string_view mod_id,
                                                                     ArkRenderArcTapBuiltFn fn,
                                                                     void* user_data) {
    if (!track_owner(mod_id)) return 0;
    if (mod_id.empty() || !fn) return 0;
    std::lock_guard lock(mutex_);
    const uint64_t h = next_handle_++;
    render_arctap_hooks_.push_back({h, std::string(mod_id), fn, user_data});
    has_render_arctap_hooks_.store(true, std::memory_order_release);
    return h;
}

uint64_t ChartCompilationService::register_native_note_opacity_hook(std::string_view mod_id,
                                                                    ArkNoteOpacityFn fn,
                                                                    void* user_data) {
    if (!track_owner(mod_id)) return 0;
    if (mod_id.empty() || !fn) return 0;
    std::lock_guard lock(mutex_);
    const uint64_t h = next_handle_++;
    opacity_hooks_.push_back({h, std::string(mod_id), fn, user_data});
    render_effects_version_.fetch_add(1, std::memory_order_release);
    has_render_note_effects_.store(true, std::memory_order_release);
    return h;
}

uint64_t ChartCompilationService::register_native_aff_preprocessor(std::string_view mod_id,
                                                                   int32_t priority,
                                                                   ArkAffPreprocessFn fn,
                                                                   void* user_data,
                                                                   ArkAffSourcePreprocessFn source_fn) {
    if (mod_id.empty() || (!fn && !source_fn)) return 0;
    AffPreprocessFn wrapper = [this, fn, user_data, source_fn](
        std::string_view input, const AffPreprocessContext& pass) -> std::optional<std::string> {
        std::string out;
        bool wrote = false;
        struct WriteCtx {
            std::string* out;
            bool* wrote;
        } ctx{&out, &wrote};
        const auto writer = [](const char* data, size_t len, void* raw_ctx) -> bool {
            auto* w = static_cast<WriteCtx*>(raw_ctx);
            if (!w || !w->out || !w->wrote || !data || len == 0 || len > (16u * 1024u * 1024u)) return false;
            w->out->assign(data, len);
            *w->wrote = true;
            return true;
        };
        bool accepted = false;
        if (source_fn) {
            const std::string origin(pass.origin), song(pass.song_id), path(pass.aff_path);
            const ArkAffSourceInfo info{sizeof(ArkAffSourceInfo), pass.difficulty, pass.scene_generation,
                                        pass.revision, origin.c_str(), song.c_str(), path.c_str()};
            accepted = source_fn(&info, input.data(), input.size(), writer, &ctx, user_data);
            // A presenter may accept a source without rewriting its AFF bytes.
            if (accepted && isolator_ && origin == "native_parse")
                isolator_->bind_presented_chart(song, pass.difficulty);
        } else {
            accepted = fn(input.data(), input.size(), writer, &ctx, user_data);
        }
        if (accepted && wrote) return out;
        return std::nullopt;
    };
    if (!source_fn) {
        return register_aff_preprocess(mod_id, priority, std::move(wrapper));
    }
    if (!track_owner(mod_id)) return 0;
    std::lock_guard lock(mutex_);
    const uint64_t handle = next_handle_++;
    aff_source_preprocess_hooks_.push_back({handle, std::string(mod_id), priority, std::move(wrapper)});
    std::stable_sort(aff_source_preprocess_hooks_.begin(), aff_source_preprocess_hooks_.end(),
                     [](const AffPreprocessEntry& a, const AffPreprocessEntry& b) {
                         return a.priority > b.priority;
                     });
    has_aff_source_preprocessors_.store(true, std::memory_order_release);
    return handle;
}

uint64_t ChartCompilationService::register_native_sky_ranges(std::string_view mod_id,
                                                             ArkSkyRangesFn fn,
                                                             void* user_data) {
    if (mod_id.empty() || !fn) return 0;
    return register_sky_ranges(mod_id, [fn, user_data](const ChartPrepareSummary& chart) -> std::vector<ChartTimeRange> {
        ArkChartTimeRange buf[64]{};
        const size_t n = std::min<size_t>(
            fn(chart.song_id.c_str(), chart.last_note_ms, buf, 64u, user_data), 64u);
        std::vector<ChartTimeRange> out;
        out.reserve(n);
        for (size_t i = 0; i < n; ++i) {
            out.push_back(ChartTimeRange{buf[i].start_ms, buf[i].end_ms});
        }
        return out;
    });
}

uint64_t ChartCompilationService::register_lua_directive(std::string_view mod_id,
                                                         std::string_view keyword,
                                                         LuaDirectiveFn fn) {
    if (!track_owner(mod_id)) return 0;
    if (mod_id.empty() || keyword.empty() || !fn) return 0;
    std::lock_guard lock(mutex_);
    const uint64_t h = next_handle_++;
    directives_.push_back({h, std::string(mod_id), std::string(keyword), nullptr, nullptr, std::move(fn)});
    has_directives_.store(true, std::memory_order_release);
    return h;
}

uint64_t ChartCompilationService::register_lua_timinggroup_hook(std::string_view mod_id,
                                                                LuaTimingGroupFn fn) {
    if (!track_owner(mod_id)) return 0;
    if (mod_id.empty() || !fn) return 0;
    std::lock_guard lock(mutex_);
    const uint64_t h = next_handle_++;
    timinggroup_hooks_.push_back({h, std::string(mod_id), nullptr, nullptr, std::move(fn)});
    has_timinggroup_hooks_.store(true, std::memory_order_release);
    return h;
}

uint64_t ChartCompilationService::register_lua_chart_build_hook(std::string_view mod_id,
                                                                int32_t priority,
                                                                LuaChartBuildFn fn) {
    if (!track_owner(mod_id)) return 0;
    if (mod_id.empty() || !fn) return 0;
    std::lock_guard lock(mutex_);
    const uint64_t h = next_handle_++;
    logic_post_hooks_.push_back({h, std::string(mod_id), priority, nullptr, nullptr, std::move(fn)});
    std::stable_sort(logic_post_hooks_.begin(), logic_post_hooks_.end(),
                     [](const LogicPostEntry& a, const LogicPostEntry& b) { return a.priority > b.priority; });
    return h;
}

uint64_t ChartCompilationService::register_sky_ranges(std::string_view mod_id, ChartSkyRangesFn fn) {
    if (!track_owner(mod_id)) return 0;
    if (mod_id.empty() || !fn) return 0;
    std::lock_guard lock(mutex_);
    const uint64_t handle = next_handle_++;
    sky_ranges_hooks_.push_back({handle, std::string(mod_id), std::move(fn)});
    return handle;
}

std::vector<ChartTimeRange> ChartCompilationService::sky_ranges(const ChartPrepareSummary& chart) const {
    std::vector<SkyRangesEntry> snapshot;
    {
        std::lock_guard lock(mutex_);
        snapshot = sky_ranges_hooks_;
    }
    std::vector<ChartTimeRange> ranges;
    for (const auto& entry : snapshot) {
        core::OwnerScope scope(entry.activation);
        if (!scope.entered() || (entry.activation && !entry.activation->permits(ARK_CAP_CUSTOM_CHART)) ||
            (isolator_ && !isolator_->allows_playfield_mutation(entry.owner_mod_id))) continue;
        auto spec = entry.fn(chart);
        ranges.insert(ranges.end(), spec.begin(), spec.end());
    }
    return ranges;
}

bool ChartCompilationService::has_sky_ranges_hooks() const {
    std::lock_guard lock(mutex_);
    return !sky_ranges_hooks_.empty();
}

uint64_t ChartCompilationService::register_aff_preprocess(std::string_view mod_id,
                                                          int32_t priority,
                                                          AffPreprocessFn fn) {
    if (!track_owner(mod_id)) return 0;
    if (mod_id.empty() || !fn) return 0;
    std::lock_guard lock(mutex_);
    const uint64_t handle = next_handle_++;
    aff_preprocess_hooks_.push_back({handle, std::string(mod_id), priority, std::move(fn)});
    std::stable_sort(aff_preprocess_hooks_.begin(), aff_preprocess_hooks_.end(),
                     [](const AffPreprocessEntry& a, const AffPreprocessEntry& b) {
                         return a.priority > b.priority;
                     });
    has_aff_preprocessors_.store(true, std::memory_order_release);
    return handle;
}

bool ChartCompilationService::protect_chart_build(std::string_view reason) const {
    if (sandbox_mode() != ARK_SANDBOX_OFFLINE) return false;
    if (host_base_ || (isolator_ && isolator_->has_result_session()))
        return isolator_ && isolator_->protect_build(reason);
    // Detached compilation produces only the caller's in-memory document.
    if (isolator_) isolator_->latch_chart_not_saved(reason);
    return true;
}

bool ChartCompilationService::run_aff_preprocessors(std::string_view input,
                                                    std::string& out_transformed,
                                                    AffPreprocessContext context) const {
    if (sandbox_mode() != ARK_SANDBOX_OFFLINE || input.empty() ||
        (!has_aff_preprocessors() && !has_aff_source_preprocessors())) {
        return false;
    }
    std::vector<AffPreprocessEntry> snapshot;
    {
        std::lock_guard lock(mutex_);
        snapshot.reserve(aff_source_preprocess_hooks_.size() + aff_preprocess_hooks_.size());
        snapshot.insert(snapshot.end(), aff_source_preprocess_hooks_.begin(), aff_source_preprocess_hooks_.end());
        snapshot.insert(snapshot.end(), aff_preprocess_hooks_.begin(), aff_preprocess_hooks_.end());
        if (!aff_source_preprocess_hooks_.empty() && !aff_preprocess_hooks_.empty()) {
            std::stable_sort(snapshot.begin(), snapshot.end(),
                             [](const AffPreprocessEntry& a, const AffPreprocessEntry& b) {
                                 return a.priority > b.priority;
                             });
        }
        context.pass_id = next_aff_pass_id_++;
    }
    auto* pext = parser_ext_.load(std::memory_order_acquire);
    const bool run_parser_ext = pext && pext->has_hooks_for("aff");
    if (snapshot.empty() && !run_parser_ext) return false;

    std::string current;
    bool modified = false;
    for (const auto& entry : snapshot) {
        if (!entry.fn) continue;
        core::OwnerScope scope(entry.activation);
        if (!scope.entered() || (entry.activation && !entry.activation->permits(ARK_CAP_CUSTOM_CHART)) ||
            (isolator_ && !isolator_->allows_playfield_mutation(entry.owner_mod_id))) continue;
        const std::string_view view = modified ? std::string_view(current) : input;
        std::optional<std::string> res;
        try {
            res = entry.fn(view, context);
        } catch (const std::exception& e) {
            log(ARK_LOG_WARN, std::string("AFF preprocessor exception skipped: ") + e.what());
            continue;
        } catch (...) {
            log(ARK_LOG_WARN, "AFF preprocessor non-standard exception skipped");
            continue;
        }
        if ((entry.activation && !entry.activation->permits(ARK_CAP_CUSTOM_CHART)) ||
            (isolator_ && !isolator_->allows_playfield_mutation(entry.owner_mod_id))) continue;
        if (res && !res->empty() && *res != view) {
            current = std::move(*res);
            modified = true;
            // Account for each writer while its activation is still in scope.
            if (!protect_chart_build("chart_pipeline_aff_preprocess")) return false;
        }
    }
    if (run_parser_ext) {
        ParserSourceContext pctx;
        pctx.target = "aff";
        pctx.origin = context.origin.empty() ? "native_parse" : context.origin;
        pctx.format = "aff";
        pctx.record_id = context.song_id;
        pctx.difficulty = context.difficulty;
        pctx.scene_generation = context.scene_generation;
        pctx.revision = context.revision;
        pctx.parse_mode = context.parse_mode;
        const std::string_view view = modified ? std::string_view(current) : input;
        auto pres = pext->process_source("aff", view, pctx);
        if (pres.ok && pres.modified && !pres.text.empty() && pres.text != view) {
            current = std::move(pres.text);
            modified = true;
            if (!protect_chart_build("chart_pipeline_aff_preprocess")) return false;
        }
    }
    if (modified) {
        out_transformed = std::move(current);
    }
    return modified;
}

bool ChartCompilationService::unregister_callback(std::string_view mod_id, uint64_t handle) {
    if (handle == 0) return false;
    std::lock_guard lock(mutex_);
    auto erase_from = [&](auto& vec) -> bool {
        const size_t before = vec.size();
        std::erase_if(vec, [&](const auto& e) {
            return core::same_owner(e.activation) && e.handle == handle && (mod_id.empty() || e.owner_mod_id == mod_id);
        });
        return vec.size() != before;
    };
    const bool erased =
        erase_from(note_parsers_) || erase_from(directives_) || erase_from(timinggroup_hooks_) ||
        erase_from(logic_pre_hooks_) || erase_from(logic_post_hooks_) || erase_from(sky_ranges_hooks_) ||
        erase_from(aff_preprocess_hooks_) || erase_from(aff_source_preprocess_hooks_) || erase_from(ast_destroy_hooks_) ||
        erase_from(chart_destroy_hooks_) || erase_from(render_arctap_hooks_) || erase_from(opacity_hooks_);
    if (erased) render_effects_version_.fetch_add(1, std::memory_order_release);
    has_note_parsers_.store(!note_parsers_.empty(), std::memory_order_release);
    has_directives_.store(!directives_.empty(), std::memory_order_release);
    has_aff_preprocessors_.store(!aff_preprocess_hooks_.empty(), std::memory_order_release);
    has_aff_source_preprocessors_.store(!aff_source_preprocess_hooks_.empty(), std::memory_order_release);
    has_timinggroup_hooks_.store(!timinggroup_hooks_.empty(), std::memory_order_release);
    has_render_arctap_hooks_.store(!render_arctap_hooks_.empty(), std::memory_order_release);
    has_render_note_effects_.store(
        !note_lower_hidden_rules_.empty() || !opacity_hooks_.empty() ||
            has_saved_opacity_baselines_.load(std::memory_order_acquire),
        std::memory_order_release);
    return erased;
}

size_t ChartCompilationService::unregister_mod(std::string_view mod_id) {
    if (mod_id.empty() || (core::current_owner() && core::current_owner()->mod_id != mod_id)) return 0;
    std::lock_guard lock(mutex_);
    size_t removed = 0;
    removed += extended_ast_requesters_.erase(core::resource_key(mod_id));
    removed += authored_arctap_requesters_.erase(core::resource_key(mod_id));
    removed += extended_rules_requesters_.erase(core::resource_key(mod_id));
    auto erase_mod = [&](auto& vec) {
        const size_t before = vec.size();
        std::erase_if(vec, [&](const auto& e) { return e.activation == core::current_owner() && e.owner_mod_id == mod_id; });
        removed += (before - vec.size());
    };
    erase_mod(note_parsers_);
    erase_mod(directives_);
    erase_mod(timinggroup_hooks_);
    erase_mod(logic_pre_hooks_);
    erase_mod(logic_post_hooks_);
    erase_mod(sky_ranges_hooks_);
    erase_mod(aff_preprocess_hooks_);
    erase_mod(aff_source_preprocess_hooks_);
    erase_mod(ast_destroy_hooks_);
    erase_mod(chart_destroy_hooks_);
    erase_mod(render_arctap_hooks_);
    const size_t before_op = opacity_hooks_.size();
    erase_mod(opacity_hooks_);
    if (opacity_hooks_.size() != before_op) {
        render_effects_version_.fetch_add(1, std::memory_order_release);
    }
    has_note_parsers_.store(!note_parsers_.empty(), std::memory_order_release);
    has_directives_.store(!directives_.empty(), std::memory_order_release);
    has_aff_preprocessors_.store(!aff_preprocess_hooks_.empty(), std::memory_order_release);
    has_aff_source_preprocessors_.store(!aff_source_preprocess_hooks_.empty(), std::memory_order_release);
    has_timinggroup_hooks_.store(!timinggroup_hooks_.empty(), std::memory_order_release);
    has_render_arctap_hooks_.store(!render_arctap_hooks_.empty(), std::memory_order_release);
    has_render_note_effects_.store(
        !note_lower_hidden_rules_.empty() || !opacity_hooks_.empty() ||
            has_saved_opacity_baselines_.load(std::memory_order_acquire),
        std::memory_order_release);
    return removed;
}

bool ChartCompilationService::set_ast_flag(void* ast_chart, std::string_view flag_key, bool value) {
    if (!ast_chart || flag_key.empty()) return false;
    std::lock_guard lock(mutex_);
    ast_flags_[ast_chart][std::string(flag_key)] = value;
    return true;
}

bool ChartCompilationService::get_chart_flag(void* logic_chart, std::string_view flag_key) const {
    if (!logic_chart || flag_key.empty()) return false;
    std::lock_guard lock(mutex_);
    auto it = chart_flags_.find(logic_chart);
    if (it == chart_flags_.end()) return false;
    auto fit = it->second.find(std::string(flag_key));
    return fit != it->second.end() && fit->second;
}

bool ChartCompilationService::set_note_props(void* logic_chart, void* logic_note,
                                             const ArkTimingGroupProps& props) {
    if (!logic_chart || !logic_note) return false;
    std::lock_guard lock(mutex_);
    chart_owned_notes_[logic_chart].push_back(logic_note);
    note_props_[logic_note] = props;
    has_note_props_.store(true, std::memory_order_release);
    return true;
}

bool ChartCompilationService::set_note_maya_hidden(void* logic_chart, void* logic_note, bool hidden) {
    if (!logic_chart || !logic_note) return false;
    std::lock_guard lock(mutex_);
    chart_owned_notes_[logic_chart].push_back(logic_note);
    note_maya_hidden_[logic_note] = hidden;
    if (hidden) has_maya_hidden_.store(true, std::memory_order_release);
    return true;
}

bool ChartCompilationService::set_note_arctap_scale_x(void* logic_chart, void* logic_arctap, float scale_x) {
    if (!logic_chart || !logic_arctap || !std::isfinite(scale_x) || scale_x <= 0.0f) return false;
    std::lock_guard lock(mutex_);
    chart_owned_notes_[logic_chart].push_back(logic_arctap);
    note_arctap_scale_x_[logic_arctap] = scale_x;
    has_arctap_scale_x_.store(true, std::memory_order_release);
    return true;
}

size_t ChartCompilationService::get_logic_arctaps(void* logic_chart,
                                                  ArkLogicArcTapInfo* out_items,
                                                  size_t max_count) const {
    using namespace chart_pipeline_detail;
    if (!logic_chart) return 0u;
    const auto& b = bindings_.get();
    const auto all_notes = read_at<RawPtrVec>(logic_chart, b.gameplay.logic_chart_all_notes_begin_offset);
    size_t note_count = 0;
    if (!safe_ptr_vec_count(all_notes, note_count)) return 0u;

    size_t total = 0u;
    for (size_t i = 0; i < note_count; ++i) {
        void* note = all_notes.begin[i];
        if (!note || rtti_name_of(note) != "12LogicArcNote") continue;
        const auto taps = read_at<RawPtrVec>(note, b.gameplay.logic_arc_arctaps_begin_offset);
        size_t tap_count = 0;
        if (!safe_ptr_vec_count(taps, tap_count)) continue;
        for (size_t j = 0; j < tap_count; ++j) {
            void* tap = taps.begin[j];
            if (!tap) continue;
            if (out_items && total < max_count) {
                ArkLogicArcTapInfo item{};
                item.logic_arctap = tap;
                item.time_ms = read_at<int32_t>(tap, b.gameplay.logic_note_start_time_ms_offset);
                item.timing_group = read_at<int32_t>(tap, b.gameplay.logic_note_timing_group_offset);
                item.world_x = read_at<float>(tap, b.gameplay.logic_arctap_world_pos_offset);
                out_items[total] = item;
            }
            ++total;
        }
    }
    return total;
}

bool ChartCompilationService::get_build_caps(ArkChartBuildCaps* out_caps) const {
    if (!out_caps) return false;
    if (out_caps->struct_size != 0u && out_caps->struct_size < sizeof(ArkChartBuildCaps)) {
        return false;
    }
    ArkChartBuildCaps caps{};
    caps.struct_size = static_cast<uint32_t>(sizeof(ArkChartBuildCaps));
    uint32_t cflags = ARK_CHART_BUILD_CAP_AFF_PREPROCESS | ARK_CHART_BUILD_CAP_LOGIC_INSPECT;
    if (host_base_ && timing_ctor_addr_ && timing_init_addr_ &&
        timing_push_addr_ && ref_autorelease_addr_) {
        cflags |= ARK_CHART_BUILD_CAP_TIMING_INJECT;
    }
    if (aff_parse_addr_ && ast_destroy_addr_) {
        cflags |= ARK_CHART_BUILD_CAP_SYNTHETIC_AST;
    }
    if (hooks_.aff_parse_hooked || aff_parse_addr_ != 0) {
        cflags |= ARK_CHART_BUILD_CAP_HOT_REBUILD_BRIDGE;
    }
    // Note: ARK_CHART_BUILD_CAP_DIRECT_NOTE_CTOR is intentionally left unset (0).
    // Current binding profiles expose AffParse / LogicChart::create / LogicTimingEvent ctors
    // and LogicNote field views, but do NOT expose native constructors, sizeof, or vtable RVAs
    // for Ast*/Logic{Tap,Hold,Arc,ArcTap}Note. Callers must use the compatibility text bridge
    // for base note shells and structured logic inspection + IR metadata for ArcCreate parity.
    caps.capability_flags = cflags;

    uint32_t sflags = 0u;
    if (hooks_.installed) sflags |= (1u << 0);
    if (hooks_.parser_stage_hooked) sflags |= (1u << 1);
    if (hooks_.timinggroup_stage_hooked) sflags |= (1u << 2);
    if (hooks_.logic_stage_hooked) sflags |= (1u << 3);
    if (hooks_.render_stage_hooked) sflags |= (1u << 4);
    if (hooks_.aff_parse_hooked) sflags |= (1u << 5);
    if (hooks_.ast_parse_hooked) sflags |= (1u << 6);
    caps.stage_flags = sflags;

    *out_caps = caps;
    return true;
}

size_t ChartCompilationService::get_logic_notes(void* logic_chart,
                                                ArkLogicNoteInfo* out_items,
                                                size_t max_count) const {
    using namespace chart_pipeline_detail;
    if (!logic_chart) return 0u;
    const auto& b = bindings_.get();
    const bindings::LogicChartView chart_view(logic_chart, b);
    const uint8_t mirror_flag = chart_view.is_mirror() ? 1u : 0u;
    const auto all_notes = read_at<RawPtrVec>(logic_chart, b.gameplay.logic_chart_all_notes_begin_offset);
    size_t note_count = 0;
    if (!safe_ptr_vec_count(all_notes, note_count)) return 0u;

    std::unordered_set<void*> emitted_arctaps;
    size_t total = 0u;

    auto emit = [&](const ArkLogicNoteInfo& item) {
        if (out_items && total < max_count) {
            out_items[total] = item;
        }
        ++total;
    };

    for (size_t i = 0; i < note_count; ++i) {
        void* note = all_notes.begin[i];
        if (!note) continue;
        const std::string rtti = rtti_name_of(note);
        uint8_t kind = ARK_LOGIC_NOTE_KIND_UNKNOWN;
        if (rtti == "12LogicTapNote") {
            kind = ARK_LOGIC_NOTE_KIND_TAP;
        } else if (rtti == "13LogicHoldNote") {
            kind = ARK_LOGIC_NOTE_KIND_HOLD;
        } else if (rtti == "12LogicArcNote") {
            kind = ARK_LOGIC_NOTE_KIND_ARC;
        } else if (rtti == "15LogicArcTapNote") {
            if (emitted_arctaps.contains(note)) continue;
            kind = ARK_LOGIC_NOTE_KIND_ARCTAP;
        } else {
            continue;
        }

        const bindings::LogicNoteView nv(note, b);
        ArkLogicNoteInfo info{};
        info.struct_size = static_cast<uint32_t>(sizeof(ArkLogicNoteInfo));
        info.note_kind = kind;
        info.chart_is_mirror = mirror_flag;
        info.logic_note = note;
        info.timing_group = nv.timing_group_idx();
        info.start_time_ms = nv.start_time_ms();
        info.end_time_ms = nv.end_time_ms();

        if (kind == ARK_LOGIC_NOTE_KIND_TAP || kind == ARK_LOGIC_NOTE_KIND_HOLD) {
            if (const auto sp = nv.start_pos()) {
                info.start_x = sp.lane();
                info.start_y = sp.y();
            }
            emit(info);
        } else if (kind == ARK_LOGIC_NOTE_KIND_ARC) {
            const bindings::LogicArcNoteView av(note, b);
            info.is_skyline = (av.void_type() != 0) ? 1u : 0u;
            info.arc_color = av.color();
            if (const auto sp = av.start_pos()) {
                info.start_x = sp.sky_touch();
            }
            if (const auto ep = av.end_pos()) {
                info.end_x = ep.sky_touch();
            }
            info.start_y = av.start_y_factor();
            info.end_y = av.end_y_factor();
            emit(info);

            const auto taps = read_at<RawPtrVec>(note, b.gameplay.logic_arc_arctaps_begin_offset);
            size_t tap_count = 0;
            if (safe_ptr_vec_count(taps, tap_count)) {
                for (size_t j = 0; j < tap_count; ++j) {
                    void* tap = taps.begin[j];
                    if (!tap) continue;
                    emitted_arctaps.insert(tap);
                    const bindings::LogicArcTapNoteView tv(tap, b);
                    ArkLogicNoteInfo tinfo{};
                    tinfo.struct_size = static_cast<uint32_t>(sizeof(ArkLogicNoteInfo));
                    tinfo.note_kind = ARK_LOGIC_NOTE_KIND_ARCTAP;
                    tinfo.is_skyline = info.is_skyline;
                    tinfo.chart_is_mirror = mirror_flag;
                    tinfo.logic_note = tap;
                    tinfo.parent_logic_arc = note;
                    tinfo.timing_group = tv.timing_group_idx();
                    tinfo.start_time_ms = tv.start_time_ms();
                    tinfo.end_time_ms = tv.start_time_ms();
                    tinfo.child_index = static_cast<uint32_t>(j);
                    tinfo.arc_color = info.arc_color;
                    const auto wp = tv.world_pos();
                    tinfo.start_x = wp.x;
                    tinfo.start_y = wp.y;
                    emit(tinfo);
                }
            }
        } else if (kind == ARK_LOGIC_NOTE_KIND_ARCTAP) {
            emitted_arctaps.insert(note);
            const bindings::LogicArcTapNoteView tv(note, b);
            info.parent_logic_arc = tv.parent_arc();
            info.end_time_ms = info.start_time_ms;
            const auto wp = tv.world_pos();
            info.start_x = wp.x;
            info.start_y = wp.y;
            emit(info);
        }
    }
    return total;
}

size_t ChartCompilationService::get_logic_arctap_details(void* logic_chart,
                                                         ArkLogicArcTapDetail* out_items,
                                                         size_t max_count) const {
    using namespace chart_pipeline_detail;
    if (!logic_chart) return 0u;
    const auto& b = bindings_.get();
    const bindings::LogicChartView chart_view(logic_chart, b);
    const uint8_t mirror_flag = chart_view.is_mirror() ? 1u : 0u;
    const auto all_notes = read_at<RawPtrVec>(logic_chart, b.gameplay.logic_chart_all_notes_begin_offset);
    size_t note_count = 0;
    if (!safe_ptr_vec_count(all_notes, note_count)) return 0u;

    size_t total = 0u;
    for (size_t i = 0; i < note_count; ++i) {
        void* arc_ptr = all_notes.begin[i];
        if (!arc_ptr || rtti_name_of(arc_ptr) != "12LogicArcNote") continue;
        const bindings::LogicArcNoteView av(arc_ptr, b);
        const auto taps = read_at<RawPtrVec>(arc_ptr, b.gameplay.logic_arc_arctaps_begin_offset);
        size_t tap_count = 0;
        if (!safe_ptr_vec_count(taps, tap_count) || tap_count == 0u) continue;

        const int32_t arc_group = av.timing_group_idx();
        const int32_t arc_start_ms = av.start_time_ms();
        const int32_t arc_end_ms = av.end_time_ms();
        const int32_t arc_color = av.color();
        const uint8_t arc_skyline = (av.void_type() != 0) ? 1u : 0u;
        const float arc_sx = av.start_pos() ? av.start_pos().sky_touch() : 0.0f;
        const float arc_ex = av.end_pos() ? av.end_pos().sky_touch() : 0.0f;
        const float arc_sy = av.start_y_factor();
        const float arc_ey = av.end_y_factor();

        for (size_t j = 0; j < tap_count; ++j) {
            void* tap_ptr = taps.begin[j];
            if (!tap_ptr) continue;
            if (out_items && total < max_count) {
                const bindings::LogicArcTapNoteView tv(tap_ptr, b);
                const auto wp = tv.world_pos();
                ArkLogicArcTapDetail item{};
                item.struct_size = static_cast<uint32_t>(sizeof(ArkLogicArcTapDetail));
                item.child_index = static_cast<uint32_t>(j);
                item.logic_arctap = tap_ptr;
                item.parent_logic_arc = arc_ptr;
                item.time_ms = tv.start_time_ms();
                const int32_t tg = tv.timing_group_idx();
                item.timing_group = (tg != 0 || arc_group == 0) ? tg : arc_group;
                item.parent_start_ms = arc_start_ms;
                item.parent_end_ms = arc_end_ms;
                item.parent_color = arc_color;
                item.parent_is_skyline = arc_skyline;
                item.chart_is_mirror = mirror_flag;
                item.world_x = wp.x;
                item.world_y = wp.y;
                item.parent_start_x = arc_sx;
                item.parent_end_x = arc_ex;
                item.parent_start_y = arc_sy;
                item.parent_end_y = arc_ey;
                out_items[total] = item;
            }
            ++total;
        }
    }
    return total;
}


} // namespace ark::runtime
