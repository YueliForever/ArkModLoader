#include "script_host/lua_vm_core.hpp"

#include "ark/core/trace_marker.hpp"

#include "script_host/bindings/lua_bind_common.hpp"
#include "script_host/lua_script_host.hpp"

#include <algorithm>
#include <cstdlib>

extern "C" {
#include "lauxlib.h"
#include "lua.h"
#include "lualib.h"
}

namespace ark::runtime {

namespace {

int kHostRegistryKey = 0;
constexpr int kMaxInstructionsPerCall = 500000;
constexpr int kDebugWatchdogStep = 2000;

void lua_instruction_watchdog(lua_State* L, lua_Debug* /*ar*/) {
    luaL_error(L, "ArkModLoader watchdog: script exceeded instruction budget");
}

void lua_debug_and_watchdog_hook(lua_State* L, lua_Debug* ar) {
    if (!ar) return;
    auto* host = lua_bind::get_host(L);
    if (!host) return;
    if (ar->event == LUA_HOOKCOUNT) {
        if (host->consume_debug_watchdog_budget(kDebugWatchdogStep) <= 0) {
            luaL_error(L, "ArkModLoader watchdog: script exceeded instruction budget");
        }
        return;
    }
    if (ar->event == LUA_HOOKLINE) {
        host->handle_debug_line_hook(L, ar);
    }
}

void push_shallow_table_copy(lua_State* L, int src_idx) {
    const int src = lua_absindex(L, src_idx);
    lua_newtable(L);
    const int dst = lua_gettop(L);
    lua_pushnil(L);
    while (lua_next(L, src) != 0) {
        lua_pushvalue(L, -2);
        lua_insert(L, -2);
        lua_rawset(L, dst);
    }
}

} // namespace

namespace lua_bind {

LuaScriptHost* get_host(lua_State* L) {
    lua_rawgetp(L, LUA_REGISTRYINDEX, &kHostRegistryKey);
    auto* host = static_cast<LuaScriptHost*>(lua_touserdata(L, -1));
    lua_pop(L, 1);
    return host;
}

} // namespace lua_bind

LuaVmCore::LuaVmCore(size_t max_memory_bytes) {
    alloc_state_.limit_bytes.store(max_memory_bytes, std::memory_order_relaxed);
}

LuaVmCore::~LuaVmCore() {
    std::lock_guard lock(mutex_);
    close_vm_locked();
}

void* LuaVmCore::bounded_alloc(void* ud, void* ptr, size_t osize, size_t nsize) {
    auto* st = static_cast<AllocatorState*>(ud);
    const size_t old_bytes = ptr ? osize : 0;

    if (nsize == 0) {
        if (ptr) {
            std::free(ptr);
            const size_t prev = st->used_bytes.fetch_sub(old_bytes, std::memory_order_relaxed);
            if (prev < old_bytes) st->used_bytes.store(0, std::memory_order_relaxed);
            st->total_freed_bytes.fetch_add(old_bytes, std::memory_order_relaxed);
        }
        return nullptr;
    }

    const size_t limit = st->limit_bytes.load(std::memory_order_relaxed);
    if (nsize > old_bytes) {
        const size_t delta = nsize - old_bytes;
        const size_t cur = st->used_bytes.load(std::memory_order_relaxed);
        if (limit > 0 && (delta > limit || cur > limit - delta)) {
            return nullptr;
        }
    }

    void* next = std::realloc(ptr, nsize);
    if (!next) return nullptr;

    if (nsize >= old_bytes) {
        const size_t delta = nsize - old_bytes;
        const size_t after = st->used_bytes.fetch_add(delta, std::memory_order_relaxed) + delta;
        st->total_alloc_bytes.fetch_add(delta, std::memory_order_relaxed);
        size_t peak = st->peak_bytes.load(std::memory_order_relaxed);
        while (after > peak && !st->peak_bytes.compare_exchange_weak(peak, after, std::memory_order_relaxed)) {}
    } else {
        const size_t delta = old_bytes - nsize;
        const size_t prev = st->used_bytes.fetch_sub(delta, std::memory_order_relaxed);
        if (prev < delta) st->used_bytes.store(0, std::memory_order_relaxed);
        st->total_freed_bytes.fetch_add(delta, std::memory_order_relaxed);
    }
    return next;
}

lua_State* LuaVmCore::open_vm_locked(LuaScriptHost* host_ptr,
                                     const char* const* locked_meta_names,
                                     size_t locked_meta_count,
                                     LuaCFunction mod_identity_gc) {
    alloc_state_.used_bytes.store(0, std::memory_order_relaxed);
    alloc_state_.peak_bytes.store(0, std::memory_order_relaxed);
    alloc_state_.total_alloc_bytes.store(0, std::memory_order_relaxed);
    alloc_state_.total_freed_bytes.store(0, std::memory_order_relaxed);

    L_ = lua_newstate(&LuaVmCore::bounded_alloc, &alloc_state_);
    if (!L_) return nullptr;
    vm_token_ = std::make_shared<bool>(true);

    static constexpr luaL_Reg kSafeLibs[] = {
        {LUA_GNAME, luaopen_base},
        {LUA_COLIBNAME, luaopen_coroutine},
        {LUA_TABLIBNAME, luaopen_table},
        {LUA_STRLIBNAME, luaopen_string},
        {LUA_MATHLIBNAME, luaopen_math},
        {LUA_UTF8LIBNAME, luaopen_utf8},
    };
    for (const auto& lib : kSafeLibs) {
        luaL_requiref(L_, lib.name, lib.func, 1);
        lua_pop(L_, 1);
    }

    for (const char* blocked : {"dofile", "loadfile", "load"}) {
        lua_pushnil(L_);
        lua_setglobal(L_, blocked);
    }

    if (luaL_newmetatable(L_, lua_bind::kModIdentityMetaName)) {
        if (mod_identity_gc) {
            lua_pushcfunction(L_, mod_identity_gc);
            lua_setfield(L_, -2, "__gc");
        }
        lua_pushstring(L_, lua_bind::kLockedMetaTag);
        lua_setfield(L_, -2, "__metatable");
    }
    lua_pop(L_, 1);

    for (size_t i = 0; i < locked_meta_count; ++i) {
        const char* meta_name = locked_meta_names ? locked_meta_names[i] : nullptr;
        if (!meta_name || !meta_name[0]) continue;
        if (luaL_newmetatable(L_, meta_name)) {
            lua_pushstring(L_, lua_bind::kLockedMetaTag);
            lua_setfield(L_, -2, "__metatable");
        }
        lua_pop(L_, 1);
    }

    // Lock the shared string metatable so no mod can tamper with string methods globally.
    lua_pushliteral(L_, "");
    if (lua_getmetatable(L_, -1)) {
        lua_getfield(L_, -1, "__index");
        if (lua_istable(L_, -1)) {
            push_shallow_table_copy(L_, -1);
            lua_setfield(L_, -3, "__index");
        }
        lua_pop(L_, 1);
        lua_pushstring(L_, lua_bind::kLockedMetaTag);
        lua_setfield(L_, -2, "__metatable");
        lua_pop(L_, 1);
    }
    lua_pop(L_, 1);

    lua_pushlightuserdata(L_, host_ptr);
    lua_rawsetp(L_, LUA_REGISTRYINDEX, &kHostRegistryKey);
    return L_;
}

void LuaVmCore::close_vm_locked() {
    clear_metrics_and_stack_locked();
    vm_token_.reset();
    if (L_) {
        lua_close(L_);
        L_ = nullptr;
    }
}

void LuaVmCore::release_registry_ref(int ref) {
    if (ref == LUA_NOREF) return;
    std::lock_guard lock(mutex_);
    release_registry_ref_locked(ref);
}

void LuaVmCore::release_registry_ref_locked(int ref) {
    if (ref == LUA_NOREF || ref == LUA_REFNIL || !L_) return;
    luaL_unref(L_, LUA_REGISTRYINDEX, ref);
}

void LuaVmCore::collect_garbage() {
    std::lock_guard lock(mutex_);
    if (L_) {
        lua_gc(L_, LUA_GCCOLLECT, 0);
    }
}

void LuaVmCore::arm_watchdog_locked(bool debug_active) {
    if (!L_) return;
    if (!debug_active) {
        lua_sethook(L_, &lua_instruction_watchdog, LUA_MASKCOUNT, kMaxInstructionsPerCall);
    } else {
        debug_watchdog_remaining_ = kMaxInstructionsPerCall;
        lua_sethook(L_, &lua_debug_and_watchdog_hook, LUA_MASKLINE | LUA_MASKCOUNT, kDebugWatchdogStep);
    }
}

int LuaVmCore::consume_debug_watchdog_budget(int step) noexcept {
    debug_watchdog_remaining_ -= step;
    return debug_watchdog_remaining_;
}

void LuaVmCore::set_memory_limit_bytes(size_t max_bytes) noexcept {
    alloc_state_.limit_bytes.store(max_bytes, std::memory_order_relaxed);
}

size_t LuaVmCore::memory_bytes() const noexcept {
    return alloc_state_.used_bytes.load(std::memory_order_relaxed);
}

size_t LuaVmCore::peak_memory_bytes() const noexcept {
    return alloc_state_.peak_bytes.load(std::memory_order_relaxed);
}

void LuaVmCore::begin_mod_execution_locked(std::string_view mod_id,
                                           std::string_view phase,
                                           bool is_frame) noexcept {
    try {
        const auto now = std::chrono::steady_clock::now();
        const uint64_t alloc_now = alloc_state_.total_alloc_bytes.load(std::memory_order_relaxed);
        const uint64_t freed_now = alloc_state_.total_freed_bytes.load(std::memory_order_relaxed);

        if (!exec_stack_.empty()) {
            auto& parent = exec_stack_.back();
            const auto dt_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(now - parent.seg_start).count();
            if (dt_ns > 0) parent.acc_ns += static_cast<uint64_t>(dt_ns);
            if (alloc_now >= parent.seg_alloc) parent.acc_alloc += (alloc_now - parent.seg_alloc);
            if (freed_now >= parent.seg_freed) parent.acc_freed += (freed_now - parent.seg_freed);
        }

        ActiveExecFrame frame;
        frame.mod_id = std::string(mod_id);
        frame.phase = std::string(phase);
        frame.is_frame = is_frame;
        frame.seg_start = now;
        frame.seg_alloc = alloc_now;
        frame.seg_freed = freed_now;
        exec_stack_.push_back(std::move(frame));
    } catch (...) {
    }
}

void LuaVmCore::end_mod_execution_locked(bool had_error) noexcept {
    try {
        if (exec_stack_.empty()) return;
        const auto now = std::chrono::steady_clock::now();
        const uint64_t alloc_now = alloc_state_.total_alloc_bytes.load(std::memory_order_relaxed);
        const uint64_t freed_now = alloc_state_.total_freed_bytes.load(std::memory_order_relaxed);

        ActiveExecFrame frame = std::move(exec_stack_.back());
        exec_stack_.pop_back();

        const auto dt_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(now - frame.seg_start).count();
        if (dt_ns > 0) frame.acc_ns += static_cast<uint64_t>(dt_ns);
        if (alloc_now >= frame.seg_alloc) frame.acc_alloc += (alloc_now - frame.seg_alloc);
        if (freed_now >= frame.seg_freed) frame.acc_freed += (freed_now - frame.seg_freed);

        const uint64_t elapsed_us = frame.acc_ns / 1000ull;
        auto& m = mod_metrics_[frame.mod_id];
        if (m.mod_id.empty()) m.mod_id = frame.mod_id;
        ++m.callback_count;
        if (had_error) ++m.error_count;
        m.total_time_us += elapsed_us;
        if (elapsed_us > m.max_call_time_us) m.max_call_time_us = elapsed_us;
        m.total_alloc_bytes += frame.acc_alloc;
        m.net_alloc_bytes += static_cast<int64_t>(frame.acc_alloc) - static_cast<int64_t>(frame.acc_freed);
        m.last_phase = frame.phase;
        if (frame.is_frame) {
            ++m.frame_callback_count;
            m.total_frame_time_us += elapsed_us;
            m.last_frame_time_us = elapsed_us;
            if (elapsed_us > m.max_frame_time_us) m.max_frame_time_us = elapsed_us;
            const double frame_ms = static_cast<double>(frame.acc_ns) / 1000000.0;
            m.last_frame_time_ms = frame_ms;
            m.avg_frame_time_ms = (m.frame_callback_count == 1)
                                      ? frame_ms
                                      : (m.avg_frame_time_ms * 0.85 + frame_ms * 0.15);
            if (elapsed_us > ModResourceMetrics::kFrameBudgetWarnUs) {
                ++m.frame_budget_overruns;
                if (core::TraceMarker::is_enabled()) {
                    core::ScopedTraceSection overrun_trace("ark.perf.frame_budget_overrun", frame.mod_id);
                }
            }
        }

        if (!exec_stack_.empty()) {
            auto& parent = exec_stack_.back();
            parent.seg_start = now;
            parent.seg_alloc = alloc_now;
            parent.seg_freed = freed_now;
        }
    } catch (...) {
    }
}

std::string LuaVmCore::current_exec_mod_id_locked() const {
    return exec_stack_.empty() ? std::string{} : exec_stack_.back().mod_id;
}

std::vector<ModResourceMetrics> LuaVmCore::list_mod_metrics() const {
    std::lock_guard lock(mutex_);
    std::vector<ModResourceMetrics> out;
    out.reserve(mod_metrics_.size());
    for (const auto& [_, m] : mod_metrics_) {
        out.push_back(m);
    }
    std::sort(out.begin(), out.end(), [](const ModResourceMetrics& a, const ModResourceMetrics& b) {
        if (a.total_time_us != b.total_time_us) return a.total_time_us > b.total_time_us;
        return a.mod_id < b.mod_id;
    });
    return out;
}

std::optional<ModResourceMetrics> LuaVmCore::mod_metrics(std::string_view mod_id) const {
    std::lock_guard lock(mutex_);
    const auto it = mod_metrics_.find(std::string(mod_id));
    if (it == mod_metrics_.end()) return std::nullopt;
    return it->second;
}

bool LuaVmCore::reset_mod_metrics(std::string_view mod_id) {
    std::lock_guard lock(mutex_);
    if (mod_id.empty()) {
        mod_metrics_.clear();
        return true;
    }
    return mod_metrics_.erase(std::string(mod_id)) > 0;
}

void LuaVmCore::erase_mod_metrics_locked(std::string_view mod_id) {
    mod_metrics_.erase(std::string(mod_id));
}

void LuaVmCore::clear_metrics_and_stack_locked() {
    mod_metrics_.clear();
    exec_stack_.clear();
}

} // namespace ark::runtime
