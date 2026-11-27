#pragma once

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "host/script_debug_port.hpp"

struct lua_State;

namespace ark::runtime {

class LuaScriptHost;

using LuaEvalResult = ScriptEvalResult;
using LuaDebugFrame = ScriptDebugFrame;
using LuaDebugVariable = ScriptDebugVariable;
using LuaDebugStopEvent = ScriptDebugStopEvent;

/**
 * Cohesive Lua DAP Debugger & Sandboxed REPL Session:
 *  - Owns breakpoint table, step flag, re-entrancy guard, stop history & callback.
 *  - Formats Lua values safely and evaluates REPL chunks inside per-mod `_ENV`.
 */
class LuaDebugSession {
public:
    using DebugStopCallback = std::function<void(const LuaDebugStopEvent&)>;

    [[nodiscard]] bool has_active_hooks_locked() const noexcept {
        return !debug_breakpoints_.empty() || debug_step_requested_;
    }

    std::vector<int> set_breakpoints_locked(std::string_view source, const std::vector<int>& lines);
    void clear_breakpoints_locked(std::string_view source = {});
    [[nodiscard]] std::unordered_map<std::string, std::vector<int>> list_breakpoints_locked() const;
    void request_step_locked(bool enable = true);
    void set_stop_callback_locked(DebugStopCallback cb);
    [[nodiscard]] std::optional<LuaDebugStopEvent> last_stop_locked() const;
    void clear_stop_locked();
    void reset_runtime_state_locked();

    void handle_line_hook_locked(lua_State* L, void* lua_debug_ptr, std::string_view current_mod_id);

    LuaEvalResult eval_repl(LuaScriptHost& host,
                            std::string_view mod_id,
                            std::string_view code,
                            bool try_expression = true);

    static std::string format_lua_value_safe(lua_State* L, int idx);

private:
    std::unordered_map<std::string, std::unordered_set<int>> debug_breakpoints_;
    bool debug_step_requested_ = false;
    bool in_debug_hook_ = false;
    uint64_t next_debug_stop_seq_ = 1;
    std::optional<LuaDebugStopEvent> last_debug_stop_;
    DebugStopCallback debug_stop_cb_;
};

} // namespace ark::runtime
