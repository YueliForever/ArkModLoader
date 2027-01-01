#include "chart_pipeline/chart_sky_geometry.hpp"

#include "chart_pipeline/chart_compilation_service.hpp"
#include "cocos312/game_string.hpp"
#include "game/views/gameplay_views.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <span>
#include <unordered_map>


namespace ark::runtime {
namespace {

constexpr size_t kAstGroup = 8;
constexpr size_t kAstEnabled = 12;
constexpr size_t kAstNoInput = 13;
constexpr size_t kNumberValue = 8;
constexpr size_t kAstStartMs = 24;
constexpr size_t kAstEndMs = 28;
constexpr size_t kAstLane = 32;
constexpr size_t kAstArcStartY = 64;
constexpr size_t kAstArcEndY = 68;
constexpr size_t kAstArcStartX = 32;
constexpr size_t kAstArcEndX = 36;
constexpr size_t kAstArcColor = 72;
constexpr size_t kAstArcType = 104;

struct PointerVector {
    void** begin;
    void** end;
    void** cap;
};

template <class T>
T read(const void* object, size_t offset) {
    T value;
    std::memcpy(&value, static_cast<const uint8_t*>(object) + offset, sizeof(T));
    return value;
}

template <class T>
void write(void* object, size_t offset, const T& value) {
    std::memcpy(static_cast<uint8_t*>(object) + offset, &value, sizeof(T));
}

std::span<void*> pointer_span(PointerVector range) {
    const auto start = reinterpret_cast<uintptr_t>(range.begin);
    const auto end = reinterpret_cast<uintptr_t>(range.end);
    const auto cap = reinterpret_cast<uintptr_t>(range.cap);
    if (!start || end < start || end > cap || (end - start) % sizeof(void*) != 0 ||
        (end - start) / sizeof(void*) > 250000) return {};
    return {range.begin, (end - start) / sizeof(void*)};
}

std::string_view type(const void* object) {
    if (!object) return {};
    const auto* table = read<const uintptr_t*>(object, 0);
    if (!table || !table[-1]) return {};
    uintptr_t raw_name = read<uintptr_t>(reinterpret_cast<const void*>(table[-1]), 8);
    if constexpr (sizeof(uintptr_t) == 8) {
        raw_name &= ~(uintptr_t{1} << 63); /* Strip Apple ARM64 _LIBCXXABI_NON_UNIQUE_RTTI_BIT */
    }
    const auto* name = reinterpret_cast<const char*>(raw_name);
    return name ? std::string_view(name) : std::string_view{};
}

struct Conversion {
    size_t index;
    int32_t time;
    int32_t group;
    float authored_x;
};

struct AuthoredArcTap {
    int32_t group;
    float midpoint;
    float y;
    float width_px;
};

class ScopedChartGateBatch {
public:
    ScopedChartGateBatch(core::NativeHookRegistry& registry, std::span<const core::CodeWordChange> sites)
        : registry_(registry) {
        for (const auto& site : sites) {
            uint32_t current = 0;
            if (registry_.read_pristine_bytes(site.address, reinterpret_cast<uint8_t*>(&current), sizeof(current)) &&
                current == site.expected) {
                patched_.push_back(site);
            }
        }
        if (!registry_.replace_code_words(patched_)) patched_.clear();
    }

    ~ScopedChartGateBatch() {
        if (patched_.empty()) return;
        for (auto& site : patched_) std::swap(site.expected, site.replacement);
        (void)registry_.replace_code_words(patched_);
    }

    [[nodiscard]] size_t patched_count() const noexcept { return patched_.size(); }

private:
    core::NativeHookRegistry& registry_;
    std::vector<core::CodeWordChange> patched_;
};

// The native integer position constructor only initializes lanes 0..5.
// Borrow native float tokens for other authored lanes during logic creation.
// This also handles cached imports without changing the stored AFF or AST.
struct ExtendedGroundLanes {
    ChartCompilationService& service;
    void* generated = nullptr;
    struct Change { void* note; void* token; size_t index; };
    std::vector<Change> changes;

    explicit ExtendedGroundLanes(ChartCompilationService& svc) : service(svc) {}
    ~ExtendedGroundLanes() {
        if (!generated) return;
        for (const auto& change : changes) write(change.note, kAstLane, change.token);
        service.destroy_synthetic_ast(generated);
    }

    void prepare(void* ast, uint32_t mode) {
        if (!ast || service.sandbox_mode() != ARK_SANDBOX_OFFLINE) return;
        const auto offset = service.resolved_bindings().gameplay.ast_notes_vec_offset;
        std::unordered_map<int32_t, size_t> keys;
        std::string text("AudioOffset:0\n-\n");
        for (void* note : pointer_span(read<PointerVector>(ast, offset))) {
            const auto name = type(note);
            if (name != "10SimpleNote" && name != "8HoldNote") continue;
            void* token = read<void*>(note, kAstLane);
            if (type(token) != "8IntValue") continue;
            const int32_t lane = read<int32_t>(token, kNumberValue);
            if (lane >= 0 && lane <= 5) continue;
            const auto [it, inserted] = keys.try_emplace(lane, keys.size());
            if (inserted) {
                // Native ground coordinates cover four lanes per unit, centered at 0.5.
                const float u = bindings::NotePositionView::ground_u(static_cast<float>(lane));
                text += "(" + std::to_string(it->second) + "," + std::to_string(u) + ");\n";
            }
            changes.push_back({note, token, it->second});
        }
        if (changes.empty()) return;
        generated = service.parse_synthetic_aff(text.c_str(), mode);
        if (!generated) return;
        const auto tokens = pointer_span(read<PointerVector>(generated, offset));
        if (tokens.size() != keys.size()) return;
        for (size_t i = 0; i < tokens.size(); ++i) {
            if (type(tokens[i]) != "10SimpleNote" || read<int32_t>(tokens[i], kAstStartMs) != static_cast<int32_t>(i) ||
                type(read<void*>(tokens[i], kAstLane)) != "10FloatValue") return;
        }
        service.latch_chart_feature("chart_pipeline_extended_ground_lanes");
        for (const auto& change : changes) {
            write(change.note, kAstLane, read<void*>(tokens[change.index], kAstLane));
        }
    }
};

struct AstEdits {
    struct HeightChange {
        void* arc;
        size_t offset;
        float original;
    };

    ChartCompilationService& service;
    void* ast;
    PointerVector original;
    void* generated = nullptr;
    std::vector<void*> replacements;
    std::vector<HeightChange> heights;

    AstEdits(ChartCompilationService& svc, void* chart, PointerVector notes)
        : service(svc), ast(chart), original(notes) {}

    ~AstEdits() {
        write(ast, service.resolved_bindings().gameplay.ast_notes_vec_offset, original);
        for (const auto& change : heights) write(change.arc, change.offset, change.original);
        if (generated) service.destroy_synthetic_ast(generated);
    }

    void invert(void* arc, size_t offset) {
        const float y = read<float>(arc, offset);
        heights.push_back({arc, offset, y});
        write(arc, offset, std::max(1.0f - y, 0.0f));
    }
};

void apply_tap_geometry(ChartCompilationService& service, void* logic,
                        std::span<const Conversion> replacements, bool mirror) {
    if (replacements.empty()) return;
    const auto& b = service.resolved_bindings();
    const auto notes = pointer_span(read<PointerVector>(logic, b.gameplay.logic_chart_all_notes_begin_offset));
    for (void* note : notes) {
        if (type(note) != "12LogicArcNote") continue;
        const bindings::LogicArcNoteView arc(note, b);
        const int32_t time = arc.start_time_ms();
        if (time == INT32_MAX || arc.end_time_ms() != time + 1 || arc.void_type() != 1) continue;
        const auto info = arc.start_pos();
        if (!info) continue;
        const int32_t group = arc.timing_group_idx();
        const float x = info.lane();
        const auto from = std::lower_bound(replacements.begin(), replacements.end(), time,
                                           [](const Conversion& entry, int32_t t) { return entry.time < t; });
        bool matched = false;
        for (auto it = from; it != replacements.end() && it->time == time; ++it) {
            const float expected = mirror ? 1.0f - it->authored_x : it->authored_x;
            if (group == it->group && std::abs(x - expected) < 0.00001f) {
                matched = true;
                break;
            }
        }
        if (!matched) continue;
        for (void* tap : pointer_span(read<PointerVector>(note, b.gameplay.logic_arc_arctaps_begin_offset))) {
            if (!tap) continue;
            (void)service.set_note_arctap_scale_x(logic, tap, 446.25f * 0.9f);
            service.set_note_arctap_visual_type(logic, tap, 3);
        }
    }
}

} // namespace

void* build_with_authored_arctap_spans(ChartCompilationService& service, void* logic, void* ast, uint32_t mode,
                                      void* (*factory)(void*, void*, uint32_t)) {
    ExtendedGroundLanes lanes(service);
    lanes.prepare(ast, mode);
    auto* registry = service.code_patching_registry();
    if (!ast || !registry) return build_with_sky_ranges(service, logic, ast, mode, factory);
    const auto& b = service.resolved_bindings();
    const auto arctap_gate = service.authored_arctap_gate_patch();
    const auto sc_gate     = service.scene_control_gate_patch();
    const auto cam_gate    = service.camera_control_gate_patch();
    if (arctap_gate || sc_gate || cam_gate) {
        static std::recursive_mutex gate_mutex;
        const std::lock_guard lock(gate_mutex);
        std::unordered_multimap<int32_t, AuthoredArcTap> authored;
        bool has_scenecontrol = false;
        bool has_camera = false;
        const bool mirror = bindings::LogicChartView(logic, b).is_mirror();
        const auto ast_notes = pointer_span(read<PointerVector>(ast, b.gameplay.ast_notes_vec_offset));
        for (const void* note : ast_notes) {
            const std::string_view rtti = type(note);
            if (sc_gate && rtti == "12SceneControl") {
                has_scenecontrol = true;
                continue;
            }
            if (cam_gate && rtti == "13CameraControl") {
                has_camera = true;
                continue;
            }
            if (!arctap_gate || rtti != "7ArcNote" || read<int32_t>(note, kAstArcColor) != 3 ||
                read<int32_t>(note, kAstArcType) != 0) continue;
            const auto t = read<int32_t>(note, kAstStartMs);
            if (t == INT32_MAX || t != read<int32_t>(note, kAstEndMs)) continue;
            const float a = read<float>(note, kAstArcStartX);
            const float bs = read<float>(note, kAstArcEndX);
            const float span = std::abs(bs - a) * 850.0f;
            if (!std::isfinite(span) || span <= 0.0f) continue;
            const float mid = (a + bs) * 0.5f;
            authored.emplace(t, AuthoredArcTap{read<int32_t>(note, kAstGroup), mirror ? 1.0f - mid : mid,
                                               read<float>(note, kAstArcStartY), std::clamp(span, 6.0f, 1700.0f)});
        }
        if (!authored.empty() || has_scenecontrol || has_camera) {
            std::vector<core::CodeWordChange> sites;
            sites.reserve(3);
            if (!authored.empty() && arctap_gate) sites.push_back(*arctap_gate);
            if (has_scenecontrol && sc_gate)      sites.push_back(*sc_gate);
            if (has_camera && cam_gate)           sites.push_back(*cam_gate);

            void* result = nullptr;
            size_t opened = 0;
            {
                // Open only the exact requested LogicChart::build branches without altering global flags.
                const ScopedChartGateBatch open_gates(*registry, sites);
                opened = open_gates.patched_count();
                if (opened != sites.size()) {
                    service.log(ARK_LOG_WARN, "Chart build gates partially opened (" +
                                std::to_string(opened) + "/" + std::to_string(sites.size()) + ")");
                }
                result = build_with_sky_ranges(service, logic, ast, mode, factory);
            }
            if (has_scenecontrol && opened > 0) service.latch_chart_feature("chart_pipeline_all_scenecontrol");
            if (has_camera && opened > 0)       service.latch_chart_feature("chart_pipeline_all_camera");

            if (!authored.empty()) {
                const size_t total = authored.size();
                float min_width = 1700.0f;
                float max_width = 0.0f;
                const auto logic_notes = pointer_span(read<PointerVector>(logic, b.gameplay.logic_chart_all_notes_begin_offset));
                for (void* arc : logic_notes) {
                    if (type(arc) != "12LogicArcNote") continue;
                    const bindings::LogicArcNoteView aview(arc, b);
                    const int32_t t = aview.start_time_ms();
                    const auto [first, last] = authored.equal_range(t);
                    if (first == last || aview.end_time_ms() != t + 1 || aview.void_type() > 1) continue;
                    const auto taps = pointer_span(read<PointerVector>(arc, b.gameplay.logic_arc_arctaps_begin_offset));
                    if (taps.size() != 1 || !taps.front()) continue;
                    const auto start = aview.start_pos();
                    const auto end = aview.end_pos();
                    if (!start || !end) continue;
                    const auto group = aview.timing_group_idx();
                    const float ax = start.lane();
                    const float bx = end.lane();
                    const float y = aview.start_y_factor();
                    auto match = last;
                    for (auto it = first; it != last; ++it) {
                        const auto& spec = it->second;
                        if (spec.group != group || std::abs(ax - spec.midpoint) > 0.0001f ||
                            std::abs(bx - spec.midpoint) > 0.0001f || std::abs(y - spec.y) > 0.0001f) continue;
                        if (match != last && match->second.width_px != spec.width_px) {
                            match = last;
                            break;
                        }
                        match = it;
                    }
                    if (match == last) continue;
                    const float width = match->second.width_px;
                    service.set_authored_arctap_width(logic, taps.front(), width);
                    authored.erase(match);
                    min_width = std::min(min_width, width);
                    max_width = std::max(max_width, width);
                }
                if (max_width > 0.0f) service.latch_chart_feature("chart_pipeline_authored_arctap_spans");
                service.log(ARK_LOG_INFO, "Authored ArcTap spans matched=" + std::to_string(total - authored.size()) +
                            "/" + std::to_string(total) + " model_width_px=" + std::to_string(max_width == 0 ? 0 : min_width) +
                            ".." + std::to_string(max_width));
            }
            return result;
        }
    }
    return build_with_sky_ranges(service, logic, ast, mode, factory);
}

void* build_with_sky_ranges(ChartCompilationService& service, void* logic, void* ast, uint32_t mode,
                            void* (*factory)(void*, void*, uint32_t)) {
    if (!ast || service.sandbox_mode() != ARK_SANDBOX_OFFLINE ||
        !service.can_change_sky() || !service.has_sky_ranges_hooks()) {
        return factory(logic, ast, mode);
    }
    const auto& b = service.resolved_bindings();
    const auto original = read<PointerVector>(ast, b.gameplay.ast_notes_vec_offset);
    const auto notes = pointer_span(original);
    if (notes.empty()) return factory(logic, ast, mode);

    const bindings::LogicChartView chart_view(logic, b);
    ChartPrepareSummary chart;
    if (const auto* id = chart_view.song_id_ptr()) {
        const auto view = id->view();
        if (view.size() <= 96) chart.song_id = view;
    }
    for (const void* note : notes) {
        const auto name = type(note);
        if (name == "10SimpleNote") chart.last_note_ms = std::max(chart.last_note_ms, read<int32_t>(note, kAstStartMs));
        if (name == "8HoldNote" || name == "7ArcNote") {
            chart.last_note_ms = std::max(chart.last_note_ms, read<int32_t>(note, kAstEndMs));
        }
    }
    const auto ranges = service.sky_ranges(chart);
    if (ranges.empty()) return factory(logic, ast, mode);
    const bool mirror = chart_view.is_mirror();
    std::vector<Conversion> conversions;
    std::vector<void*> arcs;
    std::string text("AudioOffset:0\n-\n");
    for (size_t i = 0; i < notes.size(); ++i) {
        void* note = notes[i];
        const auto name = type(note);
        if (name != "7ArcNote" && name != "10SimpleNote" && name != "8HoldNote") continue;
        const int32_t time = read<int32_t>(note, kAstStartMs);
        if (std::none_of(ranges.begin(), ranges.end(), [time](const ChartTimeRange& range) {
                return range.start_ms <= time && time <= range.end_ms;
            })) continue;
        if (name == "7ArcNote" && time != read<int32_t>(note, kAstEndMs)) {
            arcs.push_back(note);
        } else if ((name == "10SimpleNote" || name == "8HoldNote") && time != INT32_MAX) {
            void* lane = read<void*>(note, kAstLane);
            if (!lane) continue;
            if (type(lane) == "8IntValue") {
                const int32_t value = read<int32_t>(lane, kNumberValue);
                if (value < 0 || value > 5) continue;
            }
            float x = 0;
            if (!service.resolve_note_position(lane, mirror, nullptr, nullptr, &x) || !std::isfinite(x)) continue;
            x -= 0.25f;
            if (mirror) x = 1.0f - x;
            char buffer[64]{};
            const int len = std::snprintf(buffer, sizeof(buffer), "%.9f", static_cast<double>(x));
            if (len <= 0 || static_cast<size_t>(len) >= sizeof(buffer)) continue;
            for (int j = 0; j < len; ++j) {
                if (buffer[j] == ',') buffer[j] = '.';
            }
            const std::string position(buffer, static_cast<size_t>(len));
            text += "arc(" + std::to_string(time) + "," + std::to_string(time + 1) + "," +
                    position + "," + position + ",s,1.0,1.0,0,none,true)[arctap(" +
                    std::to_string(time) + ")];\n";
            conversions.push_back({i, time, read<int32_t>(note, kAstGroup), x});
        }
    }

    AstEdits edits(service, ast, original);
    if (!conversions.empty() || !arcs.empty()) {
        service.latch_not_saved("chart_pipeline_sky_ranges");
    }
    service.log(ARK_LOG_INFO,
                "sky_ranges active: song='" + std::string(chart.song_id) +
                    "' ranges=" + std::to_string(ranges.size()) +
                    " conversions=" + std::to_string(conversions.size()) +
                    " arcs=" + std::to_string(arcs.size()) +
                    " aff_bytes=" + std::to_string(text.size()));
    if (!conversions.empty()) {
        edits.generated = service.parse_synthetic_aff(text.c_str(), mode);
        const auto synthetic = edits.generated
            ? pointer_span(read<PointerVector>(edits.generated, b.gameplay.ast_notes_vec_offset)) : std::span<void*>{};
        if (synthetic.size() != conversions.size() ||
            std::any_of(synthetic.begin(), synthetic.end(), [](const void* note) { return type(note) != "7ArcNote"; })) {
            service.log(ARK_LOG_WARN,
                        "sky_ranges synthetic AST mismatch: generated=" +
                            std::to_string(edits.generated ? 1 : 0) +
                            " synthetic_count=" + std::to_string(synthetic.size()) +
                            " expected=" + std::to_string(conversions.size()) +
                            " (falling back to stock chart)");
            return factory(logic, ast, mode);
        }
        edits.replacements.assign(notes.begin(), notes.end());
        for (size_t i = 0; i < conversions.size(); ++i) {
            const auto& entry = conversions[i];
            const void* source = notes[entry.index];
            void* replacement = synthetic[i];
            write(replacement, kAstGroup, entry.group);
            write(replacement, kAstEnabled, read<uint8_t>(source, kAstEnabled));
            write(replacement, kAstNoInput, read<uint8_t>(source, kAstNoInput));
            edits.replacements[entry.index] = replacement;
        }
        auto* start = edits.replacements.data();
        auto* end = start + edits.replacements.size();
        write(ast, b.gameplay.ast_notes_vec_offset, PointerVector{start, end, end});
    }
    for (void* arc : arcs) {
        edits.invert(arc, kAstArcStartY);
        edits.invert(arc, kAstArcEndY);
    }
    void* result = factory(logic, ast, mode);
    std::sort(conversions.begin(), conversions.end(),
              [](const Conversion& a, const Conversion& b) { return a.time < b.time; });
    apply_tap_geometry(service, logic, conversions, mirror);
    service.log(ARK_LOG_INFO,
                "sky_ranges built OK: song='" + std::string(chart.song_id) +
                    "' sky_taps=" + std::to_string(conversions.size()) +
                    " inverted_arcs=" + std::to_string(arcs.size()));
    return result;
}

} // namespace ark::runtime
