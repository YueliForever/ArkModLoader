#include <algorithm>
#include <array>
#include <filesystem>
#include <iostream>
#include <memory>
#include <string>
#include <thread>
#include <type_traits>
#include <vector>
#include <utility>

#include "anomaly_service/anomaly_service.hpp"
#include "ark/core/vfs.hpp"
#include "ark_api.h"
#include "game/views/gameplay_views.hpp"
#include "gameplay_service/gameplay_c_abi_bridge.hpp"
#include "gameplay_service/gameplay_context.hpp"
#include "gameplay_service/gameplay_events.hpp"
#include "gameplay_service/gameplay_port.hpp"
#include "gameplay_service/live_chart_port.hpp"
#include "gameplay_service/gameplay_telemetry.hpp"
#include "history_service/history_service.hpp"
#include "host/kernel_modules.hpp"
#include "host/module_registry.hpp"
#include "host/runtime_host.hpp"
#include "host/script_debug_port.hpp"
#include "host/script_engine.hpp"
#include "host/service_locator.hpp"
#include "host/typed_event_bus.hpp"
#include "input_pipeline/advanced_input_service.hpp"
#include "ipc_service/ipc_bridge_service.hpp"
#include "lua_projection/lua_projection.hpp"
#include "script_host/bindings/lua_bindings.hpp"
#include "script_host/lua_script_host.hpp"
#include "song_select_service/song_select_port.hpp"
#include "song_select_service/song_select_service.hpp"
#include "support/test_assert.hpp"
#include "support/test_files.hpp"
#include "support/test_host_fixtures.hpp"
#include "support/test_lua_host.hpp"
#include "support/test_runtime_config.hpp"
#include "ui_service/native_menu_service.hpp"
#include "ui_service/ui_bridge_port.hpp"
#include "game/resolved_bindings.hpp"
#include "game/views.hpp"
#include "game/targets.hpp"
#include "gameplay_service/timing_port.hpp"
#include "chart_service/live_catalog_service.hpp"
#include "ui_service/cocos_bridge.hpp"
#include "ui_service/touch_router_service.hpp"
#include "ui_service/ui_tree_port.hpp"
#include "ui_service/scene_lifecycle_port.hpp"
#include "ui_service/scene_lifecycle_service.hpp"

namespace ark::tests {

void test_lua_projection_layer_and_script_debug_port_isolation() {
    using namespace ark::core;
    using namespace ark::runtime;

    // 1. IScriptDebugPort is pure virtual and implemented by LuaScriptHost.
    static_assert(std::is_abstract_v<IScriptDebugPort>);
    static_assert(std::is_base_of_v<IScriptDebugPort, LuaScriptHost>);

    // 2. IpcJsonRpcRouter operates strictly against IScriptDebugPort with zero Lua VM.
    class StubDebugPort final : public IScriptDebugPort {
    public:
        const std::string& build_id() const noexcept override { return bid_; }
        const std::string& loader_version() const noexcept override { return ver_; }
        size_t vm_memory_bytes() const override { return 4096u; }
        size_t vm_peak_memory_bytes() const override { return 8192u; }
        std::vector<ModResourceMetrics> list_mod_metrics() const override { return {}; }
        ScriptEvalResult eval_repl(std::string_view, std::string_view code, bool) override {
            return ScriptEvalResult{true, "echo:" + std::string(code), "string", {}};
        }
        std::vector<int> set_debug_breakpoints(std::string_view, const std::vector<int>& lines) override {
            return lines;
        }
        void clear_debug_breakpoints(std::string_view) override {}
        void request_debug_step(bool) override {}
        void set_debug_stop_callback(DebugStopCallback cb) override { cb_ = std::move(cb); }
        std::optional<ScriptDebugStopEvent> last_debug_stop() const override { return std::nullopt; }
        void clear_debug_stop() override {}

    private:
        std::string bid_ = "stub-bid-m123";
        std::string ver_ = "0.9-stub";
        DebugStopCallback cb_;
    };

    StubDebugPort stub_dbg;
    IpcJsonRpcRouter router;
    router.set_session_token("tok_m123");
    router.set_developer_mode(true);
    router.authorize_dev_mod_scope("ark.repl");
    router.bind_script_host(&stub_dbg, nullptr);

    const std::string hs = router.process_request_json(
        1u, R"({"jsonrpc":"2.0","id":1,"method":"ark.handshake","params":{"token":"tok_m123"}})");
    ARK_CHECK(hs.find("\"build_id\":\"stub-bid-m123\"") != std::string::npos);
    ARK_CHECK(hs.find("\"loader_version\":\"0.9-stub\"") != std::string::npos);

    const std::string ev = router.process_request_json(
        1u, R"({"jsonrpc":"2.0","id":2,"method":"ark.eval","params":{"code":"1+1"}})");
    ARK_CHECK(ev.find("echo:1+1") != std::string::npos);
    router.bind_script_host(nullptr, nullptr);

    // 3. Full RuntimeHost projects all kernel Lua namespaces & TypedEventBus domain events via ark_lua_projection.
    files::ScopedTempDir workspace("ark_m12_3_lua_proj");
    const auto& tmp = workspace.path();

    {
        auto cfg = make_test_runtime_config(tmp);

        RuntimeHost host;
        const auto summary = host.start(std::move(cfg));
        ARK_CHECK(host.is_started() && summary.error.empty());
        ARK_CHECK(host.module_registry().has_port("IScriptDebugPort"));
        ARK_CHECK(host.module_registry().service<IScriptDebugPort>() == host.lua_host());

        std::string lua_err;
        ARK_CHECK(host.lua_host()->execute_script("test.m12_3", 0, R"LUA(
            _G.__anom_seen = false
            ark.anomaly.on_event(function(cls, slot, dt)
                if cls == "TestAnomaly" and slot == 161 then
                    _G.__anom_seen = true
                    return false
                end
                return true
            end)
        )LUA", &lua_err));

        // Publishing AnomalyCustomDispatchEvent on TypedEventBus projects onto Lua cleanly.
        bool allow_original = true;
        host.module_registry().events().publish(
            AnomalyCustomDispatchEvent{"TestAnomaly", 161u, 0.016f, &allow_original});
        ARK_CHECK(!allow_original);

        host.shutdown();
    }

}

void test_lua_projection_borrow_scope() {
    using namespace runtime;
    HistoryService first, second;
    LuaScriptHost a(ScriptHostConfig{}), b(ScriptHostConfig{});
    a.provide_service<IHistoryPort>(&first);
    b.provide_service<IHistoryPort>(&second);
    lua_bind::register_kernel_bindings(a);
    lua_bind::register_kernel_bindings(b);
    // Alter and clear the registration inputs. Neither action may redirect a running VM.
    a.provide_service<IHistoryPort>(&second);
    b.provide_service<IHistoryPort>(nullptr);
    std::string err;
    ARK_CHECK(a.execute_script("scope", 0,
        "set = ark.profile.set_partner; assert(set(17) and ark.profile.get_partner() == 17)", &err));
    ARK_CHECK(b.execute_script("scope", 0, "assert(ark.profile.set_partner(23))", &err));
    ARK_CHECK(first.selected_partner() == 17 && second.selected_partner() == 23);
    a.revoke_projections();
    a.revoke_projections();
    ARK_CHECK(a.execute_script("scope", 0,
        "assert(not set(31) and ark.profile.get_partner() == 0)", &err));
    ARK_CHECK(b.execute_script("scope", 0, "assert(ark.profile.set_partner(29))", &err));
    ARK_CHECK(first.selected_partner() == 17 && second.selected_partner() == 29);
}

void test_manifest_lua_registrar_table_and_narrow_gameplay_port() {
    using namespace ark::runtime;

    // 1. Manifest-generated Lua projection registration preserves base namespaces first,
    //    registers ONLY active modules present in ModuleRegistry, and preserves declared
    //    multi-registrar ordering per module (e.g. catalog -> charts, aff, unlocks).
    {
        class StubNamedModule final : public IRuntimeModule {
        public:
            explicit StubNamedModule(std::string id) : id_(std::move(id)) {}
            std::string_view id() const noexcept override { return id_; }
        private:
            std::string id_;
        };

        ModuleRegistry partial_reg;
        ARK_CHECK(partial_reg.register_module(std::make_unique<StubNamedModule>("registry")));
        ARK_CHECK(partial_reg.register_module(std::make_unique<StubNamedModule>("catalog")));
        ARK_CHECK(partial_reg.register_module(std::make_unique<StubNamedModule>("vfs")));
        RuntimeContext ctx{};
        ARK_CHECK(partial_reg.start(ctx).ok);

        LuaScriptHost lua(ScriptHostConfig{});
        register_kernel_lua_projections(partial_reg, lua);

        // Extract unique namespace appearance order from registered bindings.
        std::vector<std::string> ns_order;
        for (const auto& b : lua.list_bindings()) {
            if (ns_order.empty() || ns_order.back() != b.namespace_path) {
                if (std::ranges::find(ns_order, b.namespace_path) == ns_order.end()) {
                    ns_order.push_back(b.namespace_path);
                }
            }
        }
        auto ns_pos = [&](std::string_view ns) -> size_t {
            for (size_t i = 0; i < ns_order.size(); ++i) {
                if (ns_order[i] == ns) return i;
            }
            return ns_order.size();
        };

        // Base namespaces registered first before module namespaces.
        ARK_CHECK(ns_pos("") < ns_pos("registry"));
        ARK_CHECK(ns_pos("events") < ns_pos("registry"));
        ARK_CHECK(ns_pos("dispatch") < ns_pos("registry"));
        ARK_CHECK(ns_pos("manager") < ns_pos("registry"));
        ARK_CHECK(ns_pos("json") < ns_pos("registry"));

        // Per-module multi-registrar ordering preserved from module.yaml.
        ARK_CHECK(ns_pos("registry") < ns_pos("hooks"));
        ARK_CHECK(ns_pos("charts") < ns_pos("aff"));
        ARK_CHECK(ns_pos("aff") < ns_pos("unlocks"));
        ARK_CHECK(ns_pos("vfs") < ns_pos("song_assets"));

        // Modules absent from ModuleRegistry did NOT register their Lua namespaces.
        ARK_CHECK(ns_pos("game") == ns_order.size());
        ARK_CHECK(ns_pos("audio") == ns_order.size());
        ARK_CHECK(ns_pos("net") == ns_order.size());
        partial_reg.shutdown();

        // register_kernel_bindings registers the complete kernel registrar table (including game/audio/net).
        LuaScriptHost full_lua(ScriptHostConfig{});
        lua_bind::register_kernel_bindings(full_lua);
        ARK_CHECK(!full_lua.list_bindings("game").empty());
        ARK_CHECK(!full_lua.list_bindings("audio").empty());
        ARK_CHECK(!full_lua.list_bindings("net").empty());
        ARK_CHECK(!full_lua.list_bindings("charts").empty());
        ARK_CHECK(!full_lua.list_bindings("aff").empty());
        ARK_CHECK(!full_lua.list_bindings("unlocks").empty());
        ARK_CHECK(!full_lua.list_bindings("song_select").empty());
        ARK_CHECK(!full_lua.list_bindings("scenes").empty());
        std::string err;
        const auto sample = files::read_text_file(std::filesystem::path(__FILE__).parent_path() /
                                                  "fixtures/luals/valid.lua");
        ARK_CHECK(!sample.empty());
        const bool valid = full_lua.execute_script("contract.absent", 0, sample, &err);
        if (!valid) std::cerr << err << '\n';
        ARK_CHECK(valid);
        ARK_CHECK(full_lua.execute_script("contract.absent", 0, R"LUA(
            local g = ark.game
            assert(not pcall(g.set_clock_rate, {}))
            assert(select("#", g.get_clock_sample()) == 1 and g.get_clock_sample() == nil)
            assert(select("#", ark.audio.is_ready()) == 1)
            assert(select("#", ark.events.on_frame(function() end)) == 0)
            local sentinel = {}
            assert(ark.storage.get_num("absent", sentinel) == sentinel)
            -- ADR-003 gate: experimental A11 APIs must reject mods without experimental_apis=true
            for _, call in ipairs({
                function() return g.get_timeline_status() end,
                function() return g.apply_playback({ action = "apply" }) end,
                function() return g.get_playback_status(0) end,
                function() return g.cancel_playback(0) end,
                function() return g.recover_playback(false) end,
                function() return g.request_restart(0) end,
                function() return ark.audio.get_status() end,
                function() return ark.audio.cancel_waveform(1) end,
                function() return ark.audio.get_waveform_status(1) end,
                function() return ark.audio.on_state_changed(function() end) end,
                function() return ark.audio.off_state_changed(1) end,
                function() return ark.catalog.resolve_song("demo") end,
                function() return ark.catalog.publish_batch({}) end,
                function() return ark.catalog.publish_status(1) end,
                function() return ark.catalog.on_revision_changed(function() end) end,
                function() return ark.catalog.off_revision_changed(1) end,
                function() return ark.catalog.pin_song("demo", 2) end,
                function() return ark.catalog.release_song_pin(1) end,
                function() return ark.catalog.reclaim_retired() end,
                function() return ark.catalog.delete_song("demo") end,
            }) do
                local v, msg = call()
                assert(v == nil and type(msg) == "string" and msg:find("experimental_apis", 1, true),
                       "expected ADR-003 experimental gate error, got: " .. tostring(v) .. " / " .. tostring(msg))
            end
        )LUA", &err));
        const auto sample_a11 = files::read_text_file(std::filesystem::path(__FILE__).parent_path() /
                                                      "fixtures/luals/valid_a11.lua");
        ARK_CHECK(!sample_a11.empty());
        full_lua.set_mod_experimental_apis("contract.a11_exp", true);
        const bool valid_a11 = full_lua.execute_script("contract.a11_exp", 0, sample_a11, &err);
        if (!valid_a11) std::cerr << err << '\n';
        ARK_CHECK(valid_a11);

        const auto sample_a12 = files::read_text_file(std::filesystem::path(__FILE__).parent_path() /
                                                      "fixtures/luals/valid_a12.lua");
        ARK_CHECK(!sample_a12.empty());
        full_lua.set_mod_experimental_apis("contract.a12_exp", true);
        const bool valid_a12 = full_lua.execute_script("contract.a12_exp", 0, sample_a12, &err);
        if (!valid_a12) std::cerr << err << '\n';
        ARK_CHECK(valid_a12);
    }

    // 2. Narrow IGameplayPort bridge convergence: Lua camera, 3D track mesh, track lanes,
    //    telemetry, seek, scroll, and AFF apply operate purely through IGameplayPort with
    //    ZERO concrete GameplayContext registered in the ServiceLocator.
    {
        class StubGameplayPort final : public IGameplayPort {
        public:
            ArkNodeHandle last_mesh_track = 0;
            std::string last_mesh_mod;
            std::string last_mesh_id;
            size_t last_mesh_verts = 0;
            ArkTrackMesh3DVertex first_mesh_vert{};
            uint64_t unregistered_mesh = 0;
            int32_t last_seek_ms = -1;
            std::string last_aff;
            float last_scroll = 0.0f;
            std::optional<float> last_bpm;
            int32_t last_side = -1;
            std::string last_bg;
            std::string last_title;
            float last_hp = 0.0f;
            float last_add_hp = 0.0f;
            bool last_not_saved = false;
            bool last_end_lost = false;
            int dummy_scene = 1;

            bool is_active() const noexcept override { return true; }
            void* active_scene() const noexcept override { return const_cast<int*>(&dummy_scene); }
            bool is_gameplay_thread() const noexcept override { return true; }
            GameplayChartIdentity chart_identity() const override { return {"port_song", 2}; }
            bool chart_is_mirrored() const override { return true; }
            NoteKind classify_note(const void*) const noexcept override { return NoteKind::Tap; }
            Vec2f win_size() const noexcept override { return {1280.0f, 720.0f}; }
            LiveGameplayState read_state() const override {
                return LiveGameplayState{true, 4321, 92.5f, 9950000, 321, 300, 315, 4, 2, false, false};
            }
            int32_t current_time_ms() const override { return 4321; }
            float current_hp() const override { return 92.5f; }
            ArkNodeHandle scene_handle() const override { return 1001u; }
            ArkNodeHandle background_layer_handle() const override { return 1002u; }
            ArkNodeHandle ui_layer_handle() const override { return 1003u; }
            ArkNodeHandle hp_bar_handle() const override { return 1004u; }
            ArkNodeHandle track_layer_handle() const override { return 9001u; }
            std::optional<ProjectedPoint> project_world_to_screen(float wx, float wy, float) const override {
                return ProjectedPoint{wx * 10.0f + 640.0f, wy * 10.0f + 360.0f, 0.25f, 1.0f, true};
            }
            std::optional<WorldRay> unproject_screen_ray(float, float) const override {
                return WorldRay{{0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, -1.0f}};
            }
            uint16_t track_camera_mask() const override { return 2u; }
            uint64_t register_track_lane(ArkNodeHandle track, std::string_view, std::string_view,
                                         const ArkTrackLaneSpec&) override {
                return track == 9001u ? 55u : 0u;
            }
            bool unregister_track_lane(std::string_view, uint64_t lane) override { return lane == 55u; }
            bool set_track_lane_mesh(std::string_view, uint64_t lane,
                                     std::span<const ArkTrackMeshVertex> verts) override {
                return lane == 55u && verts.size() == 3u;
            }
            std::optional<ArkTrackLaneHit> pick_track_lane(float, float) const override {
                return ArkTrackLaneHit{55u, {1.0f, 2.0f, 3.0f}, 0.5f, -10.0f, 12.0f};
            }
            std::optional<std::array<ArkVec3, 4>> track_lane_quad(uint64_t lane) const override {
                if (lane != 55u) return std::nullopt;
                return std::array<ArkVec3, 4>{{{0, 0, 0}, {0, 0, 1}, {1, 0, 1}, {1, 0, 0}}};
            }
            size_t read_track_touches(uint64_t, ArkTrackTouch* out, size_t capacity) const override {
                if (!out || !capacity) return 0u;
                *out = {};
                return 1u;
            }
            uint64_t register_track_mesh_3d(ArkNodeHandle track, std::string_view mod,
                                            std::string_view id) override {
                last_mesh_track = track;
                last_mesh_mod = std::string(mod);
                last_mesh_id = std::string(id);
                return track == 9001u ? 77u : 0u;
            }
            bool set_track_mesh_3d(std::string_view, uint64_t mesh,
                                   std::span<const ArkTrackMesh3DVertex> verts) override {
                if (mesh != 77u || verts.empty()) return false;
                last_mesh_verts = verts.size();
                first_mesh_vert = verts[0];
                return true;
            }
            bool unregister_track_mesh_3d(std::string_view, uint64_t mesh) override {
                unregistered_mesh = mesh;
                return mesh == 77u;
            }
            uint64_t chart_revision() const noexcept override { return 9u; }
            ChartEditResult apply_chart_aff(std::string_view aff_text, std::optional<int32_t>,
                                            uint64_t, void*) override {
                last_aff = std::string(aff_text);
                return {true, 10u, {}};
            }
            bool seek_to_ms(int32_t target_ms, bool, bool) override {
                last_seek_ms = target_ms;
                return true;
            }
            bool set_hp(float new_hp) override { last_hp = new_hp; return true; }
            bool add_hp(float delta_hp) override { last_add_hp = delta_hp; return true; }
            bool end_game(bool track_lost) override { last_end_lost = track_lost; return true; }
            bool set_no_fail(bool) override { return false; }
            bool is_no_fail() const override { return false; }
            bool quit_to_song_select() override { return false; }
            bool set_judgement_suppressed(bool, bool, bool) override { return false; }
            bool set_not_saved(bool force_not_saved) override { last_not_saved = force_not_saved; return true; }
            bool set_side(int32_t side, std::string_view, std::string_view) override { last_side = side; return true; }
            bool set_background_texture(std::string_view path) override { last_bg = std::string(path); return true; }
            bool set_song_metadata(std::string_view title, std::string_view, std::string_view,
                                   std::string_view) override {
                last_title = std::string(title);
                return true;
            }
            std::optional<std::string> get_hud_text(HudText) const override { return std::nullopt; }
            bool set_hud_text(HudText, std::string_view) override { return false; }
            bool set_hud_jacket(std::string_view) override { return false; }
            std::string hud_jacket_override() const override { return {}; }
            LiveScrollTimingState read_scroll_timing_state() const override {
                return LiveScrollTimingState{true, 4.5f, 1.25f, 180.0f, 225.0f, 180.0f, true, 0, 1.0f, 9u};
            }
            ChartEditResult set_scroll_speed(float scroll_speed, uint64_t, void*) override {
                last_scroll = scroll_speed;
                return {true, 11u, {}};
            }
            ChartEditResult set_bpm_base_override(std::optional<float> bpm_base, uint64_t, void*) override {
                last_bpm = bpm_base;
                return {true, 12u, {}};
            }
            void bind_input_delegate(IGameplayInputDelegate*) noexcept override {}
            bool unbind_input_delegate(IGameplayInputDelegate&) noexcept override { return false; }
            GameplayLaunchBinding binding;
            GameplayLaunchBinding& launch_binding() noexcept override { return binding; }
            void set_sandbox_launcher(SandboxLauncherFn) override {}
            bool set_blank_sandbox_state_callback(const void*, BlankSandboxStateCallback) override { return false; }
            uint64_t stage_launch_options(SandboxLaunchOptions, std::string*) override { return 0; }
            bool matches_launch_reservation(uint64_t token, uint64_t) const override { return !token; }
            void cancel_launch_options(uint64_t) override {}
            bool confirm_launch_options(uint64_t, uint64_t) override { return false; }
            bool launch_native_game_scene(void*, int32_t, std::string*, bool) override { return false; }
        };

        StubGameplayPort stub;
        TestLuaBindings bindings;
        bindings.gameplay = nullptr;
        bindings.gameplay_port = &stub;
        bindings.gameplay_camera_available = true;
        bindings.track_lanes_available = true;
        bindings.track_mesh_3d_available = true;
        bindings.sandbox_mode = ARK_SANDBOX_OFFLINE;

        TestLuaHost host(bindings);
        ARK_CHECK(host.service<GameplayContext>() == nullptr);
        ARK_CHECK(host.service<IGameplayPort>() == &stub);

        std::string err;
        ARK_CHECK(host.execute_script("mod.port_probe", ARK_CAP_TIMELINE_CONTROL, R"LUA(
            assert(ark.game.is_active() == true)
            assert(ark.game.get_time_ms() == 4321)
            assert(math.abs(ark.game.get_hp() - 92.5) < 0.01)
            local st = assert(ark.game.get_state())
            assert(st.active == true and st.score == 9950000 and st.combo == 321)

            local sc = assert(ark.game.get_scene())
            assert(sc.root == 1001 and sc.track == 9001 and sc.hud == 1003 and sc.hp_bar == 1004)
            assert(sc.chart.song_id == "port_song" and sc.chart.difficulty == 2 and sc.chart.mirror == true)
            assert(ark.game.get_track_layer() == 9001)
            assert(ark.game.get_chart_revision() == 9)

            -- Camera APIs routed exclusively through IGameplayPort
            assert(ark.game.get_track_camera_mask() == 2)
            local sx, sy, vis, ndc = ark.game.project_world_to_screen(1, 2, 3)
            assert(math.abs(sx - 650) < 0.01 and math.abs(sy - 380) < 0.01 and vis == true and math.abs(ndc - 0.25) < 0.01)

            -- 3D track mesh APIs routed exclusively through IGameplayPort
            local m = ark.game.register_mesh_3d(9001, "ribbon")
            assert(m == 77)
            assert(ark.game.set_mesh_3d(m, {
                {x = 1, y = 2, z = 3, r = 10, g = 20, b = 30, a = 200},
                {x = 4, y = 5, z = 6},
                {x = 7, y = 8, z = 9},
            }) == true)
            assert(ark.game.unregister_mesh_3d(m) == true)

            -- Track lane & timeline/edit APIs routed through IGameplayPort
            local lane = ark.game.register_track_lane(9001, "l0", {origin = {x=0,y=0,z=0}, width=2, min_z=-5, max_z=5})
            assert(lane == 55)
            assert(ark.game.pick_track_lane(100, 200).lane == 55)
            assert(#ark.game.get_track_lane_quad(lane) == 4)
            assert(ark.game.unregister_track_lane(lane) == true)

            assert(ark.game.seek(1234, true, false) == true)
            local ok_aff, rev_aff = ark.game.apply_chart_aff("AudioOffset:0\n-")
            assert(ok_aff == true and rev_aff == 10)
            local spd, fac, raw_bpm, eff_bpm = ark.game.get_scroll_speed()
            assert(math.abs(spd - 4.5) < 0.01 and math.abs(fac - 1.25) < 0.01 and math.abs(raw_bpm - 180) < 0.01 and math.abs(eff_bpm - 225) < 0.01)
            local ok_s, rev_s = ark.game.set_scroll_speed(5.25)
            assert(ok_s == true and rev_s == 11)
            local ok_b, rev_b = ark.game.set_bpm_base(200)
            assert(ok_b == true and rev_b == 12)

            assert(ark.game.set_side(1) == true)
            assert(ark.game.set_background("custom_bg.jpg") == true)
            assert(ark.game.set_metadata("MyTitle", "MyArtist", "FTR", "j.jpg") == true)
            assert(ark.game.set_hp(88.0) == true and ark.game.add_hp(2.5) == true)
            assert(ark.game.set_not_saved(true) == true and ark.game.end_game(true) == true)

            -- FrameTick payload pusher also reads state through IGameplayPort
            _G.frame_combo = 0
            ark.events.on_frame(function(dt, state)
                if dt > 0 and state then _G.frame_combo = state.combo end
            end)
        )LUA", &err));
        if (!err.empty()) std::cerr << err << "\n";

        ARK_CHECK(stub.last_mesh_track == 9001u);
        ARK_CHECK(stub.last_mesh_mod == "mod.port_probe" && stub.last_mesh_id == "ribbon");
        ARK_CHECK(stub.last_mesh_verts == 3u && stub.first_mesh_vert.r == 10u && stub.first_mesh_vert.a == 200u);
        ARK_CHECK(stub.unregistered_mesh == 77u);
        ARK_CHECK(stub.last_seek_ms == 1234);
        ARK_CHECK(stub.last_aff == "AudioOffset:0\n-");
        ARK_CHECK(std::fabs(stub.last_scroll - 5.25f) < 1e-4f);
        ARK_CHECK(stub.last_bpm.has_value() && std::fabs(*stub.last_bpm - 200.0f) < 1e-4f);
        ARK_CHECK(stub.last_side == 1 && stub.last_bg == "custom_bg.jpg" && stub.last_title == "MyTitle");
        ARK_CHECK(std::fabs(stub.last_hp - 88.0f) < 1e-4f && std::fabs(stub.last_add_hp - 2.5f) < 1e-4f);
        ARK_CHECK(stub.last_not_saved && stub.last_end_lost);

        host.dispatch_frame(0.016f);
        ARK_CHECK(host.execute_script("mod.port_probe", ARK_CAP_TIMELINE_CONTROL,
                                      "assert(_G.frame_combo == 321)", &err));

        // Both consumers must recheck the same current provider, even through a retained table.
        ark::core::ModBus bus;
        GameplayCAbiBridgeConfig cfg{};
        cfg.gameplay = &stub;
        cfg.capabilities = host.service<CapabilitySnapshot>();
        GameplayCAbiBridge bridge(std::move(cfg));
        ARK_CHECK(bridge.export_to_mod_bus(bus));
        ARK_CHECK(bridge.export_geometry(true));
        const auto& geometry = bridge.geometry_api();
        ArkTrackTouch touch{};
        ArkProjectedPoint projected{};
        const ArkVec3 world{1, 2, 3};
        ARK_CHECK(geometry.project_world_to_screen(&world, &projected));
        ARK_CHECK(geometry.read_track_touches(0, &touch, 1) == 1);
        ARK_CHECK(host.execute_script("mod.port_probe", ARK_CAP_TIMELINE_CONTROL,
                                      "assert(#ark.game.read_track_touches() == 1)", &err));

        host.publish_gameplay(false, true, true, false);
        ARK_CHECK(!geometry.project_world_to_screen(&world, &projected));
        ARK_CHECK(geometry.read_track_touches(0, &touch, 1) == 0);
        ArkTrackLaneHit hit{};
        ARK_CHECK(geometry.pick_track_lane(100, 200, &hit) && hit.lane == 55);
        ARK_CHECK(host.execute_script("mod.port_probe", ARK_CAP_TIMELINE_CONTROL, R"LUA(
            assert(ark.game.get_track_camera_mask() == 0)
            local sx, sy, vis = ark.game.project_world_to_screen(1, 2, 3)
            assert(sx == 0 and sy == 0 and vis == false)
            assert(ark.game.register_mesh_3d(9001, "still_ok") == 77)
            assert(ark.game.pick_track_lane(100, 200).lane == 55)
            assert(#ark.game.read_track_touches() == 0)
        )LUA", &err));
    }
}

void test_narrow_live_chart_and_gameplay_sandbox_ports() {
    using namespace ark::runtime;

    // 1. Missing ILiveChartPort / IGameplaySandboxPort preserve legacy fallbacks
    {
        TestLuaHost empty_host;
        ARK_CHECK(empty_host.service<GameplayContext>() == nullptr);
        std::string err;
        ARK_CHECK(empty_host.execute_script("mod.missing_ports", ARK_CAP_TIMELINE_CONTROL, R"LUA(
            assert(ark.game.get_chart_doc() == nil)
            assert(ark.game.get_chart_aff() == nil)
            assert(ark.game.has_hot_rebuild() == false)
            assert(#ark.game.get_active_notes() == 0)
            assert(ark.game.draw_hitboxes(1) == 0)
            assert(ark.game.get_track_depth_at(1000, 0, 500) == nil)
            local ok_aff, err_aff = ark.game.apply_chart_aff("AudioOffset:0\n-\n")
            assert(not ok_aff and err_aff == "GameplayContext unavailable")
            local ok_e, err_e = ark.game.edit_chart({})
            assert(not ok_e and err_e == "GameplayContext unavailable")
            local ok_a, err_a = ark.game.add_note({ type = "tap", time_ms = 100, lane = 1 })
            assert(not ok_a and err_a == "GameplayContext unavailable")
            local ok_u, err_u = ark.game.update_note(1, { type = "tap", time_ms = 100, lane = 1 })
            assert(not ok_u and err_u == "GameplayContext unavailable")
            local ok_r, err_r = ark.game.remove_note(1)
            assert(not ok_r and err_r == "GameplayContext unavailable")
            local ok_sp, err_sp = ark.game.spawn_sandbox({})
            assert(not ok_sp and err_sp == "GameplayContext unavailable")
            assert(ark.game.set_time_frozen(true) == false and ark.game.is_time_frozen() == false)
            assert(ark.game.set_finish_suppressed(true) == false and ark.game.is_finish_suppressed() == false)
            assert(ark.game.set_blank_sandbox(true) == false and ark.game.is_blank_sandbox() == false)
            assert(ark.game.exit_sandbox() == false and ark.game.has_pending_sandbox() == false)
        )LUA", &err));
    }

    // 2. Narrow ILiveChartPort + IGameplaySandboxPort convergence (ZERO concrete GameplayContext)
    {
        class StubLiveChartPort final : public ILiveChartPort {
        public:
            std::vector<ChartMutationKind> seen_ops;
            std::optional<int32_t> last_preserve_ms;
            uint64_t last_expected_rev = 0;
            size_t draw_calls = 0;

            ArkNodeHandle scene_handle() const override { return 1001u; }
            uint64_t chart_revision() const noexcept override { return 99u; }
            bool has_hot_rebuild_runtime() const noexcept override { return true; }
            std::optional<std::string> get_live_aff_text() override {
                return std::string("AudioOffset:7\n-\ntiming(0,180.00,4.00);\n");
            }
            std::optional<LiveChartSnapshot> live_chart_snapshot() override {
                AffDocument doc = AffDocument::parse("AudioOffset:7\n-\ntiming(0,180.00,4.00);\n(500,2);\n");
                // Deliberately differ from chart_revision() (99) to prove Lua uses the snapshot revision.
                return LiveChartSnapshot{std::move(doc), 41u};
            }
            ChartEditResult apply_chart_batch(std::span<const ChartMutationOp> ops,
                                              std::optional<int32_t> preserve_time_ms,
                                              uint64_t expected_revision, void*) override {
                seen_ops.clear();
                for (const auto& op : ops) seen_ops.push_back(op.kind);
                last_preserve_ms = preserve_time_ms;
                last_expected_rev = expected_revision;
                return {true, 42u, {}};
            }
            std::vector<LiveNoteSnapshot> query_active_notes(int32_t, int32_t, bool, bool) const override {
                LiveNoteSnapshot n{};
                n.note_id = 7;
                n.kind = NoteKind::Tap;
                n.start_time_ms = 500;
                n.lane = 2.0f;
                return {n};
            }
            size_t draw_active_hitboxes(ArkNodeHandle node, int32_t, int32_t, float, bool) const override {
                const_cast<StubLiveChartPort*>(this)->draw_calls += 1;
                return node == 555u ? 3u : 0u;
            }
            std::optional<float> track_depth_at(int32_t time_ms, int32_t group, int32_t ref_ms) const override {
                if (group != 0) return std::nullopt;
                return static_cast<float>(time_ms - ref_ms) * 0.025f;
            }
        };

        class StubGameplaySandboxPort final : public IGameplaySandboxPort {
        public:
            bool frozen = false;
            int32_t frozen_ms = -1;
            bool finish_suppressed = false;
            bool blank = false;
            bool pending = false;
            bool exited = false;
            std::string last_spawn_song;
            int32_t spawn_frozen_ms = 0;

            bool spawn_sandbox(SandboxLaunchOptions opts, std::string*) override {
                last_spawn_song = opts.song_id;
                spawn_frozen_ms = opts.frozen_ms;
                pending = true;
                return true;
            }
            bool has_pending_sandbox() const override { return pending; }
            bool exit_sandbox() override {
                exited = true;
                return true;
            }
            bool set_blank_sandbox_mode(bool enabled) override {
                blank = enabled;
                return true;
            }
            bool is_blank_sandbox_mode() const noexcept override { return blank; }
            bool set_time_frozen(bool f, int32_t ms) override {
                frozen = f;
                frozen_ms = ms;
                return true;
            }
            bool is_time_frozen() const noexcept override { return frozen; }
            bool set_finish_suppressed(bool s) override {
                finish_suppressed = s;
                return true;
            }
            bool is_finish_suppressed() const noexcept override { return finish_suppressed; }
        };

        StubLiveChartPort chart_stub;
        StubGameplaySandboxPort sandbox_stub;
        TestLuaBindings bindings;
        bindings.gameplay = nullptr;
        bindings.live_chart_port = &chart_stub;
        bindings.gameplay_sandbox_port = &sandbox_stub;
        bindings.sandbox_mode = ARK_SANDBOX_OFFLINE;

        TestLuaHost host(bindings);
        ARK_CHECK(host.service<GameplayContext>() == nullptr);
        ARK_CHECK(host.service<ILiveChartPort>() == &chart_stub);
        ARK_CHECK(host.service<IGameplaySandboxPort>() == &sandbox_stub);

        std::string err;
        ARK_CHECK(host.execute_script("mod.chart_sandbox_probe", ARK_CAP_TIMELINE_CONTROL, R"LUA(
            assert(ark.game.has_hot_rebuild() == true)
            assert(ark.game.get_chart_doc(2002) == nil)
            assert(ark.game.get_chart_aff(2002) == nil)
            local doc = assert(ark.game.get_chart_doc(1001))
            assert(doc.revision == 41 and doc.audio_offset == 7 and #doc.events == 2)
            assert(assert(ark.game.get_chart_aff(1001)):find("AudioOffset:7") ~= nil)

            local notes = ark.game.get_active_notes(100, 900, false, true)
            assert(#notes == 1 and notes[1].note_id == 7 and notes[1].kind == "tap")
            assert(ark.game.draw_hitboxes(555, 100, 900, 2.0, true) == 3)
            assert(math.abs(ark.game.get_track_depth_at(1000, 0, 500) - 12.5) < 0.01)

            local ok1, r1 = ark.game.add_note({ type = "tap", time_ms = 800, lane = 3 },
                                              { expected_revision = 41, preserve_time_ms = 5000000000 })
            assert(ok1 and r1 == 42)
            local ok2, r2 = ark.game.update_note(1, { type = "tap", time_ms = 850, lane = 4 },
                                                 { preserve_time_ms = 123.5 })
            assert(ok2 and r2 == 42)
            local ok3, r3 = ark.game.remove_note(1, { preserve_time_ms = 750, expected_revision = 41 })
            assert(ok3 and r3 == 42)
            local ok4, r4 = ark.game.edit_chart({
                { op = "set_header", key = "AudioOffset", value = "12" },
                { op = "add", event = { type = "tap", time_ms = 900, lane = 1 } },
            }, { expected_revision = 41, preserve_time_ms = 600 })
            assert(ok4 and r4 == 42)

            -- Sandbox APIs routed exclusively through IGameplaySandboxPort
            assert(ark.game.set_time_frozen(true, 1200) == true and ark.game.is_time_frozen() == true)
            assert(ark.game.set_finish_suppressed(true) == true and ark.game.is_finish_suppressed() == true)
            assert(ark.game.set_blank_sandbox(true) == true and ark.game.is_blank_sandbox() == true)
            assert(ark.game.spawn_sandbox({ song_id = "sandbox_demo", difficulty = 2, blank = true, frozen_ms = 1.25 }) == true)
            assert(ark.game.has_pending_sandbox() == true)
            assert(ark.game.exit_sandbox() == true)
        )LUA", &err));
        if (!err.empty()) std::cerr << err << "\n";

        ARK_CHECK(chart_stub.draw_calls == 1u);
        ARK_CHECK(chart_stub.seen_ops.size() == 2u &&
                  chart_stub.seen_ops[0] == ChartMutationKind::SetHeader &&
                  chart_stub.seen_ops[1] == ChartMutationKind::AddEvent);
        ARK_CHECK(chart_stub.last_expected_rev == 41u);
        ARK_CHECK(chart_stub.last_preserve_ms.has_value() && *chart_stub.last_preserve_ms == 600);
        ARK_CHECK(sandbox_stub.frozen && sandbox_stub.frozen_ms == 1200);
        ARK_CHECK(sandbox_stub.finish_suppressed && sandbox_stub.blank && sandbox_stub.pending && sandbox_stub.exited);
        ARK_CHECK(sandbox_stub.last_spawn_song == "sandbox_demo");
        ARK_CHECK(sandbox_stub.spawn_frozen_ms == -1);

        // Also assert out-of-range / fractional preserve_time_ms is dropped rather than wrapped to 0
        ARK_CHECK(host.execute_script("mod.chart_sandbox_probe", ARK_CAP_TIMELINE_CONTROL, R"LUA(
            assert(ark.game.add_note({ type = "tap", time_ms = 950, lane = 2 }, { preserve_time_ms = 1e20 }))
        )LUA", &err));
        ARK_CHECK(!chart_stub.last_preserve_ms.has_value());
    }
}

ARK_REGISTER_TEST(runtime_contracts, test_lua_projection_layer_and_script_debug_port_isolation);
ARK_REGISTER_TEST(runtime_contracts, test_lua_projection_borrow_scope);
ARK_REGISTER_TEST(runtime_contracts, test_manifest_lua_registrar_table_and_narrow_gameplay_port);
ARK_REGISTER_TEST(runtime_contracts, test_narrow_live_chart_and_gameplay_sandbox_ports);

} // namespace ark::tests
