#include "chart_pipeline/chart_compilation_service.hpp"
#include "host/generated/ark_chart_pipeline_api.generated.hpp"
#include "chart_pipeline/chart_sky_geometry.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <cmath>
#include <cstdlib>
#include <cstring>

#include "ark/core/binding_profile.hpp"
#include "ark/core/signature_resolver.hpp"
#include "cocos312/game_string.hpp"
#include "game/targets.hpp"

namespace ark::runtime {

namespace {

struct RawPtrVec {
    void** begin = nullptr;
    void** end = nullptr;
    void** cap = nullptr;
};

struct RawVec24 {
    uintptr_t begin = 0;
    uintptr_t end = 0;
    uintptr_t cap = 0;
};
static_assert(sizeof(RawVec24) == 24, "RawVec24 must match AAPCS64 X8 indirect 24-byte vector return");

using ParseAstFn        = void* (*)(void* tokens, uint32_t mode);
using AffParseFn        = void* (*)(const bindings::GameStdString* text, uint32_t mode);
using DestroyFn         = uintptr_t (*)(void* obj);
using ParseStatementFn  = RawVec24 (*)(void* stream, void* ast, uint32_t mode);
using ParseNoteFn       = void* (*)(void* stream);
using ParseGroupFn      = uintptr_t (*)(void* tokens, void* ast_chart, int32_t allow);
using StringSplitFn     = RawVec24 (*)(const bindings::GameStdString* text, const bindings::GameStdString* delim);
using LogicFactoryFn    = void* (*)(void* logic_chart, void* ast_chart, uint32_t mode);
using GetOrCreateArcGroupFn = void* (*)(void* logic_chart, int32_t color, uint8_t mirror);
using RenderFactoryFn   = void* (*)(void* scene, void* notes, void* scene2);
using RenderArcTapFn    = uintptr_t (*)(void* render, void* logic_arctap, void* chart, uint32_t mode, int32_t arctype, int32_t flag);
using ArcMeshInitFn     = uintptr_t (*)(void* mesh, void* first, void* last, void* arc, void* chart, char head, uintptr_t tail, int32_t mode);
using ArcMaterialFn     = uintptr_t (*)(char style, int32_t type, int32_t height, char head, char solid, uint64_t top, uint32_t bottom);
using ArcTapPosFn       = void (*)(void* render, const float* pos, uintptr_t a2, uintptr_t a3);
using TokenReadIdentFn  = void* (*)(void* stream, const bindings::GameStdString* want);
using TokenReadIntFn    = void* (*)(void* stream, const bindings::GameStdString* want);
using TokenReadFloatFn  = void* (*)(void* stream, const bindings::GameStdString* want);
using TokenExpectFn     = void (*)(void* kind, void* stream);
using TimingCtorFn      = void (*)(void* timing);
using TimingInitFn      = bool (*)(void* timing, int32_t time_ms, float raw_bpm, float beats, float speed);
using TimingPushFn      = void (*)(void* group_vec, void* timing);
using RefAutoreleaseFn  = void (*)(void* ref);
using NotePosResolveFn  = void* (*)(void* ast_num, char mirror);

struct PipelineHookState {
    std::atomic<ChartCompilationService*> instance{nullptr};
    std::atomic<uintptr_t> image_base{0};

    std::atomic<void* const*> next_parse_ast{nullptr};
    std::atomic<void* const*> next_aff_parse{nullptr};
    std::atomic<void* const*> next_ast_destroy{nullptr};
    std::atomic<void* const*> next_chart_destroy{nullptr};
    std::atomic<void* const*> next_parse_statement{nullptr};
    std::atomic<void* const*> next_parse_note{nullptr};
    std::atomic<void* const*> next_parse_group{nullptr};
    std::atomic<void* const*> next_string_split{nullptr};
    std::atomic<void* const*> next_logic_factory{nullptr};
    std::atomic<void* const*> next_get_or_create_arc_group{nullptr};
    std::atomic<void* const*> next_render_factory{nullptr};
    std::atomic<void* const*> next_render_arctap_ctor{nullptr};
    std::atomic<void* const*> next_arc_mesh_init{nullptr};
    std::atomic<void* const*> next_arc_material{nullptr};
    std::atomic<void* const*> next_arctap_pos{nullptr};

    std::atomic<uintptr_t> read_ident_addr{0};
    std::atomic<uintptr_t> read_int_addr{0};
    std::atomic<uintptr_t> read_float_addr{0};
    std::atomic<uintptr_t> expect_addr{0};
};

PipelineHookState& pipeline_hook_state() {
    static PipelineHookState s;
    return s;
}

const bindings::ResolvedBindings& active_bindings() noexcept {
    if (auto* svc = pipeline_hook_state().instance.load(std::memory_order_acquire)) {
        return svc->resolved_bindings();
    }
    return bindings::ResolvedBindings::baseline();
}

template <typename Fn>
Fn load_next(const std::atomic<void* const*>& slot_atomic) noexcept {
    void* const* slot = slot_atomic.load(std::memory_order_acquire);
    if (!slot) return nullptr;
    return reinterpret_cast<Fn>(
        reinterpret_cast<const std::atomic<void*>*>(slot)->load(std::memory_order_acquire));
}

template <typename T>
T read_at(const void* p, size_t off) noexcept {
    T val{};
    std::memcpy(&val, static_cast<const uint8_t*>(p) + off, sizeof(T));
    return val;
}

template <typename T>
void write_at(void* p, size_t off, const T& val) noexcept {
    std::memcpy(static_cast<uint8_t*>(p) + off, &val, sizeof(T));
}

bool safe_ptr_vec_count(const RawPtrVec& v, size_t& out_count) noexcept {
    const uintptr_t b = reinterpret_cast<uintptr_t>(v.begin);
    const uintptr_t e = reinterpret_cast<uintptr_t>(v.end);
    const uintptr_t c = reinterpret_cast<uintptr_t>(v.cap);
    if (b == 0 && e == 0) {
        out_count = 0;
        return true;
    }
    if (b > e || e > c || ((e - b) % sizeof(void*)) != 0) return false;
    const size_t n = static_cast<size_t>((e - b) / sizeof(void*));
    if (n > 250000u) return false;
    out_count = n;
    return true;
}

std::string rtti_name_of(const void* obj) {
    if (!obj) return {};
    const auto* vt = read_at<const uintptr_t*>(obj, 0);
    if (!vt) return {};
    const uintptr_t ti = vt[-1];
    if (!ti) return {};
    uintptr_t raw_name = read_at<uintptr_t>(reinterpret_cast<const void*>(ti), 8);
    if constexpr (sizeof(uintptr_t) == 8) {
        raw_name &= ~(uintptr_t{1} << 63); /* Strip Apple ARM64 _LIBCXXABI_NON_UNIQUE_RTTI_BIT */
    }
    const char* name = reinterpret_cast<const char*>(raw_name);
    if (!name) return {};
    size_t len = 0;
    while (len < 96 && name[len] != '\0') ++len;
    return std::string(name, len);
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

// Per-thread active parsing & coloring contexts
struct ParseAstScope {
    void* active_ast = nullptr;
    std::vector<std::pair<int32_t, ArkTimingGroupProps>> pending_groups;
    ParseAstScope* prev = nullptr;
    static thread_local ParseAstScope* current;
    ParseAstScope() : prev(current) { current = this; }
    ~ParseAstScope() { current = prev; }
};
thread_local ParseAstScope* ParseAstScope::current = nullptr;

struct GroupCaptureScope {
    int32_t group_index = 0;
    std::string raw_attrs;
    bool captured = false;
    GroupCaptureScope* prev = nullptr;
    static thread_local GroupCaptureScope* current;
    explicit GroupCaptureScope(int32_t idx) : group_index(idx), prev(current) { current = this; }
    ~GroupCaptureScope() { current = prev; }
};
thread_local GroupCaptureScope* GroupCaptureScope::current = nullptr;

thread_local const ArkTimingGroupProps* t_active_trace_color = nullptr;
thread_local bool t_has_active_trace_color = false;
thread_local ArkTimingGroupProps t_active_trace_color_storage{};
thread_local bool t_in_synthetic_aff_parse = false;

// Reads the current lookahead token identifier text safely.
// Matches baseline ABI (TIDENT: +0 vtable, +8 GameStdString): verifies RTTI contains "TIDENT"
// before reading offset +8, and only refills *tok_global from stream when allow_refill is true.
bool read_current_token_text(void* token_stream, std::string& out_text, bool allow_refill = false) {
    const uintptr_t base = pipeline_hook_state().image_base.load(std::memory_order_acquire);
    if (!base) return false;
    auto** tok_global = reinterpret_cast<void**>(base + active_bindings().gameplay.token_global_rva);
    void* tok = *tok_global;
    if (!tok) {
        if (!allow_refill || !token_stream) return false;
        auto*** cursor = reinterpret_cast<void***>(token_stream);
        if (!cursor || !*cursor) return false;
        tok = *(*cursor)++;
        *tok_global = tok;
    }
    if (!tok) return false;
    const std::string type_name = rtti_name_of(tok);
    if (type_name.find("TIDENT") == std::string::npos) return false;
    // TIDENT payload (GameStdString) sits at offset +8 right after the 8-byte vtable pointer.
    const auto* gs = reinterpret_cast<const bindings::GameStdString*>(
        static_cast<const uint8_t*>(tok) + 8);
    const std::string_view sv = gs->view();
    if (sv.empty() || sv.size() > 64) return false;
    out_text.assign(sv.data(), sv.size());
    return true;
}

bool make_stack_game_string(bindings::GameStdString& out, std::string_view text) noexcept {
    out = bindings::GameStdString::make_borrowed(text);
    return true;
}

bool ops_peek_token_text(void* stream, char* out_buf, size_t buf_size) {
    if (!out_buf || buf_size == 0) return false;
    std::string txt;
    if (!read_current_token_text(stream, txt, /*allow_refill=*/false)) return false;
    const size_t n = std::min(txt.size(), buf_size - 1);
    std::memcpy(out_buf, txt.data(), n);
    out_buf[n] = '\0';
    return true;
}

bool ops_read_ident(void* stream, const char* label, char* out_buf, size_t buf_size) {
    const uintptr_t fn_addr = pipeline_hook_state().read_ident_addr.load(std::memory_order_acquire);
    if (!fn_addr || !stream) return false;
    bindings::GameStdString want{};
    make_stack_game_string(want, label ? label : "identifier");
    void* res = reinterpret_cast<TokenReadIdentFn>(fn_addr)(stream, &want);
    if (!res) return false;
    if (out_buf && buf_size > 0) {
        // Token object layout: +0 vtable, +8 GameStdString
        const auto* gs = reinterpret_cast<const bindings::GameStdString*>(
            static_cast<const uint8_t*>(res) + 8);
        const std::string_view sv = gs->view();
        const size_t n = std::min(sv.size(), buf_size - 1);
        std::memcpy(out_buf, sv.data(), n);
        out_buf[n] = '\0';
    }
    return true;
}

bool ops_read_int(void* stream, const char* label, int32_t* out_val) {
    const uintptr_t fn_addr = pipeline_hook_state().read_int_addr.load(std::memory_order_acquire);
    if (!fn_addr || !stream) return false;
    bindings::GameStdString want{};
    make_stack_game_string(want, label ? label : "int");
    void* res = reinterpret_cast<TokenReadIntFn>(fn_addr)(stream, &want);
    if (!res) return false;
    // Token object layout: +0 vtable, +8 int32_t
    if (out_val) *out_val = read_at<int32_t>(res, 8);
    return true;
}

bool ops_read_float(void* stream, const char* label, float* out_val) {
    const uintptr_t fn_addr = pipeline_hook_state().read_float_addr.load(std::memory_order_acquire);
    if (!fn_addr || !stream) return false;
    bindings::GameStdString want{};
    make_stack_game_string(want, label ? label : "float");
    void* res = reinterpret_cast<TokenReadFloatFn>(fn_addr)(stream, &want);
    if (!res) return false;
    // Token object layout: +0 vtable, +8 float
    if (out_val) *out_val = read_at<float>(res, 8);
    return true;
}

bool ops_expect_descriptor(void* stream, uintptr_t desc_rva) {
    const uintptr_t base = pipeline_hook_state().image_base.load(std::memory_order_acquire);
    const uintptr_t fn_addr = pipeline_hook_state().expect_addr.load(std::memory_order_acquire);
    if (!base || !fn_addr || !stream) return false;
    reinterpret_cast<TokenExpectFn>(fn_addr)(reinterpret_cast<void*>(base + desc_rva), stream);
    return true;
}

bool ops_expect_lparen(void* stream) {
    return ops_expect_descriptor(stream, active_bindings().gameplay.descriptor_lparen_rva);
}
bool ops_expect_rparen(void* stream) {
    return ops_expect_descriptor(stream, active_bindings().gameplay.descriptor_rparen_rva);
}
bool ops_expect_comma(void* stream) {
    return ops_expect_descriptor(stream, active_bindings().gameplay.descriptor_comma_rva);
}
bool ops_expect_semicolon(void* stream) {
    return ops_expect_descriptor(stream, active_bindings().gameplay.descriptor_semicolon_rva);
}

const ArkTokenStreamOps kNativeTokenOps = {
    &ops_peek_token_text,
    &ops_read_ident,
    &ops_read_int,
    &ops_read_float,
    &ops_expect_lparen,
    &ops_expect_rparen,
    &ops_expect_comma,
    &ops_expect_semicolon
};

/* ---------- Static Detour Thunks (chained via NativeHookRegistry) ---------- */

void* hooked_parse_ast(void* tokens, uint32_t mode) {
    auto* svc = pipeline_hook_state().instance.load(std::memory_order_acquire);
    auto next = load_next<ParseAstFn>(pipeline_hook_state().next_parse_ast);
    if (!next) return nullptr;

    if (t_in_synthetic_aff_parse) {
        return next(tokens, mode);
    }

    const uint32_t eff_mode = (svc && svc->is_extended_ast_mode_active()) ? 1u : mode;
    ParseAstScope scope;
    void* root = next(tokens, eff_mode);
    if (svc && root && !scope.pending_groups.empty()) {
        for (const auto& [gidx, props] : scope.pending_groups) {
            svc->record_ast_group_props(root, gidx, props);
        }
    }
    return root;
}

void* hooked_aff_parse(const bindings::GameStdString* text, uint32_t mode) {
    auto next = load_next<AffParseFn>(pipeline_hook_state().next_aff_parse);
    if (!next) return nullptr;

    auto* svc = pipeline_hook_state().instance.load(std::memory_order_acquire);
    INotePipelinePort* notes = svc ? svc->note_pipeline() : nullptr;
    if (!t_in_synthetic_aff_parse && svc && text &&
        svc->sandbox_mode() == ARK_SANDBOX_OFFLINE &&
        (svc->has_aff_preprocessors() || (notes && notes->has_registered_aff_carriers()))) {
        const std::string_view aff_view = text->view();
        if (!aff_view.empty()) {
            std::string preprocessed_aff;
            const bool preprocessed =
                svc->has_aff_preprocessors() && svc->run_aff_preprocessors(aff_view, preprocessed_aff);
            const std::string_view working_view = preprocessed ? std::string_view(preprocessed_aff) : aff_view;

            std::string lowered_aff;
            PendingAffCarriers pending;
            std::string lower_err;
            bool lowered = false;
            if (notes && notes->has_registered_aff_carriers()) {
                if (!lower_custom_aff(*notes, working_view, lowered_aff, pending, lower_err)) {
                    svc->log(ARK_LOG_WARN, "Initial custom AFF lowering failed: " + lower_err);
                } else if (!pending.empty()) {
                    lowered = true;
                }
            }

            if (preprocessed || lowered) {
                const std::string& final_aff = lowered ? lowered_aff : preprocessed_aff;
                bindings::GameStdString lowered_gs{};
                const bool owned_gs = bindings::GameStdStringBridge::init_from_view(&lowered_gs, final_aff);
                if (!owned_gs) {
                    make_stack_game_string(lowered_gs, final_aff);
                }
                void* ast = nullptr;
                try {
                    ast = next(&lowered_gs, mode);
                } catch (const std::exception& e) {
                    svc->log(ARK_LOG_ERROR, std::string("Native AffParse threw after transform: ") + e.what());
                    if (owned_gs) bindings::GameStdStringBridge::destroy(&lowered_gs);
                    throw;
                } catch (...) {
                    svc->log(ARK_LOG_ERROR, "Native AffParse threw unknown exception after transform");
                    if (owned_gs) bindings::GameStdStringBridge::destroy(&lowered_gs);
                    throw;
                }
                if (owned_gs) bindings::GameStdStringBridge::destroy(&lowered_gs);
                if (ast) {
                    if (preprocessed) {
                        svc->latch_not_saved("chart_pipeline_aff_preprocess");
                    }
                    if (!pending.empty()) {
                        const size_t count = pending.size();
                        svc->record_ast_pending_carriers(ast, std::move(pending));
                        svc->latch_not_saved("chart_pipeline_custom_aff_carriers");
                        svc->log(ARK_LOG_INFO,
                                 "Lowered " + std::to_string(count) +
                                     " custom AFF carrier note(s) during initial chart parse");
                    }
                }
                return ast;
            }
        }
    }
    return next(text, mode);
}

uintptr_t hooked_ast_destroy(void* ast) {
    if (auto* svc = pipeline_hook_state().instance.load(std::memory_order_acquire)) {
        svc->on_ast_destroyed(ast);
    }
    auto next = load_next<DestroyFn>(pipeline_hook_state().next_ast_destroy);
    return next ? next(ast) : 0;
}

uintptr_t hooked_chart_destroy(void* chart) {
    if (auto* svc = pipeline_hook_state().instance.load(std::memory_order_acquire)) {
        svc->on_chart_destroyed(chart);
    }
    auto next = load_next<DestroyFn>(pipeline_hook_state().next_chart_destroy);
    return next ? next(chart) : 0;
}

RawVec24 hooked_parse_statement(void* stream, void* ast, uint32_t mode) {
    auto* svc = pipeline_hook_state().instance.load(std::memory_order_acquire);
    auto next = load_next<ParseStatementFn>(pipeline_hook_state().next_parse_statement);
    if (!t_in_synthetic_aff_parse && svc && stream && ParseAstScope::current && svc->has_any_directive()) {
        std::string kw;
        if (read_current_token_text(stream, kw, /*allow_refill=*/true) && svc->has_directive_keyword(kw)) {
            char ident_buf[128]{};
            ops_read_ident(stream, "identifier", ident_buf, sizeof(ident_buf));
            ops_expect_lparen(stream);
            std::vector<std::string> args;
            std::string peek;
            while (read_current_token_text(stream, peek, /*allow_refill=*/true) && args.size() < 32) {
                char arg_buf[128]{};
                if (!ops_read_ident(stream, "arg", arg_buf, sizeof(arg_buf))) break;
                args.emplace_back(arg_buf);
                // Peek next token: if not an ident (e.g., TRParen or TComma), check if comma vs rparen
                const uintptr_t base = pipeline_hook_state().image_base.load(std::memory_order_acquire);
                const uintptr_t tok_rva = svc->resolved_bindings().gameplay.token_global_rva;
                void* next_tok = base ? *reinterpret_cast<void**>(base + tok_rva) : nullptr;
                if (!next_tok) {
                    auto*** cursor = reinterpret_cast<void***>(stream);
                    if (cursor && *cursor) {
                        next_tok = *(*cursor)++;
                        if (base) *reinterpret_cast<void**>(base + tok_rva) = next_tok;
                    }
                }
                if (next_tok && rtti_name_of(next_tok).find("TCOMMA") != std::string::npos) {
                    ops_expect_comma(stream);
                } else {
                    break;
                }
            }
            ops_expect_rparen(stream);
            ops_expect_semicolon(stream);
            if (svc->dispatch_directive(ast, kw, args)) {
                return RawVec24{};
            }
        }
    }
    return next ? next(stream, ast, mode) : RawVec24{};
}

void* hooked_parse_note(void* stream) {
    auto* svc = pipeline_hook_state().instance.load(std::memory_order_acquire);
    if (!t_in_synthetic_aff_parse && svc && stream && ParseAstScope::current && svc->has_any_note_parser()) {
        std::string kw;
        if (read_current_token_text(stream, kw, /*allow_refill=*/false)) {
            if (void* custom_ast = svc->dispatch_note_parser(stream, kw, &kNativeTokenOps)) {
                return custom_ast;
            }
        }
    }
    auto next = load_next<ParseNoteFn>(pipeline_hook_state().next_parse_note);
    return next ? next(stream) : nullptr;
}

uintptr_t hooked_parse_group(void* tokens, void* ast_chart, int32_t allow) {
    auto* svc = pipeline_hook_state().instance.load(std::memory_order_acquire);
    auto next = load_next<ParseGroupFn>(pipeline_hook_state().next_parse_group);
    if (!next) return 0;
    if (t_in_synthetic_aff_parse || !svc || !ParseAstScope::current || !ast_chart) {
        return next(tokens, ast_chart, allow);
    }

    size_t cur_groups = 0;
    const auto gvec = read_at<RawPtrVec>(ast_chart, svc->resolved_bindings().gameplay.ast_timing_groups_vec_offset);
    (void)safe_ptr_vec_count(gvec, cur_groups);
    const int32_t group_idx = static_cast<int32_t>(cur_groups + 1);

    GroupCaptureScope capture(group_idx);
    const int32_t eff_allow = svc->is_extended_ast_mode_active() ? 1 : allow;
    const uintptr_t res = next(tokens, ast_chart, eff_allow);
    if (capture.captured) {
        ArkTimingGroupProps props = ChartCompilationService::parse_standard_timinggroup_attrs(capture.raw_attrs);
        svc->dispatch_timinggroup_attrs(ast_chart, group_idx, capture.raw_attrs, props);
        if (props.anglex_tenths != 0 || props.angley_tenths != 0 || props.has_trace_color != 0) {
            ParseAstScope::current->pending_groups.emplace_back(group_idx, props);
        }
    }
    return res;
}

RawVec24 hooked_string_split(const bindings::GameStdString* text, const bindings::GameStdString* delim) {
    if (GroupCaptureScope::current && text && delim && delim->view() == "_") {
        const std::string_view raw = text->view();
        GroupCaptureScope::current->raw_attrs.assign(raw.data(), raw.size());
        GroupCaptureScope::current->captured = true;
    }
    auto next = load_next<StringSplitFn>(pipeline_hook_state().next_string_split);
    return next ? next(text, delim) : RawVec24{};
}

void* hooked_logic_factory(void* logic_chart, void* ast_chart, uint32_t mode) {
    auto* svc = pipeline_hook_state().instance.load(std::memory_order_acquire);
    auto next = load_next<LogicFactoryFn>(pipeline_hook_state().next_logic_factory);
    if (!next) return nullptr;
    if (!svc || !logic_chart) return next(logic_chart, ast_chart, mode);

    // RAII rollback of AST notes vector in case any pre-build hook temporarily replaces AST notes
    const size_t ast_notes_off = svc->resolved_bindings().gameplay.ast_notes_vec_offset;
    RawPtrVec orig_ast_notes{};
    bool saved_ast_notes = false;
    if (ast_chart) {
        orig_ast_notes = read_at<RawPtrVec>(ast_chart, ast_notes_off);
        saved_ast_notes = true;
    }
    struct AstGuard {
        void* ast;
        size_t off;
        RawPtrVec orig;
        bool active;
        ~AstGuard() {
            if (active && ast) {
                write_at<RawPtrVec>(ast, off, orig);
            }
        }
    } guard{ast_chart, ast_notes_off, orig_ast_notes, saved_ast_notes};

    try {
        svc->dispatch_logic_pre_build(logic_chart, ast_chart, mode);
    } catch (const std::exception& e) {
        svc->log(ARK_LOG_ERROR, std::string("logic_pre_build threw: ") + e.what());
    } catch (...) {
        svc->log(ARK_LOG_ERROR, "logic_pre_build threw unknown exception");
    }

    void* result = nullptr;
    bool built_ok = false;
    try {
        result = build_with_authored_arctap_spans(*svc, logic_chart, ast_chart, mode, next);
        built_ok = true;
    } catch (const std::exception& e) {
        svc->log(ARK_LOG_ERROR, std::string("build_with_sky_ranges threw: ") + e.what());
    } catch (...) {
        svc->log(ARK_LOG_ERROR, "build_with_sky_ranges threw unknown exception");
    }
    if (!built_ok) {
        if (saved_ast_notes && ast_chart) {
            write_at<RawPtrVec>(ast_chart, ast_notes_off, orig_ast_notes);
        }
        result = next(logic_chart, ast_chart, mode);
    }

    try {
        svc->dispatch_logic_post_build(logic_chart, ast_chart, mode);
    } catch (const std::exception& e) {
        svc->log(ARK_LOG_ERROR, std::string("logic_post_build threw: ") + e.what());
    } catch (...) {
        svc->log(ARK_LOG_ERROR, "logic_post_build threw unknown exception");
    }
    return result;
}

void* hooked_get_or_create_arc_group(void* logic_chart, int32_t color, uint8_t mirror) {
    auto next = load_next<GetOrCreateArcGroupFn>(pipeline_hook_state().next_get_or_create_arc_group);
    if (!next) return nullptr;
    auto* svc = pipeline_hook_state().instance.load(std::memory_order_acquire);
    if (svc && logic_chart && svc->sandbox_mode() == ARK_SANDBOX_OFFLINE &&
        svc->active_extended_chart_rules().extended_arc_colors) {
        const bindings::LogicChartView chart_view(logic_chart, svc->resolved_bindings());
        const uint8_t orig_preserve = chart_view.preserve_extra_arc_color();
        const uint8_t has_mirror_map = chart_view.custom_mirror_map_flag();
        const uint8_t ext_rules = chart_view.sky_input_flip();
        if (orig_preserve == 0 && (has_mirror_map == 0 || ext_rules == 0)) {
            if (color >= 2) {
                svc->latch_not_saved("chart_pipeline_extended_arc_colors");
            }
            struct PreserveGuard {
                bindings::LogicChartView chart;
                uint8_t prev;
                ~PreserveGuard() {
                    chart.set_preserve_extra_arc_color(prev);
                }
            } guard{chart_view, orig_preserve};
            chart_view.set_preserve_extra_arc_color(1);
            return next(logic_chart, color, mirror);
        }
    }
    return next(logic_chart, color, mirror);
}

void* hooked_render_factory(void* scene, void* notes, void* scene2) {
    auto next = load_next<RenderFactoryFn>(pipeline_hook_state().next_render_factory);
    return next ? next(scene, notes, scene2) : nullptr;
}

uintptr_t hooked_render_arctap_ctor(void* render, void* logic_arctap, void* logic_chart,
                                    uint32_t mode, int32_t arctype, int32_t flag) {
    auto next = load_next<RenderArcTapFn>(pipeline_hook_state().next_render_arctap_ctor);
    auto* svc = pipeline_hook_state().instance.load(std::memory_order_acquire);
    if (svc) arctype = svc->note_arctap_visual_type(logic_arctap).value_or(arctype);
    const uintptr_t res = next ? next(render, logic_arctap, logic_chart, mode, arctype, flag) : 0;
    if (svc) {
        svc->on_render_arctap_built(render, logic_arctap, logic_chart);
    }
    return res;
}

uintptr_t hooked_arc_mesh_init(void* mesh, void* first, void* last, void* arc, void* chart,
                               char head, uintptr_t tail, int32_t mode) {
    auto next = load_next<ArcMeshInitFn>(pipeline_hook_state().next_arc_mesh_init);
    if (!next) return 0;

    auto* svc = pipeline_hook_state().instance.load(std::memory_order_acquire);
    const bool prev_has = t_has_active_trace_color;
    const ArkTimingGroupProps prev_props = t_active_trace_color_storage;

    bool apply = false;
    if (svc && arc) {
        if (auto props = svc->note_props_for(arc); props && props->has_trace_color) {
            const int32_t void_type = bindings::LogicArcNoteView(arc, svc->resolved_bindings()).void_type();
            if (void_type == 1 || props->override_solid_arc_color) {
                t_active_trace_color_storage = *props;
                t_active_trace_color = &t_active_trace_color_storage;
                t_has_active_trace_color = true;
                apply = true;
            }
        }
    }

    const uintptr_t res = next(mesh, first, last, arc, chart, head, tail, mode);
    if (apply) {
        t_has_active_trace_color = prev_has;
        t_active_trace_color_storage = prev_props;
        t_active_trace_color = prev_has ? &t_active_trace_color_storage : nullptr;
    }
    return res;
}

uintptr_t hooked_arc_material(char style, int32_t type, int32_t height, char head, char solid,
                              uint64_t top, uint32_t bottom) {
    if (t_has_active_trace_color && t_active_trace_color) {
        const uint32_t rgb = static_cast<uint32_t>(t_active_trace_color->trace_r) |
                             (static_cast<uint32_t>(t_active_trace_color->trace_g) << 8) |
                             (static_cast<uint32_t>(t_active_trace_color->trace_b) << 16);
        top = (top & ~uint64_t{0xFFFFFFu}) | rgb;
        bottom = (bottom & 0xFF000000u) | rgb;
    }
    auto next = load_next<ArcMaterialFn>(pipeline_hook_state().next_arc_material);
    return next ? next(style, type, height, head, solid, top, bottom) : 0;
}

void hooked_arctap_position(void* render, const float* pos, uintptr_t a2, uintptr_t a3) {
    auto next = load_next<ArcTapPosFn>(pipeline_hook_state().next_arctap_pos);
    if (next) next(render, pos, a2, a3);
    auto* svc = pipeline_hook_state().instance.load(std::memory_order_acquire);
    if (!svc || !render || !pos) return;

    const auto& b = svc->resolved_bindings();
    const bindings::RenderNoteView rview(render, b);
    void* logic_note = rview.logic_note();
    if (!logic_note) return;
    auto props = svc->note_props_for(logic_note);
    if (!props || (props->anglex_tenths == 0 && props->angley_tenths == 0)) return;

    const float z = static_cast<float>(bindings::LogicNoteView(logic_note, b).progress_z());
    constexpr double kDegTenthsToRad = 3.14159265358979323846 / 1800.0;
    const float rx = static_cast<float>(static_cast<double>(props->anglex_tenths) * kDegTenthsToRad);
    const float ry = static_cast<float>(static_cast<double>(props->angley_tenths) * kDegTenthsToRad);
    const float sx = std::sin(rx), cx = std::cos(rx), sy = std::sin(ry), cy = std::cos(ry);
    const float dx = sy * cx * z;
    const float dy = -sx * z;
    const float dz = (cy * cx - 1.0f) * z;

    const auto cur_pos = rview.position();
    const bindings::RawVec3 xyz{cur_pos.x + dx, cur_pos.y + dy, rview.position_z_field() + dz};
    if (!std::isfinite(xyz.x) || !std::isfinite(xyz.y) || !std::isfinite(xyz.z)) return;
    rview.set_position_3d(xyz);

    // Compensate vertical offset in floor shadow node so it stays grounded without accumulation
    const auto shadow = rview.arctap_ground_shadow();
    if (shadow) {
        const auto spos = shadow.position();
        shadow.set_position_3d(bindings::RawVec3{spos.x, spos.y - dy, shadow.position_z_field()});
    }
}

} // namespace

ArkTimingGroupProps ChartCompilationService::parse_standard_timinggroup_attrs(
    std::string_view raw_attrs) noexcept {
    ArkTimingGroupProps p{};
    bool have_x = false;
    bool have_y = false;
    bool have_col = false;
    for (size_t pos = 0; pos <= raw_attrs.size();) {
        size_t end = raw_attrs.find('_', pos);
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
        auto* svc = pipeline_hook_state().instance.load(std::memory_order_acquire);
        return svc && svc->is_installed();
    };
    const auto chart_pipeline_set_extended_ast_mode = [](const char* mod, bool enabled) -> bool {
        auto* svc = pipeline_hook_state().instance.load(std::memory_order_acquire);
        return svc && mod && svc->set_extended_ast_mode(mod, enabled);
    };
    const auto chart_pipeline_register_note_parser = [](const char* mod, const char* kw,
                                            ArkNativeNoteParserFn fn, void* ud) -> uint64_t {
        auto* svc = pipeline_hook_state().instance.load(std::memory_order_acquire);
        return (svc && mod && kw) ? svc->register_native_note_parser(mod, kw, fn, ud) : 0;
    };
    const auto chart_pipeline_register_directive = [](const char* mod, const char* kw,
                                          ArkNativeDirectiveFn fn, void* ud) -> uint64_t {
        auto* svc = pipeline_hook_state().instance.load(std::memory_order_acquire);
        return (svc && mod && kw) ? svc->register_native_directive(mod, kw, fn, ud) : 0;
    };
    const auto chart_pipeline_register_timinggroup_hook = [](const char* mod,
                                                 ArkTimingGroupAttrFn fn, void* ud) -> uint64_t {
        auto* svc = pipeline_hook_state().instance.load(std::memory_order_acquire);
        return (svc && mod) ? svc->register_native_timinggroup_hook(mod, fn, ud) : 0;
    };
    const auto chart_pipeline_register_logic_pre_build = [](const char* mod, int32_t prio,
                                                ArkLogicPreBuildFn fn, void* ud) -> uint64_t {
        auto* svc = pipeline_hook_state().instance.load(std::memory_order_acquire);
        return (svc && mod) ? svc->register_native_logic_pre_build(mod, prio, fn, ud) : 0;
    };
    const auto chart_pipeline_register_logic_post_build = [](const char* mod, int32_t prio,
                                                 ArkLogicPostBuildFn fn, void* ud) -> uint64_t {
        auto* svc = pipeline_hook_state().instance.load(std::memory_order_acquire);
        return (svc && mod) ? svc->register_native_logic_post_build(mod, prio, fn, ud) : 0;
    };
    const auto chart_pipeline_register_ast_destroy = [](const char* mod,
                                            ArkChartLifetimeFn fn, void* ud) -> uint64_t {
        auto* svc = pipeline_hook_state().instance.load(std::memory_order_acquire);
        return (svc && mod) ? svc->register_native_ast_destroy(mod, fn, ud) : 0;
    };
    const auto chart_pipeline_register_chart_destroy = [](const char* mod,
                                              ArkChartLifetimeFn fn, void* ud) -> uint64_t {
        auto* svc = pipeline_hook_state().instance.load(std::memory_order_acquire);
        return (svc && mod) ? svc->register_native_chart_destroy(mod, fn, ud) : 0;
    };
    const auto chart_pipeline_register_render_arctap_hook = [](const char* mod,
                                                   ArkRenderArcTapBuiltFn fn, void* ud) -> uint64_t {
        auto* svc = pipeline_hook_state().instance.load(std::memory_order_acquire);
        return (svc && mod) ? svc->register_native_render_arctap_hook(mod, fn, ud) : 0;
    };
    const auto chart_pipeline_register_note_opacity_hook = [](const char* mod,
                                                  ArkNoteOpacityFn fn, void* ud) -> uint64_t {
        auto* svc = pipeline_hook_state().instance.load(std::memory_order_acquire);
        return (svc && mod) ? svc->register_native_note_opacity_hook(mod, fn, ud) : 0;
    };
    const auto chart_pipeline_unregister_callback = [](const char* mod, uint64_t h) -> bool {
        auto* svc = pipeline_hook_state().instance.load(std::memory_order_acquire);
        return svc && mod && svc->unregister_callback(mod, h);
    };
    const auto chart_pipeline_unregister_mod = [](const char* mod) {
        if (auto* svc = pipeline_hook_state().instance.load(std::memory_order_acquire); svc && mod) {
            svc->unregister_mod(mod);
        }
    };
    const auto chart_pipeline_set_ast_flag = [](void* ast, const char* key, bool v) -> bool {
        auto* svc = pipeline_hook_state().instance.load(std::memory_order_acquire);
        return svc && key && svc->set_ast_flag(ast, key, v);
    };
    const auto chart_pipeline_get_chart_flag = [](void* chart, const char* key) -> bool {
        auto* svc = pipeline_hook_state().instance.load(std::memory_order_acquire);
        return svc && key && svc->get_chart_flag(chart, key);
    };
    const auto chart_pipeline_set_note_props = [](void* chart, void* note, const ArkTimingGroupProps* props) -> bool {
        auto* svc = pipeline_hook_state().instance.load(std::memory_order_acquire);
        return svc && props && svc->set_note_props(chart, note, *props);
    };
    const auto chart_pipeline_set_note_maya_hidden = [](void* chart, void* note, bool hidden) -> bool {
        auto* svc = pipeline_hook_state().instance.load(std::memory_order_acquire);
        return svc && svc->set_note_maya_hidden(chart, note, hidden);
    };
    const auto chart_pipeline_set_note_arctap_scale_x = [](void* chart, void* note, float scale_x) -> bool {
        auto* svc = pipeline_hook_state().instance.load(std::memory_order_acquire);
        return svc && svc->set_note_arctap_scale_x(chart, note, scale_x);
    };
    const auto chart_pipeline_inject_timing_events = [](void* chart, const ArkTimingInjectionEvent* ev, size_t n) -> bool {
        auto* svc = pipeline_hook_state().instance.load(std::memory_order_acquire);
        return svc && svc->inject_timing_events(chart, ev, n);
    };
    const auto chart_pipeline_resolve_note_position = [](void* num, bool mirror, float* x, float* y, float* lane) -> bool {
        auto* svc = pipeline_hook_state().instance.load(std::memory_order_acquire);
        return svc && svc->resolve_note_position(num, mirror, x, y, lane);
    };
    const auto chart_pipeline_parse_synthetic_aff = [](const char* aff, uint32_t mode) -> void* {
        auto* svc = pipeline_hook_state().instance.load(std::memory_order_acquire);
        return svc ? svc->parse_synthetic_aff(aff, mode) : nullptr;
    };
    const auto chart_pipeline_destroy_synthetic_ast = [](void* ast) {
        if (auto* svc = pipeline_hook_state().instance.load(std::memory_order_acquire)) {
            svc->destroy_synthetic_ast(ast);
        }
    };
    const auto chart_pipeline_register_aff_preprocessor = [](const char* mod, int32_t priority,
                                                             ArkAffPreprocessFn fn, void* ud) -> uint64_t {
        auto* svc = pipeline_hook_state().instance.load(std::memory_order_acquire);
        return (svc && mod) ? svc->register_native_aff_preprocessor(mod, priority, fn, ud) : 0;
    };
    const auto chart_pipeline_register_sky_ranges = [](const char* mod,
                                                       ArkSkyRangesFn fn, void* ud) -> uint64_t {
        auto* svc = pipeline_hook_state().instance.load(std::memory_order_acquire);
        return (svc && mod) ? svc->register_native_sky_ranges(mod, fn, ud) : 0;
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
        chart_pipeline_register_sky_ranges);
}

bool ChartCompilationService::export_to_mod_bus(core::ModBus& mod_bus) {
    pipeline_hook_state().instance.store(this, std::memory_order_release);
    if (mod_bus_ == &mod_bus) return true;
    mod_bus_ = &mod_bus;
    return idl::export_api(*mod_bus_, exported_api_);
}

bool ChartCompilationService::install(const core::IBinaryImage& image,
                                      core::NativeHookRegistry& registry,
                                      core::ModBus* mod_bus) {
    if (installed_) return true;

    bindings_.set_from_image(image);
    using S = bindings::ChartCompilationSignatures;
    core::SignatureResolver sig(image);
    host_base_ = image.base_address();
    host_op_new_ = reinterpret_cast<void* (*)(size_t)>(image.find_exported_symbol("_Znwm"));
    auto resolve_opt = [&](const core::VerifiedEntry& e) -> uintptr_t {
        auto hit = sig.verify_entry(e);
        return hit ? *hit : 0;
    };

    aff_parse_addr_           = resolve_opt(S::kAffParse);
    ast_destroy_addr_         = resolve_opt(S::kAstDestroy);
    token_read_int_addr_      = resolve_opt(S::kTokenReadInt);
    token_read_float_addr_    = resolve_opt(S::kTokenReadFloat);
    token_read_ident_addr_    = resolve_opt(S::kTokenReadIdent);
    token_expect_addr_        = resolve_opt(S::kTokenExpect);
    timing_ctor_addr_         = resolve_opt(S::kTimingEventCtor);
    timing_init_addr_         = resolve_opt(S::kTimingEventInit);
    timing_push_addr_         = resolve_opt(S::kTimingVecPush);
    ref_autorelease_addr_     = resolve_opt(S::kRefAutorelease);
    note_pos_resolve_addr_    = resolve_opt(S::kNotePosResolve);
    const auto prof = image.binding_profile();
    auto resolve_gate_patch = [&](const core::VerifiedEntry& e,
                                  std::string_view patch_key,
                                  uintptr_t& out_addr) -> std::optional<core::CodeWordChange> {
        out_addr = 0;
        const auto* patch = prof ? prof->find_code_patch(patch_key) : nullptr;
        if (patch && !patch->disabled && patch->sites.size() == 1u) {
            const auto& site = patch->sites.front();
            const auto* symbol = prof->find_symbol(e.name);
            uint32_t expected_word = 0;
            if (symbol && !symbol->disabled && site.symbol == e.name && site.word_offset == 0u) {
                std::memcpy(&expected_word, symbol->expected_bytes.data(), sizeof(expected_word));
                if (expected_word == site.expected_word) {
                    out_addr = resolve_opt(e);
                    if (out_addr) return core::CodeWordChange{out_addr, site.expected_word, site.replacement_word};
                }
            }
        }
        log(ARK_LOG_WARN, std::string("Unavailable code patch for active profile: ") + std::string(patch_key));
        return std::nullopt;
    };

    authored_arctap_gate_patch_ = resolve_gate_patch(
        S::kAuthoredArcTapGate, "ChartCompile.authored_arctap_gate", authored_arctap_gate_);
    scene_control_gate_patch_ = resolve_gate_patch(
        S::kSceneControlGate, "ChartCompile.scenecontrol_gate", scene_control_gate_);
    camera_control_gate_patch_ = resolve_gate_patch(
        S::kCameraControlGate, "ChartCompile.camera_control_gate", camera_control_gate_);

    auto& st = pipeline_hook_state();
    st.instance.store(this, std::memory_order_release);
    st.image_base.store(host_base_, std::memory_order_release);
    st.read_ident_addr.store(token_read_ident_addr_, std::memory_order_release);
    st.read_int_addr.store(token_read_int_addr_, std::memory_order_release);
    st.read_float_addr.store(token_read_float_addr_, std::memory_order_release);
    st.expect_addr.store(token_expect_addr_, std::memory_order_release);

    if (mod_bus) {
        (void)export_to_mod_bus(*mod_bus);
    }

    if (!registry.is_inline_hooking_available()) {
        return false;
    }

    registry_ = &registry;
    constexpr std::string_view kOwner = "ark:chart_pipeline";
    constexpr int32_t kPrio = 500;

    auto chain = [&](const core::VerifiedEntry& entry, void* detour,
                     std::atomic<void* const*>& next_out) -> bool {
        ArkHookResult res{};
        if (!registry.hook_inline_verified(kOwner, entry, detour, kPrio, &res)) {
            return false;
        }
        next_out.store(res.next_fn_slot, std::memory_order_release);
        hook_handles_.push_back(res.handle);
        return true;
    };

    const bool h_parse_ast = chain(S::kParseAst, reinterpret_cast<void*>(&hooked_parse_ast), st.next_parse_ast);
    const bool h_aff_parse = chain(S::kAffParse, reinterpret_cast<void*>(&hooked_aff_parse), st.next_aff_parse);
    const bool h_ast_del   = chain(S::kAstDestroy, reinterpret_cast<void*>(&hooked_ast_destroy), st.next_ast_destroy);
    const bool h_cht_del   = chain(S::kChartDestroy, reinterpret_cast<void*>(&hooked_chart_destroy), st.next_chart_destroy);
    const bool h_stmt      = chain(S::kParseStatement, reinterpret_cast<void*>(&hooked_parse_statement), st.next_parse_statement);
    const bool h_note      = chain(S::kParseNote, reinterpret_cast<void*>(&hooked_parse_note), st.next_parse_note);
    parser_stage_hooked_   = h_parse_ast && h_aff_parse && h_ast_del && h_cht_del && h_stmt && h_note;

    const bool h_group     = chain(S::kParseGroup, reinterpret_cast<void*>(&hooked_parse_group), st.next_parse_group);
    const bool h_split     = chain(S::kStringSplit, reinterpret_cast<void*>(&hooked_string_split), st.next_string_split);
    timinggroup_stage_hooked_ = h_group && h_split && h_parse_ast;

    logic_stage_hooked_    = chain(S::kLogicFactory, reinterpret_cast<void*>(&hooked_logic_factory), st.next_logic_factory);
    arc_group_hooked_      = chain(S::kGetOrCreateArcGroup, reinterpret_cast<void*>(&hooked_get_or_create_arc_group),
                                   st.next_get_or_create_arc_group);

    const bool h_rfac      = chain(S::kRenderFactory, reinterpret_cast<void*>(&hooked_render_factory), st.next_render_factory);
    const bool h_atctor    = chain(S::kRenderArcTapCtor, reinterpret_cast<void*>(&hooked_render_arctap_ctor), st.next_render_arctap_ctor);
    const bool h_mesh      = chain(S::kArcMeshInit, reinterpret_cast<void*>(&hooked_arc_mesh_init), st.next_arc_mesh_init);
    const bool h_mat       = chain(S::kArcMaterial, reinterpret_cast<void*>(&hooked_arc_material), st.next_arc_material);
    const bool h_atpos     = chain(S::kArcTapPosition, reinterpret_cast<void*>(&hooked_arctap_position), st.next_arctap_pos);
    render_stage_hooked_   = h_rfac && h_atctor && h_mesh && h_mat && h_atpos;

    installed_ = parser_stage_hooked_ || timinggroup_stage_hooked_ ||
                 logic_stage_hooked_ || render_stage_hooked_;

    log(ARK_LOG_INFO,
        "Installed M5.1 native chart pipeline hooks: parser=" +
            std::string(parser_stage_hooked_ ? "1" : "0") +
            " timinggroup=" + (timinggroup_stage_hooked_ ? "1" : "0") +
            " logic=" + (logic_stage_hooked_ ? "1" : "0") +
            " render=" + (render_stage_hooked_ ? "1" : "0") +
            " total_hooks=" + std::to_string(hook_handles_.size()));
    return installed_;
}

void ChartCompilationService::uninstall() {
    if (mod_bus_) {
        idl::unexport_api(*mod_bus_, exported_api_);
        mod_bus_ = nullptr;
    }
    if (registry_) {
        for (uint64_t h : hook_handles_) {
            registry_->unhook(h);
        }
        hook_handles_.clear();
        registry_ = nullptr;
    }
    installed_ = false;
    parser_stage_hooked_ = false;
    timinggroup_stage_hooked_ = false;
    logic_stage_hooked_ = false;
    render_stage_hooked_ = false;
    arc_group_hooked_ = false;
    authored_arctap_gate_ = 0;
    scene_control_gate_ = 0;
    camera_control_gate_ = 0;
    authored_arctap_gate_patch_.reset();
    scene_control_gate_patch_.reset();
    camera_control_gate_patch_.reset();
    {
        std::lock_guard lock(mutex_);
        ast_pending_carriers_.clear();
        saved_opacity_baselines_.clear();
    }

    auto& st = pipeline_hook_state();
    st.instance.store(nullptr, std::memory_order_release);
    st.image_base.store(0, std::memory_order_release);
    st.next_parse_ast.store(nullptr, std::memory_order_release);
    st.next_aff_parse.store(nullptr, std::memory_order_release);
    st.next_ast_destroy.store(nullptr, std::memory_order_release);
    st.next_chart_destroy.store(nullptr, std::memory_order_release);
    st.next_parse_statement.store(nullptr, std::memory_order_release);
    st.next_parse_note.store(nullptr, std::memory_order_release);
    st.next_parse_group.store(nullptr, std::memory_order_release);
    st.next_string_split.store(nullptr, std::memory_order_release);
    st.next_logic_factory.store(nullptr, std::memory_order_release);
    st.next_get_or_create_arc_group.store(nullptr, std::memory_order_release);
    st.next_render_factory.store(nullptr, std::memory_order_release);
    st.next_render_arctap_ctor.store(nullptr, std::memory_order_release);
    st.next_arc_mesh_init.store(nullptr, std::memory_order_release);
    st.next_arc_material.store(nullptr, std::memory_order_release);
    st.next_arctap_pos.store(nullptr, std::memory_order_release);
}

ChartCompilationStatus ChartCompilationService::status() const {
    std::lock_guard lock(mutex_);
    ChartCompilationStatus s{};
    s.installed = installed_;
    s.parser_stage_hooked = parser_stage_hooked_;
    s.timinggroup_stage_hooked = timinggroup_stage_hooked_;
    s.logic_stage_hooked = logic_stage_hooked_;
    s.render_stage_hooked = render_stage_hooked_;
    s.extended_ast_mode_active = !extended_ast_requesters_.empty();
    s.arc_group_hooked = arc_group_hooked_;
    s.registered_directives = directives_.size();
    s.registered_note_parsers = note_parsers_.size();
    s.registered_timinggroup_hooks = timinggroup_hooks_.size();
    s.registered_logic_hooks = logic_pre_hooks_.size() + logic_post_hooks_.size();
    s.registered_opacity_hooks = opacity_hooks_.size();
    s.registered_aff_preprocessors = aff_preprocess_hooks_.size();
    return s;
}

bool ChartCompilationService::set_extended_ast_mode(std::string_view mod_id, bool enabled) {
    if (mod_id.empty()) return false;
    std::lock_guard lock(mutex_);
    if (enabled) extended_ast_requesters_.emplace(mod_id);
    else extended_ast_requesters_.erase(std::string(mod_id));
    return true;
}

bool ChartCompilationService::is_extended_ast_mode_active() const {
    std::lock_guard lock(mutex_);
    return !extended_ast_requesters_.empty();
}

bool ChartCompilationService::set_authored_arctap_spans(std::string_view mod_id, bool enabled) {
    if (mod_id.empty() || (enabled && (!authored_arctap_gate_ || !logic_stage_hooked_ || !render_stage_hooked_))) {
        return false;
    }
    std::lock_guard lock(mutex_);
    if (enabled) authored_arctap_requesters_.emplace(mod_id);
    else authored_arctap_requesters_.erase(std::string(mod_id));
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
    if (mod_id.empty()) return false;
    std::lock_guard lock(mutex_);
    if ((cfg.all_scenecontrol && !scene_control_gate_patch_) ||
        (cfg.all_camera && !camera_control_gate_patch_)) {
        return false;
    }
    if (!cfg.any()) {
        extended_rules_requesters_.erase(std::string(mod_id));
    } else {
        extended_rules_requesters_[std::string(mod_id)] = cfg;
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
                                                                   void* user_data) {
    if (mod_id.empty() || !fn) return 0;
    std::lock_guard lock(mutex_);
    const uint64_t h = next_handle_++;
    logic_post_hooks_.push_back({h, std::string(mod_id), priority, fn, user_data, {}});
    std::stable_sort(logic_post_hooks_.begin(), logic_post_hooks_.end(),
                     [](const LogicPostEntry& a, const LogicPostEntry& b) { return a.priority > b.priority; });
    return h;
}

uint64_t ChartCompilationService::register_native_ast_destroy(std::string_view mod_id,
                                                              ArkChartLifetimeFn fn,
                                                              void* user_data) {
    if (mod_id.empty() || !fn) return 0;
    std::lock_guard lock(mutex_);
    const uint64_t h = next_handle_++;
    ast_destroy_hooks_.push_back({h, std::string(mod_id), fn, user_data});
    return h;
}

uint64_t ChartCompilationService::register_native_chart_destroy(std::string_view mod_id,
                                                                ArkChartLifetimeFn fn,
                                                                void* user_data) {
    if (mod_id.empty() || !fn) return 0;
    std::lock_guard lock(mutex_);
    const uint64_t h = next_handle_++;
    chart_destroy_hooks_.push_back({h, std::string(mod_id), fn, user_data});
    return h;
}

uint64_t ChartCompilationService::register_native_render_arctap_hook(std::string_view mod_id,
                                                                     ArkRenderArcTapBuiltFn fn,
                                                                     void* user_data) {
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
    if (mod_id.empty() || !fn) return 0;
    std::lock_guard lock(mutex_);
    const uint64_t h = next_handle_++;
    opacity_hooks_.push_back({h, std::string(mod_id), fn, user_data});
    has_render_note_effects_.store(true, std::memory_order_release);
    return h;
}

uint64_t ChartCompilationService::register_native_aff_preprocessor(std::string_view mod_id,
                                                                   int32_t priority,
                                                                   ArkAffPreprocessFn fn,
                                                                   void* user_data) {
    if (mod_id.empty() || !fn) return 0;
    return register_aff_preprocess(mod_id, priority, [fn, user_data](std::string_view input) -> std::optional<std::string> {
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
        if (fn(input.data(), input.size(), writer, &ctx, user_data) && wrote) {
            return out;
        }
        return std::nullopt;
    });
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
    if (mod_id.empty() || keyword.empty() || !fn) return 0;
    std::lock_guard lock(mutex_);
    const uint64_t h = next_handle_++;
    directives_.push_back({h, std::string(mod_id), std::string(keyword), nullptr, nullptr, std::move(fn)});
    has_directives_.store(true, std::memory_order_release);
    return h;
}

uint64_t ChartCompilationService::register_lua_timinggroup_hook(std::string_view mod_id,
                                                                LuaTimingGroupFn fn) {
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
    if (mod_id.empty() || !fn) return 0;
    std::lock_guard lock(mutex_);
    const uint64_t h = next_handle_++;
    logic_post_hooks_.push_back({h, std::string(mod_id), priority, nullptr, nullptr, std::move(fn)});
    std::stable_sort(logic_post_hooks_.begin(), logic_post_hooks_.end(),
                     [](const LogicPostEntry& a, const LogicPostEntry& b) { return a.priority > b.priority; });
    return h;
}

uint64_t ChartCompilationService::register_sky_ranges(std::string_view mod_id, ChartSkyRangesFn fn) {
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
        if (isolator_ && !isolator_->allows_playfield_mutation(entry.owner_mod_id)) continue;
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

bool ChartCompilationService::run_aff_preprocessors(std::string_view input,
                                                    std::string& out_transformed) const {
    if (sandbox_mode() != ARK_SANDBOX_OFFLINE || input.empty() || !has_aff_preprocessors()) return false;
    std::vector<AffPreprocessEntry> snapshot;
    {
        std::lock_guard lock(mutex_);
        snapshot = aff_preprocess_hooks_;
    }
    if (snapshot.empty()) return false;

    std::string current;
    bool modified = false;
    for (const auto& entry : snapshot) {
        if (!entry.fn) continue;
        if (isolator_ && !isolator_->allows_playfield_mutation(entry.owner_mod_id)) continue;
        const std::string_view view = modified ? std::string_view(current) : input;
        auto res = entry.fn(view);
        if (res && !res->empty() && *res != view) {
            current = std::move(*res);
            modified = true;
        }
    }
    if (modified) {
        if (isolator_) isolator_->latch_chart_not_saved("chart_pipeline_aff_preprocess");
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
            return e.handle == handle && (mod_id.empty() || e.owner_mod_id == mod_id);
        });
        return vec.size() != before;
    };
    const bool erased =
        erase_from(note_parsers_) || erase_from(directives_) || erase_from(timinggroup_hooks_) ||
        erase_from(logic_pre_hooks_) || erase_from(logic_post_hooks_) || erase_from(sky_ranges_hooks_) ||
        erase_from(aff_preprocess_hooks_) || erase_from(ast_destroy_hooks_) ||
        erase_from(chart_destroy_hooks_) || erase_from(render_arctap_hooks_) || erase_from(opacity_hooks_);
    has_note_parsers_.store(!note_parsers_.empty(), std::memory_order_release);
    has_directives_.store(!directives_.empty(), std::memory_order_release);
    has_aff_preprocessors_.store(!aff_preprocess_hooks_.empty(), std::memory_order_release);
    has_timinggroup_hooks_.store(!timinggroup_hooks_.empty(), std::memory_order_release);
    has_render_arctap_hooks_.store(!render_arctap_hooks_.empty(), std::memory_order_release);
    has_render_note_effects_.store(
        !note_lower_hidden_rules_.empty() || !opacity_hooks_.empty() || !saved_opacity_baselines_.empty(),
        std::memory_order_release);
    return erased;
}

size_t ChartCompilationService::unregister_mod(std::string_view mod_id) {
    if (mod_id.empty()) return 0;
    std::lock_guard lock(mutex_);
    size_t removed = 0;
    removed += extended_ast_requesters_.erase(std::string(mod_id));
    removed += authored_arctap_requesters_.erase(std::string(mod_id));
    removed += extended_rules_requesters_.erase(std::string(mod_id));
    auto erase_mod = [&](auto& vec) {
        const size_t before = vec.size();
        std::erase_if(vec, [&](const auto& e) { return e.owner_mod_id == mod_id; });
        removed += (before - vec.size());
    };
    erase_mod(note_parsers_);
    erase_mod(directives_);
    erase_mod(timinggroup_hooks_);
    erase_mod(logic_pre_hooks_);
    erase_mod(logic_post_hooks_);
    erase_mod(sky_ranges_hooks_);
    erase_mod(aff_preprocess_hooks_);
    erase_mod(ast_destroy_hooks_);
    erase_mod(chart_destroy_hooks_);
    erase_mod(render_arctap_hooks_);
    erase_mod(opacity_hooks_);
    has_note_parsers_.store(!note_parsers_.empty(), std::memory_order_release);
    has_directives_.store(!directives_.empty(), std::memory_order_release);
    has_aff_preprocessors_.store(!aff_preprocess_hooks_.empty(), std::memory_order_release);
    has_timinggroup_hooks_.store(!timinggroup_hooks_.empty(), std::memory_order_release);
    has_render_arctap_hooks_.store(!render_arctap_hooks_.empty(), std::memory_order_release);
    has_render_note_effects_.store(
        !note_lower_hidden_rules_.empty() || !opacity_hooks_.empty() || !saved_opacity_baselines_.empty(),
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

bool ChartCompilationService::inject_timing_events(void* logic_chart,
                                                   const ArkTimingInjectionEvent* events,
                                                   size_t count) {
    if (sandbox_mode_.load(std::memory_order_acquire) != ARK_SANDBOX_OFFLINE) return false;
    if (!logic_chart || !events || count == 0) return false;
    if (!host_base_ || !timing_ctor_addr_ || !timing_init_addr_ ||
        !timing_push_addr_ || !ref_autorelease_addr_) {
        return false;
    }

    const auto& b = bindings_.get();
    const bindings::LogicChartView chart_view(logic_chart, b);
    const auto groups = read_at<RawPtrVec>(logic_chart, b.gameplay.logic_chart_timing_vecs_begin_offset);
    size_t group_count = 0;
    if (!safe_ptr_vec_count(groups, group_count) || group_count == 0) return false;

    if (isolator_) {
        isolator_->latch_chart_not_saved("chart_pipeline_timing_inject");
    }

    // Preserve each group's native tail boundary (`max_note_ms + 1,000,000`, set at LogicChart::build 0xECB084).
    // Writing 0x7FFFFFFF here causes LogicChart::buildBeatLines (0x11E65C8) to generate ~1.43M beatlines and OOM.
    const int32_t raw_max_note_ms = chart_view.max_note_ms();
    const int32_t default_tail_end_ms =
        (raw_max_note_ms >= 0 && raw_max_note_ms < 0x3F000000) ? (raw_max_note_ms + 1000000) : 1000000;
    std::unordered_map<int32_t, int32_t> saved_tail_end_ms;
    std::unordered_set<int32_t> touched_groups;

    for (size_t i = 0; i < count; ++i) {
        const auto& ev = events[i];
        if (ev.timing_group < 0 || static_cast<size_t>(ev.timing_group) >= group_count) continue;
        // Reject malformed timing events that would divide by zero or create infinite beatlines.
        if (!std::isfinite(ev.raw_bpm) || ev.raw_bpm == 0.0f ||
            !std::isfinite(ev.beats_per_bar) || ev.beats_per_bar <= 0.0f ||
            !std::isfinite(ev.scroll_speed) ||
            ev.time_ms == INT32_MIN || ev.time_ms > 0x3F000000) {
            continue;
        }
        void* group_vec = groups.begin[ev.timing_group];
        if (!group_vec) continue;

        if (saved_tail_end_ms.find(ev.timing_group) == saved_tail_end_ms.end()) {
            int32_t tail_end = default_tail_end_ms;
            const auto existing_tv = read_at<RawPtrVec>(group_vec, 0);
            size_t existing_count = 0;
            if (safe_ptr_vec_count(existing_tv, existing_count) && existing_count > 0 &&
                existing_tv.begin[existing_count - 1]) {
                const int32_t orig_end =
                    bindings::LogicTimingEventView(existing_tv.begin[existing_count - 1], b).end_ms();
                if (orig_end > 0 && orig_end < 0x40000000) {
                    tail_end = orig_end;
                }
            }
            saved_tail_end_ms.emplace(ev.timing_group, tail_end);
        }

        void* timing = host_op_new_ ? host_op_new_(48) : ::operator new(48);
        std::memset(timing, 0, 48);
        reinterpret_cast<TimingCtorFn>(timing_ctor_addr_)(timing);
        const uintptr_t vt = host_base_ + b.gameplay.timing_event_vtable_rva;
        write_at<uintptr_t>(timing, 0, vt);

        const bool ok = reinterpret_cast<TimingInitFn>(timing_init_addr_)(
            timing, ev.time_ms, ev.raw_bpm, ev.beats_per_bar, ev.scroll_speed);
        if (!ok) {
            using DtorFn = void (*)(void*);
            const auto* vtbl = read_at<const uintptr_t*>(timing, 0);
            if (vtbl) reinterpret_cast<DtorFn>(vtbl[1])(timing);
            continue;
        }
        reinterpret_cast<RefAutoreleaseFn>(ref_autorelease_addr_)(timing);
        reinterpret_cast<TimingPushFn>(timing_push_addr_)(group_vec, timing);
        touched_groups.insert(ev.timing_group);
    }

    if (touched_groups.empty()) return false;

    // Sort timing events and recompute end boundaries + note timing pointers for each touched group
    const auto all_notes = read_at<RawPtrVec>(logic_chart, b.gameplay.logic_chart_all_notes_begin_offset);
    size_t note_count = 0;
    const bool have_notes = safe_ptr_vec_count(all_notes, note_count);

    for (int32_t gidx : touched_groups) {
        void* group_vec = groups.begin[gidx];
        auto tv = read_at<RawPtrVec>(group_vec, 0);
        size_t tcount = 0;
        if (!safe_ptr_vec_count(tv, tcount) || tcount == 0) continue;

        std::stable_sort(tv.begin, tv.end, [&b](void* a, void* b_ev) {
            return bindings::LogicTimingEventView(a, b).start_ms() <
                   bindings::LogicTimingEventView(b_ev, b).start_ms();
        });
        const int32_t preserved_tail = saved_tail_end_ms.count(gidx) ? saved_tail_end_ms[gidx] : default_tail_end_ms;
        for (size_t i = 0; i < tcount; ++i) {
            int32_t next_start = preserved_tail;
            if (i + 1 < tcount) {
                next_start = bindings::LogicTimingEventView(tv.begin[i + 1], b).start_ms();
            } else {
                const int32_t last_start = bindings::LogicTimingEventView(tv.begin[i], b).start_ms();
                const int32_t min_tail = (last_start < 0x3F000000) ? (last_start + 10000) : last_start;
                next_start = std::max(preserved_tail, min_tail);
            }
            bindings::LogicTimingEventView(tv.begin[i], b).set_end_ms(next_start);
        }

        if (!have_notes) continue;
        auto assign_note = [&](void* note) {
            if (!note) return;
            const bindings::LogicNoteView nview(note, b);
            if (nview.timing_group_idx() != gidx) return;
            const int32_t note_t = nview.start_time_ms();
            void* active = tv.begin[0];
            for (size_t i = 0; i < tcount; ++i) {
                if (bindings::LogicTimingEventView(tv.begin[i], b).start_ms() <= note_t) {
                    active = tv.begin[i];
                } else {
                    break;
                }
            }
            nview.set_timing_event(active);
        };

        for (size_t i = 0; i < note_count; ++i) {
            void* note = all_notes.begin[i];
            assign_note(note);
            if (note && rtti_name_of(note) == "12LogicArcNote") {
                const auto taps = read_at<RawPtrVec>(note, b.gameplay.logic_arc_arctaps_begin_offset);
                size_t tap_count = 0;
                if (safe_ptr_vec_count(taps, tap_count)) {
                    for (size_t j = 0; j < tap_count; ++j) assign_note(taps.begin[j]);
                }
            }
        }
    }
    return true;
}

bool ChartCompilationService::resolve_note_position(void* ast_lane_num, bool mirror,
                                                    float* out_x, float* out_y, float* out_lane) const {
    if (!ast_lane_num || !note_pos_resolve_addr_) return false;
    void* info = reinterpret_cast<NotePosResolveFn>(note_pos_resolve_addr_)(ast_lane_num, mirror ? 1 : 0);
    if (!info) return false;
    const bindings::NotePositionView pos(info, bindings_.get());
    if (out_x) *out_x = pos.x();
    if (out_y) *out_y = pos.y();
    if (out_lane) *out_lane = pos.lane();
    return true;
}

void* ChartCompilationService::parse_synthetic_aff(const char* aff_text, uint32_t parse_mode) const {
    auto fn = load_next<AffParseFn>(pipeline_hook_state().next_aff_parse);
    if (!fn && aff_parse_addr_) fn = reinterpret_cast<AffParseFn>(aff_parse_addr_);
    if (!aff_text || !fn) return nullptr;
    bindings::GameStdString input{};
    make_stack_game_string(input, aff_text);

    // Save/clear/restore the host parser's global lookahead token slot so any
    // leftover token from an outer parse cannot corrupt synthetic AFF parsing.
    void** tok_global = host_base_
        ? reinterpret_cast<void**>(host_base_ + bindings_.get().gameplay.token_global_rva)
        : nullptr;
    void* saved_tok = tok_global ? *tok_global : nullptr;
    if (tok_global) *tok_global = nullptr;

    const bool prev = t_in_synthetic_aff_parse;
    t_in_synthetic_aff_parse = true;
    struct SyntheticGuard {
        bool prev_val;
        void** tok_slot;
        void* tok_val;
        ~SyntheticGuard() {
            t_in_synthetic_aff_parse = prev_val;
            if (tok_slot) *tok_slot = tok_val;
        }
    } guard{prev, tok_global, saved_tok};

    try {
        return fn(&input, parse_mode);
    } catch (const std::exception& e) {
        log(ARK_LOG_ERROR, std::string("parse_synthetic_aff threw: ") + e.what());
        return nullptr;
    } catch (...) {
        log(ARK_LOG_ERROR, "parse_synthetic_aff threw unknown exception");
        return nullptr;
    }
}

void ChartCompilationService::destroy_synthetic_ast(void* ast_chart) const {
    auto fn = load_next<DestroyFn>(pipeline_hook_state().next_ast_destroy);
    if (!fn && ast_destroy_addr_) fn = reinterpret_cast<DestroyFn>(ast_destroy_addr_);
    if (!ast_chart || !fn) return;
    fn(ast_chart);
    if (auto del = bindings::GameStdStringBridge::bound_delete_fn()) {
        del(ast_chart);
    } else {
        ::operator delete(ast_chart);
    }
}

bool ChartCompilationService::has_directive_keyword(std::string_view keyword) const {
    std::lock_guard lock(mutex_);
    return std::any_of(directives_.begin(), directives_.end(),
                       [&](const DirectiveEntry& d) { return d.keyword == keyword; });
}

bool ChartCompilationService::dispatch_directive(void* ast_chart,
                                                 std::string_view keyword,
                                                 const std::vector<std::string>& args) {
    std::vector<DirectiveEntry> snap;
    {
        std::lock_guard lock(mutex_);
        for (const auto& d : directives_) {
            if (d.keyword == keyword) snap.push_back(d);
        }
    }
    if (snap.empty()) return false;

    std::vector<const char*> c_args;
    c_args.reserve(args.size());
    for (const auto& a : args) c_args.push_back(a.c_str());
    std::string kw_str(keyword);

    bool consumed = false;
    for (const auto& d : snap) {
        if (d.native_fn) {
            if (d.native_fn(ast_chart, kw_str.c_str(),
                            c_args.empty() ? nullptr : c_args.data(),
                            c_args.size(), d.user_data)) {
                consumed = true;
            }
        } else if (d.lua_fn) {
            std::unordered_map<std::string, bool> out_flags;
            d.lua_fn(reinterpret_cast<uintptr_t>(ast_chart), keyword, args, out_flags);
            if (ast_chart && !out_flags.empty()) {
                std::lock_guard lock(mutex_);
                for (const auto& [fk, fv] : out_flags) {
                    ast_flags_[ast_chart][fk] = fv;
                }
            }
            consumed = true;
        }
    }
    return consumed;
}

void* ChartCompilationService::dispatch_note_parser(void* token_stream,
                                                    std::string_view keyword,
                                                    const ArkTokenStreamOps* ops) {
    std::vector<NoteParserEntry> snap;
    {
        std::lock_guard lock(mutex_);
        for (const auto& p : note_parsers_) {
            if (p.keyword == keyword) snap.push_back(p);
        }
    }
    if (snap.empty()) return nullptr;
    std::string kw_str(keyword);
    for (const auto& p : snap) {
        if (p.fn) {
            if (void* ast_note = p.fn(token_stream, kw_str.c_str(), ops, p.user_data)) {
                return ast_note;
            }
        }
    }
    return nullptr;
}

void ChartCompilationService::dispatch_timinggroup_attrs(void* ast_chart,
                                                         int32_t group_index,
                                                         std::string_view raw_attrs,
                                                         ArkTimingGroupProps& io_props) {
    if (!has_timinggroup_hooks_.load(std::memory_order_acquire)) return;
    std::vector<TimingGroupHookEntry> snap;
    {
        std::lock_guard lock(mutex_);
        snap = timinggroup_hooks_;
    }
    if (snap.empty()) return;
    std::string raw_str(raw_attrs);
    for (const auto& h : snap) {
        if (h.native_fn) {
            h.native_fn(ast_chart, group_index, raw_str.c_str(), &io_props, h.user_data);
        } else if (h.lua_fn) {
            h.lua_fn(group_index, raw_attrs, io_props);
        }
    }
}

void ChartCompilationService::record_ast_group_props(void* ast_chart,
                                                     int32_t group_index,
                                                     const ArkTimingGroupProps& props) {
    if (!ast_chart) return;
    std::lock_guard lock(mutex_);
    if (ast_group_props_.size() >= 64 && ast_group_props_.find(ast_chart) == ast_group_props_.end()) {
        ast_group_props_.erase(ast_group_props_.begin());
    }
    ast_group_props_[ast_chart][group_index] = props;
}

void ChartCompilationService::record_ast_pending_carriers(void* ast_chart, PendingAffCarriers pending) {
    if (!ast_chart || pending.empty()) return;
    std::lock_guard lock(mutex_);
    if (ast_pending_carriers_.size() >= 64 &&
        ast_pending_carriers_.find(ast_chart) == ast_pending_carriers_.end()) {
        ast_pending_carriers_.erase(ast_pending_carriers_.begin());
    }
    ast_pending_carriers_[ast_chart] = std::move(pending);
}

void ChartCompilationService::dispatch_logic_pre_build(void* logic_chart,
                                                       void* ast_chart,
                                                       uint32_t parse_mode) {
    if (auto* notes = note_pipeline()) {
        notes->forget_chart(logic_chart);
    }
    std::vector<LogicPreEntry> snap;
    {
        std::lock_guard lock(mutex_);
        forget_chart_locked(logic_chart);
        snap = logic_pre_hooks_;
    }
    if (isolator_ && isolator_->is_playfield_controlled()) snap.clear();
    if (!snap.empty() && isolator_) {
        isolator_->latch_chart_not_saved("chart_pipeline_pre_build");
    }
    for (const auto& h : snap) {
        if (h.fn) h.fn(logic_chart, ast_chart, parse_mode, h.user_data);
    }
}

void ChartCompilationService::dispatch_logic_post_build(void* logic_chart,
                                                        void* ast_chart,
                                                        uint32_t parse_mode) {
    // 1. Propagate AST-scoped flags, TimingGroup properties & lowered custom AFF carriers
    std::unordered_map<std::string, bool> copied_flags;
    std::unordered_map<int32_t, ArkTimingGroupProps> copied_groups;
    std::optional<PendingAffCarriers> pending_carriers;
    std::vector<LogicPostEntry> snap;
    {
        std::lock_guard lock(mutex_);
        if (ast_chart) {
            if (auto it = ast_flags_.find(ast_chart); it != ast_flags_.end()) {
                copied_flags = it->second;
                chart_flags_[logic_chart] = copied_flags;
            }
            if (auto it = ast_group_props_.find(ast_chart); it != ast_group_props_.end()) {
                copied_groups = it->second;
            }
            if (auto it = ast_pending_carriers_.find(ast_chart); it != ast_pending_carriers_.end()) {
                pending_carriers = it->second;
            }
        }
        snap = logic_post_hooks_;
    }
    if (isolator_ && isolator_->is_playfield_controlled()) snap.clear();

    const auto& b = bindings_.get();
    const bindings::LogicChartView chart_view(logic_chart, b);

    if (pending_carriers && !pending_carriers->empty()) {
        if (auto* notes = note_pipeline()) {
            const auto vts = notes->vtables();
            const auto classify = [vts](const void* note) -> std::optional<StockNoteKind> {
                if (!note) return std::nullopt;
                if (vts.logic_tap || vts.logic_hold || vts.logic_arc || vts.logic_arctap) {
                    const uintptr_t vt = read_at<uintptr_t>(note, 0);
                    if (vt == vts.logic_tap)    return StockNoteKind::Tap;
                    if (vt == vts.logic_hold)   return StockNoteKind::Hold;
                    if (vt == vts.logic_arc)    return StockNoteKind::Arc;
                    if (vt == vts.logic_arctap) return StockNoteKind::ArcTap;
                    return std::nullopt;
                }
                const std::string name = rtti_name_of(note);
                if (name == "12LogicTapNote")    return StockNoteKind::Tap;
                if (name == "13LogicHoldNote")   return StockNoteKind::Hold;
                if (name == "12LogicArcNote")    return StockNoteKind::Arc;
                if (name == "15LogicArcTapNote") return StockNoteKind::ArcTap;
                return std::nullopt;
            };
            const bool is_mirror = chart_view.is_mirror();
            std::string match_err;
            if (!match_pending_carriers_in_logic_chart(
                    logic_chart, is_mirror, *pending_carriers, classify, &match_err, &b)) {
                log(ARK_LOG_WARN, "Custom AFF carrier matching warning: " + match_err);
            }
            const size_t attached = attach_matched_carriers(*notes, logic_chart, *pending_carriers, classify, &b);
            if (attached > 0) {
                latch_not_saved("chart_pipeline_custom_aff_carriers");
                log(ARK_LOG_INFO,
                    "Attached " + std::to_string(attached) +
                        " custom AFF carrier note(s) to initial LogicChart");
            }
        }
    }

    const auto all_notes = read_at<RawPtrVec>(logic_chart, b.gameplay.logic_chart_all_notes_begin_offset);
    size_t note_count = 0;
    const bool have_notes = safe_ptr_vec_count(all_notes, note_count);

    if (have_notes && !copied_groups.empty()) {
        std::lock_guard lock(mutex_);
        auto& owned = chart_owned_notes_[logic_chart];
        for (size_t i = 0; i < note_count; ++i) {
            void* note = all_notes.begin[i];
            if (!note) continue;
            const int32_t gidx = bindings::LogicNoteView(note, b).timing_group_idx();
            auto git = copied_groups.find(gidx);
            if (git == copied_groups.end()) continue;
            owned.push_back(note);
            note_props_[note] = git->second;
            if (rtti_name_of(note) == "12LogicArcNote") {
                const auto taps = read_at<RawPtrVec>(note, b.gameplay.logic_arc_arctaps_begin_offset);
                size_t tap_count = 0;
                if (safe_ptr_vec_count(taps, tap_count)) {
                    for (size_t j = 0; j < tap_count; ++j) {
                        if (taps.begin[j]) {
                            owned.push_back(taps.begin[j]);
                            note_props_[taps.begin[j]] = git->second;
                        }
                    }
                }
            }
        }
        has_note_props_.store(!note_props_.empty(), std::memory_order_release);
    }

    // 2. Dispatch native & Lua post-build hooks
    LuaChartBuildSummary summary{};
    bool built_summary = false;
    auto ensure_summary = [&]() {
        if (built_summary) return;
        built_summary = true;
        summary.logic_chart_token = reinterpret_cast<uintptr_t>(logic_chart);
        summary.ast_chart_token = reinterpret_cast<uintptr_t>(ast_chart);
        if (const auto* gs = chart_view.song_id_ptr()) {
            const std::string_view sv = gs->view();
            if (sv.size() <= 128) summary.song_id.assign(sv.data(), sv.size());
        }
        summary.mirror = chart_view.is_mirror();
        summary.scroll_factor = chart_view.scroll_factor();
        summary.note_count = have_notes ? note_count : 0;
        summary.flags = copied_flags;
        const auto groups = read_at<RawPtrVec>(logic_chart, b.gameplay.logic_chart_timing_vecs_begin_offset);
        size_t group_count = 0;
        if (safe_ptr_vec_count(groups, group_count) && group_count > 0 && groups.begin[0]) {
            const auto timing = read_at<RawPtrVec>(groups.begin[0], 0);
            size_t count = 0;
            if (safe_ptr_vec_count(timing, count)) {
                for (size_t i = 0; i < count; ++i) {
                    const void* event = timing.begin[i];
                    if (!event) continue;
                    const bindings::LogicTimingEventView ev_view(event, b);
                    ArkTimingInjectionEvent entry{};
                    entry.time_ms = ev_view.start_ms();
                    entry.raw_bpm = ev_view.raw_bpm();
                    entry.beats_per_bar = ev_view.beats();
                    summary.base_timing.push_back(entry);
                }
            }
        }
        if (have_notes) {
            int32_t max_t = 0;
            for (size_t i = 0; i < note_count; ++i) {
                void* n = all_notes.begin[i];
                if (!n) continue;
                const bindings::LogicNoteView nview(n, b);
                const auto start = nview.start_time_ms();
                const auto end = nview.end_time_ms();
                max_t = std::max({max_t, start, end});
                if (rtti_name_of(n) == "12LogicArcNote") summary.arcs.push_back({start, end});
            }
            summary.duration_ms = max_t;
        }
    };

    for (const auto& h : snap) {
        if (h.native_fn) {
            h.native_fn(logic_chart, ast_chart, parse_mode, h.user_data);
        } else if (h.lua_fn) {
            ensure_summary();
            LuaChartBuildMutations mut{};
            h.lua_fn(summary, mut);
            if (mut.mark_not_saved || !mut.timing_events.empty() || mut.enable_lower_hidden) {
                log(ARK_LOG_INFO,
                    "Lua post-build applied: song='" + summary.song_id +
                        "' notes=" + std::to_string(summary.note_count) +
                        " timing_events=" + std::to_string(mut.timing_events.size()) +
                        " lower_hidden=" + std::string(mut.enable_lower_hidden ? "1" : "0"));
            }
            if (mut.mark_not_saved && isolator_) {
                isolator_->latch_chart_not_saved("chart_pipeline_lua_post_build");
            }
            if (!mut.timing_events.empty()) {
                (void)inject_timing_events(logic_chart, mut.timing_events.data(), mut.timing_events.size());
            }
            if (mut.enable_lower_hidden && have_notes &&
                sandbox_mode_.load(std::memory_order_acquire) == ARK_SANDBOX_OFFLINE) {
                if (isolator_) isolator_->latch_chart_not_saved("chart_pipeline_lower_hidden");
                ChartLowerHiddenRule rule{true, mut.lower_hidden_start_z, mut.lower_hidden_end_z, mut.lower_hidden_arc_floor};
                std::lock_guard lock(mutex_);
                auto& owned = chart_owned_notes_[logic_chart];
                for (size_t i = 0; i < note_count; ++i) {
                    void* note = all_notes.begin[i];
                    if (!note) continue;
                    const int32_t start = bindings::LogicNoteView(note, b).start_time_ms();
                    if (mut.lower_hidden_ranges && std::none_of(
                            mut.lower_hidden_ranges->begin(), mut.lower_hidden_ranges->end(),
                            [start](const ChartTimeRange& range) {
                                return start >= range.start_ms && start <= range.end_ms;
                            })) continue;
                    owned.push_back(note);
                    note_lower_hidden_rules_[note] = rule;
                    if (rtti_name_of(note) == "12LogicArcNote") {
                        const auto taps = read_at<RawPtrVec>(note, b.gameplay.logic_arc_arctaps_begin_offset);
                        size_t tap_count = 0;
                        if (safe_ptr_vec_count(taps, tap_count)) {
                            for (size_t j = 0; j < tap_count; ++j) {
                                if (taps.begin[j]) {
                                    owned.push_back(taps.begin[j]);
                                    note_maya_hidden_[taps.begin[j]] = true;
                                }
                            }
                        }
                    }
                }
                has_render_note_effects_.store(
                    !note_lower_hidden_rules_.empty() || !opacity_hooks_.empty() || !saved_opacity_baselines_.empty(),
                    std::memory_order_release);
                has_maya_hidden_.store(!note_maya_hidden_.empty(), std::memory_order_release);
            }
            if ((mut.widen_color3_arctaps || !mut.maya_groups.empty()) && have_notes &&
                sandbox_mode_.load(std::memory_order_acquire) == ARK_SANDBOX_OFFLINE) {
                bool changed = false;
                const float c3_sx = std::clamp(mut.color3_arctap_scale_x, 0.25f, 8.0f);
                {
                    std::lock_guard lock(mutex_);
                    for (size_t i = 0; i < note_count; ++i) {
                        void* note = all_notes.begin[i];
                        if (!note || rtti_name_of(note) != "12LogicArcNote") continue;
                        const bindings::LogicArcNoteView aview(note, b);
                        const int32_t gidx = aview.timing_group_idx();
                        const int32_t color = aview.color();
                        const bool is_maya_grp = mut.maya_groups.contains(gidx);
                        const bool is_c3 = mut.widen_color3_arctaps && color == 3;
                        if (!is_maya_grp && !is_c3) continue;
                        const auto taps = read_at<RawPtrVec>(note, b.gameplay.logic_arc_arctaps_begin_offset);
                        size_t tap_count = 0;
                        if (!safe_ptr_vec_count(taps, tap_count)) continue;
                        for (size_t j = 0; j < tap_count; ++j) {
                            void* tap = taps.begin[j];
                            if (!tap) continue;
                            chart_owned_notes_[logic_chart].push_back(tap);
                            if (is_maya_grp) note_maya_hidden_[tap] = true;
                            if (is_c3) note_arctap_scale_x_[tap] = c3_sx;
                            changed = true;
                        }
                    }
                    has_maya_hidden_.store(!note_maya_hidden_.empty(), std::memory_order_release);
                    has_arctap_scale_x_.store(!note_arctap_scale_x_.empty(), std::memory_order_release);
                }
                if (changed && isolator_) isolator_->latch_chart_not_saved("chart_pipeline_ext_notes");
            }
            if (mut.enable_extended_arc_rules &&
                sandbox_mode_.load(std::memory_order_acquire) == ARK_SANDBOX_OFFLINE) {
                chart_view.set_sky_input_flip(1);
                if (isolator_) isolator_->latch_chart_not_saved("chart_pipeline_extended_arc_rules");
            }
        }
    }

    if (sandbox_mode_.load(std::memory_order_acquire) == ARK_SANDBOX_OFFLINE &&
        active_extended_chart_rules().extended_arc_rules) {
        if (chart_view.sky_input_flip() == 0) {
            chart_view.set_sky_input_flip(1);
            if (isolator_) isolator_->latch_chart_not_saved("chart_pipeline_extended_arc_rules");
        }
    }
}

void ChartCompilationService::forget_chart_locked(void* logic_chart) {
    chart_flags_.erase(logic_chart);
    auto it = chart_owned_notes_.find(logic_chart);
    if (it != chart_owned_notes_.end()) {
        for (void* n : it->second) {
            note_props_.erase(n);
            note_maya_hidden_.erase(n);
            note_arctap_scale_x_.erase(n);
            authored_arctap_widths_.erase(n);
            note_arctap_visual_types_.erase(n);
            note_lower_hidden_rules_.erase(n);
        }
        chart_owned_notes_.erase(it);
    }
    saved_opacity_baselines_.clear();
    has_note_props_.store(!note_props_.empty(), std::memory_order_release);
    has_maya_hidden_.store(!note_maya_hidden_.empty(), std::memory_order_release);
    has_arctap_scale_x_.store(!note_arctap_scale_x_.empty(), std::memory_order_release);
    has_authored_arctap_widths_.store(!authored_arctap_widths_.empty(), std::memory_order_release);
    has_arctap_visual_types_.store(!note_arctap_visual_types_.empty(), std::memory_order_release);
    has_render_note_effects_.store(
        !note_lower_hidden_rules_.empty() || !opacity_hooks_.empty() || !saved_opacity_baselines_.empty(),
        std::memory_order_release);
}

void ChartCompilationService::apply_node_opacity_tracked(void* node,
                                                         float factor,
                                                         bool control_visibility,
                                                         const bindings::ResolvedBindings& b) {
    if (!node) return;
    const bindings::CocosNodeView nview(node, b);
    const uint8_t cur_op = nview.get_opacity();
    const bool cur_vis = nview.visible();

    if (factor >= 0.999f) {
        std::optional<SavedOpacityState> saved;
        {
            std::lock_guard lock(mutex_);
            if (auto it = saved_opacity_baselines_.find(node); it != saved_opacity_baselines_.end()) {
                saved = it->second;
                saved_opacity_baselines_.erase(it);
            }
        }
        if (saved) {
            if (cur_op == saved->last_written_opacity) {
                nview.set_opacity(saved->original_opacity);
            }
            if (control_visibility && cur_vis == saved->last_written_visible) {
                nview.set_visible(saved->original_visible);
            }
        }
        return;
    }

    SavedOpacityState st{};
    {
        std::lock_guard lock(mutex_);
        if (saved_opacity_baselines_.size() > 16384u) {
            saved_opacity_baselines_.clear();
        }
        auto it = saved_opacity_baselines_.find(node);
        if (it == saved_opacity_baselines_.end()) {
            st.original_opacity = cur_op;
            st.original_visible = cur_vis;
        } else {
            st = it->second;
            if (cur_op != st.last_written_opacity) st.original_opacity = cur_op;
            if (control_visibility && cur_vis != st.last_written_visible) st.original_visible = cur_vis;
        }
        const float scaled = std::clamp(static_cast<float>(st.original_opacity) * factor, 0.0f, 255.0f);
        const auto next_op = static_cast<uint8_t>(std::lround(scaled));
        const bool next_vis = control_visibility ? (st.original_visible && next_op > 1u) : cur_vis;
        st.last_written_opacity = next_op;
        st.last_written_visible = next_vis;
        saved_opacity_baselines_[node] = st;
    }

    nview.set_opacity(st.last_written_opacity);
    if (control_visibility) {
        nview.set_visible(st.last_written_visible);
    }
}

void ChartCompilationService::on_ast_destroyed(void* ast_chart) {
    std::vector<LifetimeEntry> snap;
    {
        std::lock_guard lock(mutex_);
        ast_flags_.erase(ast_chart);
        ast_group_props_.erase(ast_chart);
        ast_pending_carriers_.erase(ast_chart);
        snap = ast_destroy_hooks_;
    }
    for (const auto& h : snap) {
        if (h.fn) h.fn(ast_chart, h.user_data);
    }
}

void ChartCompilationService::on_chart_destroyed(void* logic_chart) {
    if (auto* notes = note_pipeline()) {
        notes->forget_chart(logic_chart);
    }
    std::vector<LifetimeEntry> snap;
    {
        std::lock_guard lock(mutex_);
        forget_chart_locked(logic_chart);
        snap = chart_destroy_hooks_;
    }
    for (const auto& h : snap) {
        if (h.fn) h.fn(logic_chart, h.user_data);
    }
}

void ChartCompilationService::on_render_arctap_built(void* render_arctap,
                                                     void* logic_arctap,
                                                     void* logic_chart) {
    if (!render_arctap || !logic_arctap) return;
    const bool any_visual =
        has_maya_hidden_.load(std::memory_order_acquire) ||
        has_authored_arctap_widths_.load(std::memory_order_acquire) ||
        has_arctap_scale_x_.load(std::memory_order_acquire);
    const bool any_hooks = has_render_arctap_hooks_.load(std::memory_order_acquire);
    if (!any_visual && !any_hooks) return;

    if (any_visual) {
        const auto& b = bindings_.get();
        const bindings::RenderNoteView rview(render_arctap, b);
        if (is_note_maya_hidden(logic_arctap)) {
            rview.set_arctap_maya_hidden(1);
        }
        auto scale_x = authored_arctap_width(logic_arctap);
        if (!scale_x) scale_x = note_arctap_scale_x(logic_arctap);
        if (scale_x) {
            const auto model = rview.arctap_model();
            if (model) {
                model.set_scale_x(*scale_x);
            }
        }
    }

    if (!any_hooks) return;
    std::vector<RenderArcTapEntry> snap;
    {
        std::lock_guard lock(mutex_);
        snap = render_arctap_hooks_;
    }
    for (const auto& h : snap) {
        if (h.fn) h.fn(render_arctap, logic_arctap, logic_chart, h.user_data);
    }
}

std::optional<ArkTimingGroupProps> ChartCompilationService::note_props_for(void* logic_note) const {
    if (!logic_note || !has_note_props_.load(std::memory_order_acquire)) return std::nullopt;
    std::lock_guard lock(mutex_);
    auto it = note_props_.find(logic_note);
    if (it == note_props_.end()) return std::nullopt;
    return it->second;
}

bool ChartCompilationService::is_note_maya_hidden(void* logic_note) const {
    if (!logic_note || !has_maya_hidden_.load(std::memory_order_acquire)) return false;
    std::lock_guard lock(mutex_);
    auto it = note_maya_hidden_.find(logic_note);
    return it != note_maya_hidden_.end() && it->second;
}

std::optional<float> ChartCompilationService::note_arctap_scale_x(void* logic_arctap) const {
    if (!logic_arctap || !has_arctap_scale_x_.load(std::memory_order_acquire)) return std::nullopt;
    std::lock_guard lock(mutex_);
    auto it = note_arctap_scale_x_.find(logic_arctap);
    if (it == note_arctap_scale_x_.end()) return std::nullopt;
    return it->second;
}

void ChartCompilationService::set_note_arctap_visual_type(void* logic_chart, void* logic_arctap, int32_t type) {
    std::lock_guard lock(mutex_);
    chart_owned_notes_[logic_chart].push_back(logic_arctap);
    note_arctap_visual_types_[logic_arctap] = type;
    has_arctap_visual_types_.store(true, std::memory_order_release);
}

std::optional<int32_t> ChartCompilationService::note_arctap_visual_type(void* logic_arctap) const {
    if (!logic_arctap || !has_arctap_visual_types_.load(std::memory_order_acquire)) return std::nullopt;
    std::lock_guard lock(mutex_);
    const auto it = note_arctap_visual_types_.find(logic_arctap);
    return it == note_arctap_visual_types_.end() ? std::nullopt : std::optional{it->second};
}

void ChartCompilationService::apply_render_note_effects(void* render_note,
                                                        void* logic_note,
                                                        uint8_t note_kind) {
    if (!render_note || !logic_note || !has_render_note_effects_.load(std::memory_order_acquire)) return;

    ChartLowerHiddenRule rule{};
    std::vector<OpacityHookEntry> snap;
    bool has_saved = false;
    {
        std::lock_guard lock(mutex_);
        if (auto it = note_lower_hidden_rules_.find(logic_note); it != note_lower_hidden_rules_.end()) {
            rule = it->second;
        }
        snap = opacity_hooks_;
        has_saved = !saved_opacity_baselines_.empty();
    }
    if (!rule.enabled && snap.empty()) return;

    const auto& b = bindings_.get();
    const int32_t progress_z = bindings::LogicNoteView(logic_note, b).progress_z();

    float factor = 1.0f;
    if (rule.enabled && rule.end_z != rule.start_z) {
        const float floor_v = (note_kind == 2) ? rule.arc_floor : 0.0f;
        const float t = std::clamp(
            static_cast<float>((static_cast<double>(progress_z) - rule.start_z) /
                               (static_cast<double>(rule.end_z) - rule.start_z)),
            0.0f, 1.0f);
        factor *= std::max(std::clamp(floor_v, 0.0f, 1.0f), t);
    }
    for (const auto& h : snap) {
        if (h.fn) {
            const float f = h.fn(logic_note, progress_z, note_kind, h.user_data);
            if (std::isfinite(f)) factor *= std::clamp(f, 0.0f, 1.0f);
        }
    }
    if (factor >= 0.999f && !has_saved) return;
    if (note_kind == 2) {
        // Solid Arc (voidType == 0): apply tracked opacity/visibility across mesh children + head/cap
        if (bindings::LogicArcNoteView(logic_note, b).void_type() != 0) return;
        const bindings::RenderNoteView rview(render_note, b);
        const bool hide_when_zero = (factor <= 0.01f || factor >= 0.999f);
        if (const auto mesh = rview.arc_mesh_child()) {
            const auto* children = static_cast<const RawPtrVec*>(mesh.get_children_vector());
            size_t child_count = 0;
            if (children && safe_ptr_vec_count(*children, child_count)) {
                for (size_t i = 0; i < child_count; ++i) {
                    apply_node_opacity_tracked(children->begin[i], factor, hide_when_zero, b);
                }
            }
        }
        if (const auto head = rview.arc_head_node()) {
            apply_node_opacity_tracked(head.raw(), factor, hide_when_zero, b);
        }
        if (const auto cap = rview.arc_cap_sprite()) {
            apply_node_opacity_tracked(cap.raw(), factor, hide_when_zero, b);
        }
        return;
    }

    if (note_kind == 3) {
        // ArcTap: fade/hide both root node, 3D model, and floor shadow with clean baseline restore
        const bindings::RenderNoteView rview(render_note, b);
        apply_node_opacity_tracked(render_note, factor, true, b);
        if (const auto model = rview.arctap_model()) {
            apply_node_opacity_tracked(model.raw(), factor, true, b);
        }
        if (const auto shadow = rview.arctap_ground_shadow()) {
            apply_node_opacity_tracked(shadow.raw(), (factor <= 0.05f) ? 0.0f : 1.0f, true, b);
        }
        return;
    }

    apply_node_opacity_tracked(render_note, factor, false, b);
}

} // namespace ark::runtime
