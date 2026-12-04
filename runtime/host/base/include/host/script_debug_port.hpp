#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "host/script_engine.hpp"

namespace ark::runtime {

struct ScriptEvalResult {
    bool ok = false;
    std::string result;
    std::string result_type;
    std::string error;
};

struct ScriptDebugFrame {
    int level = 0;
    std::string name;
    std::string source;
    int line = 0;
    std::string what;
};

struct ScriptDebugVariable {
    std::string name;
    std::string value;
    std::string type;
};

struct ScriptDebugStopEvent {
    uint64_t stop_seq = 0;
    std::string reason; /* "breakpoint" | "step" */
    std::string mod_id;
    std::string source;
    int line = 0;
    std::vector<ScriptDebugFrame> frames;
    std::vector<ScriptDebugVariable> locals;
};

/**
 * Language-neutral pure-virtual port exposing REPL, DAP debugging, and runtime VM
 * telemetry to IPC routers without coupling kernel modules to `LuaScriptHost` or Lua.
 */
class IScriptDebugPort {
public:
    static constexpr std::string_view kPortName = "IScriptDebugPort";
    using DebugStopCallback = std::function<void(const ScriptDebugStopEvent&)>;

    virtual ~IScriptDebugPort() = default;

    [[nodiscard]] virtual const std::string& build_id() const noexcept = 0;
    [[nodiscard]] virtual const std::string& loader_version() const noexcept = 0;
    [[nodiscard]] virtual size_t vm_memory_bytes() const = 0;
    [[nodiscard]] virtual size_t vm_peak_memory_bytes() const = 0;
    [[nodiscard]] virtual std::vector<ModResourceMetrics> list_mod_metrics() const = 0;

    virtual ScriptEvalResult eval_repl(std::string_view mod_id,
                                       std::string_view code,
                                       bool try_expression = true) = 0;
    virtual std::vector<int> set_debug_breakpoints(std::string_view source,
                                                   const std::vector<int>& lines) = 0;
    virtual void clear_debug_breakpoints(std::string_view source = {}) = 0;
    [[nodiscard]] virtual std::unordered_map<std::string, std::vector<int>> list_debug_breakpoints() const { return {}; }
    virtual void request_debug_step(bool enable = true) = 0;
    virtual void set_debug_stop_callback(DebugStopCallback cb) = 0;
    [[nodiscard]] virtual std::optional<ScriptDebugStopEvent> last_debug_stop() const = 0;
    virtual void clear_debug_stop() = 0;
};

} // namespace ark::runtime
