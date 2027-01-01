#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "../core/sc_chart_timeline.hpp"
#include "../core/sc_graph.hpp"
#include "../importer/arccreate_aff.hpp"

namespace ark_scenecontrol {

inline constexpr size_t kDefaultScLuaMemoryLimitBytes = 128u * 1024u * 1024u;
inline constexpr uint64_t kDefaultScLuaInstructionLimit = 200000000u;
inline constexpr size_t kDefaultScLuaMaxModuleBytes = 16u * 1024u * 1024u;

struct ScLuaLogEntry {
    enum class Level : uint8_t {
        Info = 0,
        Warn,
        Error,
    };
    Level level = Level::Info;
    std::string message;
};

enum class ScLuaAllocationStage { Bootstrap, Setup, Script, EventTable, EventString };

struct ScLuaCompileOptions {
    // Optional on-disk Scenecontrol/ folder for init.lua, <chart_stem>.lua, and confined require().
    std::string scenecontrol_dir;
    // Chart stem without extension (e.g. "2" for "2.aff" -> loads "2.lua" after "init.lua").
    std::string chart_stem;

    // Optional in-memory Lua sources (take precedence over files on disk when non-empty).
    std::string init_lua_source;
    std::string chart_lua_source;
    // Optional in-memory read-only modules exposed to confined require() (key = relative path, e.g. "helpers.lua" or "sub/util.lua").
    std::unordered_map<std::string, std::string> virtual_modules;

    // AFF scenecontrol(...) events to dispatch after running init.lua and <chart_stem>.lua.
    std::vector<ark_scenecontrol_ext::AcScenecontrolEvent> aff_events;

    // Optional immutable Chart IR & prebuilt timeline for compile-time Context.bpm/divisor/floorPosition
    // `.valueAt(t)` evaluation and named timing group resolution (`Scene.getNoteGroup("name")`).
    std::shared_ptr<const ark_scenecontrol_ext::AcChartDocument> document;
    const ark_scenecontrol_ext::AcChartTimeline* timeline = nullptr;
    float default_drop_rate = ark_scenecontrol_ext::kDefaultDropRate;
    float default_screen_width = 1280.0f;
    float default_screen_height = 720.0f;
    bool default_mirror = false;

    // Metadata defaults for built-in Title / Composer / DifficultyText controllers.
    std::string song_title;
    std::string song_composer;
    std::string difficulty_name;

    // Sandbox resource limits.
    // Optional fault-injection hook for the isolated allocator. Never exported to Lua.
    bool (*allow_growth)(ScLuaAllocationStage) noexcept = nullptr;
    size_t memory_limit_bytes = kDefaultScLuaMemoryLimitBytes;
    uint64_t instruction_limit = kDefaultScLuaInstructionLimit;
    size_t max_module_bytes = kDefaultScLuaMaxModuleBytes;

    // Optional compiled .sc.json cache directory (keyed by content hash of all inputs).
    std::string cache_dir;
    bool enable_cache = false;
    bool export_json = false;
};

struct ScLuaCompileResult {
    bool ok = false;
    bool cache_hit = false;
    std::string error;
    std::string content_hash;
    std::string exported_json;
    uint64_t instructions_executed = 0;
    size_t peak_memory_bytes = 0;
    std::vector<ScLuaLogEntry> logs;
    ScGraph graph;
};

// Isolated load-time ArcCreate Lua compiler.
// Spawns a fresh short-lived Lua 5.4.7 VM with bounded memory (<= 8 MiB),
// strict instruction limit (<= 5,000,000), zero host/ark.* APIs, no io/os/debug/loadfile/dofile/__gc,
// and confined read-only require() restricted to the song's Scenecontrol/ folder.
// Immediately closes the Lua VM upon emitting an immutable ScGraph.
class ScenecontrolLuaCompiler {
public:
    [[nodiscard]] static std::string compute_input_hash(const ScLuaCompileOptions& opts);
    [[nodiscard]] static ScLuaCompileResult compile(const ScLuaCompileOptions& opts);
};

} // namespace ark_scenecontrol
