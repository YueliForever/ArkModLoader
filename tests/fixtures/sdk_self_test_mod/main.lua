-- ArkModLoader Tier-3 On-Device Automated SDK Self-Test Suite
-- Emits structured lines:
--   ARK_SDK_TEST|PASS|<phase>|<case>|<detail>
--   ARK_SDK_TEST|FAIL|<phase>|<case>|<detail>
--   ARK_SDK_TEST|PHASE_DONE|<phase>|passed=<p>|failed=<f>
-- Also persists JSON results to mod_data/ark.sdk_self_test.dat via ark.storage.

local AUTO_LAUNCH_GAMEPLAY = false

local report = {
    version = ark.get_version(),
    build_id = ark.get_build_id(),
    sandbox = ark.get_sandbox_mode(),
    phases = {},
    totals = { passed = 0, failed = 0 },
}

local function sanitize(s)
    s = tostring(s or "")
    s = s:gsub("[\r\n|]", " ")
    if #s > 180 then s = s:sub(1, 180) .. "..." end
    return s
end

local function run_phase(phase_name, cases)
    if report.phases[phase_name] then return end
    local pr = { passed = 0, failed = 0, cases = {} }
    for _, c in ipairs(cases) do
        local ok, detail = pcall(c.fn)
        if ok then
            pr.passed = pr.passed + 1
            report.totals.passed = report.totals.passed + 1
            local d = sanitize(detail or "ok")
            pr.cases[c.name] = { ok = true, detail = d }
            ark.log(string.format("ARK_SDK_TEST|PASS|%s|%s|%s", phase_name, c.name, d))
        else
            pr.failed = pr.failed + 1
            report.totals.failed = report.totals.failed + 1
            local d = sanitize(detail)
            pr.cases[c.name] = { ok = false, detail = d }
            ark.log("warn", string.format("ARK_SDK_TEST|FAIL|%s|%s|%s", phase_name, c.name, d))
        end
    end
    report.phases[phase_name] = pr
    ark.log(string.format("ARK_SDK_TEST|PHASE_DONE|%s|passed=%d|failed=%d",
        phase_name, pr.passed, pr.failed))
    pcall(function()
        if ark.storage and ark.json then
            ark.storage.set("last_report", ark.json.encode(report))
            ark.storage.save()
        end
    end)
end

-- ============================================================================
-- PHASE 1: Boot-time / non-GL SDK subsystems
-- ============================================================================
run_phase("boot", {
    {
        name = "core_identity_and_sandbox",
        fn = function()
            local ver = ark.get_version()
            local bid = ark.get_build_id()
            local sb = ark.get_sandbox_mode()
            assert(type(ver) == "string" and #ver > 0, "empty loader version")
            assert(type(bid) == "string", "build_id not string")
            assert(sb == "offline", "expected offline sandbox due to timeline_control, got " .. tostring(sb))
            return string.format("ver=%s sb=%s bid_len=%d", ver, sb, #bid)
        end,
    },
    {
        name = "namespaces_present",
        fn = function()
            local required = {
                "vfs", "charts", "anomaly", "ui", "fx", "settings", "mod_settings", "audio",
                "game", "scenes", "storage", "notes", "catalog", "aff",
                "unlocks", "song_select", "play", "history", "profile",
                "results", "story", "world", "net", "events", "registry",
                "hooks", "ipc", "mods", "chart_pipeline", "input_pipeline",
                "gfx", "live_art", "i18n", "theme", "platform", "json", "partners",
                "modes", "replay",
            }
            for _, ns in ipairs(required) do
                assert(type(ark[ns]) == "table", "missing namespace ark." .. ns)
            end
            assert(type(ark.ui.tree) == "table", "missing ark.ui.tree")
            assert(type(ark.ui.csb) == "table", "missing ark.ui.csb")
            return string.format("%d namespaces present", #required + 2)
        end,
    },
    {
        name = "json_roundtrip_and_invalid_reject",
        fn = function()
            local obj = { a = 42, b = "hello世界", c = true, arr = { 1, 2, 3 } }
            local s = assert(ark.json.encode(obj))
            local d = assert(ark.json.decode(s))
            assert(d.a == 42 and d.b == "hello世界" and d.c == true and d.arr[3] == 3)
            local bad_ok = pcall(ark.json.decode, "{broken json")
            assert(not bad_ok or ark.json.decode("{broken json") == nil, "invalid json should fail or return nil")
            return "roundtrip ok"
        end,
    },
    {
        name = "storage_roundtrip",
        fn = function()
            ark.storage.set("_selftest_str", "ark_ok")
            ark.storage.set_num("_selftest_num", 3.5)
            ark.storage.set_bool("_selftest_bool", true)
            assert(ark.storage.get("_selftest_str") == "ark_ok")
            assert(math.abs(ark.storage.get_num("_selftest_num") - 3.5) < 1e-4)
            assert(ark.storage.get_bool("_selftest_bool") == true)
            ark.storage.remove("_selftest_str")
            ark.storage.remove("_selftest_num")
            ark.storage.remove("_selftest_bool")
            assert(ark.storage.get("_selftest_str") == nil)
            return "kv roundtrip & cleanup ok"
        end,
    },
    {
        name = "settings_clamp_nan_and_callbacks",
        fn = function()
            assert(ark.settings.add_toggle("ark.sdk_self_test.t1", "custom", "SelfTest Toggle", "", { "Off", "On" }, 0))
            assert(ark.settings.add_slider("ark.sdk_self_test.s1", "custom", "SelfTest Slider", "", 0.0, 2.0, 1.0))
            local seen = 0
            local sub = ark.settings.on_change("ark.sdk_self_test.t1", function(id, opt, fval)
                if id == "ark.sdk_self_test.t1" and opt == 1 then seen = seen + 1 end
            end)
            assert(ark.settings.set_option("ark.sdk_self_test.t1", 99))
            assert(ark.settings.get_option("ark.sdk_self_test.t1") == 1, "toggle did not clamp to 1")
            assert(seen >= 1, "settings change listener did not fire")
            assert(ark.settings.set_float("ark.sdk_self_test.s1", 5.0))
            assert(math.abs(ark.settings.get_float("ark.sdk_self_test.s1") - 2.0) < 1e-4, "slider did not clamp to max")
            local nan_ok = ark.settings.set_float("ark.sdk_self_test.s1", 0 / 0)
            assert(not nan_ok, "slider accepted NaN!")
            assert(math.abs(ark.settings.get_float("ark.sdk_self_test.s1") - 2.0) < 1e-4, "NaN corrupted slider value!")
            -- Reset to defaults
            ark.settings.set_option("ark.sdk_self_test.t1", 0)
            ark.settings.set_float("ark.sdk_self_test.s1", 1.0)
            -- Verify separate private per-mod settings API (ark.mod_settings)
            assert(ark.mod_settings.add_category("general", "General", 10))
            assert(ark.mod_settings.add_category("advanced", "Advanced", 20))
            assert(ark.mod_settings.add_toggle("ms.t1", "general", "Private Toggle", "", { "Off", "On" }, 0))
            assert(ark.mod_settings.add_slider("ms.s1", "advanced", "Private Slider", "", 0.0, 2.0, 0.5))
            assert(ark.mod_settings.has_config(), "has_config should be true after registration")
            assert(ark.settings.get_option("ms.t1") == nil, "mod_settings leaked into native ark.settings")
            assert(ark.mod_settings.set_option("ms.t1", 1))
            assert(ark.mod_settings.get_option("ms.t1") == 1)
            assert(ark.mod_settings.set_float("ms.s1", 1.5))
            assert(math.abs(ark.mod_settings.get_float("ms.s1") - 1.5) < 1e-4)
            assert(#ark.mod_settings.list_categories() == 2)
            assert(#ark.mod_settings.list_items() == 2)
            ark.mod_settings.set_option("ms.t1", 0)
            ark.mod_settings.set_float("ms.s1", 0.5)
            return string.format("clamp+nan+listener+mod_settings ok sub=%s", tostring(sub))
        end,
    },
    {
        name = "registry_and_host_profile",
        fn = function()
            local hp = assert(ark.registry.host_profile())
            assert(type(hp.platform) == "string" and #hp.platform > 0)
            assert(type(hp.capability_statuses) == "table", "missing host_profile.capability_statuses")
            local cam_cs = assert(hp.capability_statuses["gameplay_camera"], "missing gameplay_camera status")
            local mesh_cs = assert(hp.capability_statuses["track_mesh_3d"], "missing track_mesh_3d status")
            if not hp.safe_mode then
                assert(cam_cs.active == true, "gameplay_camera inactive: " .. tostring(cam_cs.reason))
                assert(mesh_cs.active == true, "track_mesh_3d inactive: " .. tostring(mesh_cs.reason))
                assert(type(cam_cs.missing_bindings) == "table" and #cam_cs.missing_bindings == 0,
                    "gameplay_camera missing bindings")
                assert(type(mesh_cs.missing_bindings) == "table" and #mesh_cs.missing_bindings == 0,
                    "track_mesh_3d missing bindings")
                assert(type(cam_cs.missing_prerequisites) == "table" and #cam_cs.missing_prerequisites == 0,
                    "gameplay_camera missing prerequisites")
                assert(type(mesh_cs.missing_prerequisites) == "table" and #mesh_cs.missing_prerequisites == 0,
                    "track_mesh_3d missing prerequisites")
            end
            local scenes = ark.registry.list("scene")
            local hooks = ark.registry.list("hook_point")
            assert(type(scenes) == "table" and type(hooks) == "table")
            local qid = assert(ark.registry.register("selftest_kind", "probe_item", { description = "probe" }))
            assert(ark.registry.has("selftest_kind", qid), "registered qid not found: " .. tostring(qid))
            assert(ark.registry.unregister("selftest_kind", qid), "unregister qid failed: " .. tostring(qid))
            assert(not ark.registry.has("selftest_kind", qid), "unregistered qid still present")
            return string.format("platform=%s inline=%s scenes=%d hooks=%d cam=%s(%d/%d) mesh3d=%s(%d/%d)",
                hp.platform, tostring(hp.inline_hooks_available), #scenes, #hooks,
                tostring(cam_cs.active), tonumber(cam_cs.satisfied_bindings or 0), tonumber(cam_cs.required_bindings or 0),
                tostring(mesh_cs.active), tonumber(mesh_cs.satisfied_bindings or 0), tonumber(mesh_cs.required_bindings or 0))
        end,
    },
    {
        name = "mods_bus_and_exports",
        fn = function()
            local got_topic, got_sender, got_payload = nil, nil, nil
            local sid = ark.mods.on_event("sdk_selftest_ping", function(ev_topic, sender, payload)
                got_topic = ev_topic
                got_sender = sender
                got_payload = payload
            end)
            ark.mods.emit("sdk_selftest_ping", "pong_42")
            ark.mods.off_event(sid)
            assert(got_topic == "sdk_selftest_ping" and got_payload == "pong_42",
                string.format("mod_bus mismatch: topic=%s sender=%s payload=%s",
                    tostring(got_topic), tostring(got_sender), tostring(got_payload)))
            local api_qid = assert(ark.mods.export("sdk_selftest_api", { ping = function() return 7 end }))
            assert(ark.mods.has_api(api_qid), "has_api false for " .. tostring(api_qid))
            local api = ark.mods.require(api_qid)
            assert(api and api.ping() == 7, "require/call failed for " .. tostring(api_qid))
            assert(ark.mods.unexport("sdk_selftest_api"))
            return "mod_bus+export ok"
        end,
    },
    {
        name = "hook_arbitration_contract",
        fn = function()
            local pts = ark.hooks.list_points()
            assert(type(pts) == "table" and #pts > 0, "no registered hook points")
            local target_pt = pts[1].id
            local obs_seen = false
            local oh, oerr = ark.hooks.observe(target_pt, function() obs_seen = true end, 0)
            assert(type(oh) == "number" and oh > 0, "hooks.observe failed on " .. tostring(target_pt) .. ": " .. tostring(oerr))
            ark.hooks.dispatch_observers(target_pt, { x = 1 })
            assert(ark.hooks.release(oh), "hooks.release failed")
            assert(obs_seen, "hook observer did not fire on " .. tostring(target_pt))
            return string.format("points=%d observe/release ok (%s)", #pts, target_pt)
        end,
    },
    {
        name = "aff_parse_serialize_roundtrip",
        fn = function()
            local sample = "AudioOffset:0\n-\ntiming(0,150.00,4.00);\n(1000,1);\nhold(1500,2000,2);\narc(2500,3000,0.00,1.00,s,1.00,0.50,0,none,false)[arctap(2750)];\n"
            local ast = assert(ark.aff.parse(sample))
            local out = assert(ark.aff.serialize(ast))
            local ast2 = assert(ark.aff.parse(out))
            assert(ast2 ~= nil and #out > 20)
            return string.format("serialized_len=%d", #out)
        end,
    },
    {
        name = "audio_service_and_sfx_resolver",
        fn = function()
            local ready = ark.audio.is_ready()
            local sfx_hook = ark.audio.has_sfx_hook()
            local rid = ark.audio.add_sfx_resolver(function(raw)
                if raw == "songs/_selftest_nonexistent/hit.ogg" then
                    return "/tmp/_selftest_rewritten.ogg"
                end
                return nil
            end, 10)
            assert(type(rid) == "number" and rid > 0, "add_sfx_resolver returned invalid id")
            assert(ark.audio.remove_sfx_resolver(rid), "remove_sfx_resolver failed")
            return string.format("ready=%s sfx_hook=%s resolver_id=%d", tostring(ready), tostring(sfx_hook), rid)
        end,
    },
    {
        name = "specialscene_json_and_traversal_reject",
        fn = function()
            local good = '{"version":1,"on_setup":[{"op":"show_hud","enabled":true}],"events":[{"at_ms":0,"actions":[{"op":"lua_action","key":"selftest"}]}]}'
            local ok, err = ark.anomaly.load_specialscene_json("_selftest_song", good)
            assert(ok, "valid specialscene failed: " .. tostring(err))
            assert(ark.anomaly.unregister_specialscene("_selftest_song"))
            local bad = '{"version":1,"on_setup":[{"op":"set_background","file":"../../etc/passwd"}]}'
            local bad_ok = ark.anomaly.load_specialscene_json("_selftest_bad", bad)
            assert(not bad_ok, "path traversal was NOT rejected in specialscene!")
            return "parse+unregister+traversal_reject ok"
        end,
    },
    {
        name = "i18n_theme_partners_story_world_net_probes",
        fn = function()
            -- I18n
            local i_st = assert(ark.i18n.status())
            ark.i18n.set("_selftest.key", "SelfTestVal")
            assert(ark.i18n.lookup("_selftest.key") == "SelfTestVal")
            ark.i18n.remove("_selftest.key")
            -- Theme
            local themes = ark.theme.list()
            assert(type(themes) == "table")
            -- Partners
            local p_st = assert(ark.partners.status())
            assert(type(p_st) == "table")
            -- Story
            local vn_st = assert(ark.story.native_vn_status())
            assert(type(vn_st) == "table")
            -- World
            local w_st = assert(ark.world.get_presentation_state())
            assert(type(w_st) == "table")
            -- Net
            local n_st = assert(ark.net.diagnostics())
            assert(type(n_st) == "table")
            -- Platform & Live Catalog v1.1 API surface
            local pl_st = assert(ark.platform.status())
            assert(type(pl_st) == "table")
            assert(type(ark.platform.ensure_import_dropzone) == "function")
            assert(type(ark.platform.validate_import_media) == "function")
            local lc_st = assert(ark.catalog.live_status())
            assert(type(lc_st.index_swaps) == "number")
            assert(type(ark.catalog.hot_register_songs) == "function")
            assert(type(ark.catalog.hot_unregister_songs) == "function")
            -- Chart & Input pipelines
            local cp_st = assert(ark.chart_pipeline.status())
            local ip_st = assert(ark.input_pipeline.status())
            assert(type(cp_st) == "table" and type(ip_st) == "table")
            return string.format("i18n_ready=%s vn_hooks=%d/17 net_obs=%s",
                tostring(i_st.ready or ark.i18n.is_ready()),
                tonumber(vn_st.hooked_vn_command_classes or 0),
                tostring(ark.net.has_native_observer()))
        end,
    },
    {
        name = "world_m3_2_probe",
        fn = function()
            assert(ark.world.register_chapter({ id = "st_ch", title = "SelfTest Chapter" }))
            assert(ark.world.register_map({
                id = "st_map", chapter_id = "st_ch", title = "SelfTest Map",
                steps = {
                    { required_steps = 5.0 },
                    { required_steps = 8.0, reward = { id = "st_rew", label = "Badge" } },
                },
            }))
            assert(ark.world.select_chapter("st_ch"))
            assert(ark.world.select_map("st_map"))
            assert(ark.world.select_step(0))
            local step_val = ark.world.compute_step({
                map_id = "st_map", step_index = 0, song_id = "sayonarahatsukoi",
                difficulty = 0, score = 9800000, cleared = true, partner_step_stat = 50.0,
            })
            assert(type(step_val) == "number" and step_val > 0, "compute_step invalid: " .. tostring(step_val))
            local prog = assert(ark.world.get_progress("st_map"))
            assert(type(prog) == "table")
            assert(ark.world.reset_progress("st_map"))
            return string.format("step=%.2f map_pres_active=%s",
                step_val, tostring(ark.world.get_presentation_state().active))
        end,
    },
    {
        name = "net_m3_3_probe",
        fn = function()
            local ok, err = ark.net.register_mock(
                { endpoint = "selftest", method = "GET", path = "/ping" },
                { status = 200, body = "ark_pong" }
            )
            assert(ok, "net.register_mock failed: " .. tostring(err))
            local rid, rerr = ark.net.request({ endpoint = "selftest", method = "GET", path = "/ping" })
            assert(type(rid) == "number" and rid > 0, "net.request failed: " .. tostring(rerr))
            local resp, st = ark.net.poll(rid)
            assert(type(resp) == "table" and resp.status == 200 and resp.body == "ark_pong",
                "net.poll mismatch: st=" .. tostring(st))
            local has_obs = ark.net.has_native_observer()
            local nd = assert(ark.net.native_diagnostics(), "native_diagnostics returned nil")
            assert(type(nd) == "table")
            return string.format("mock_200=ok native_obs=%s native_records=%d", tostring(has_obs), #nd)
        end,
    },
    {
        name = "story_m6_3_native_vn_and_graph_probe",
        fn = function()
            local st = assert(ark.story.native_vn_status())
            assert(st.story_hooks_installed == true, "Story/VN VTable hooks not installed")
            local bid = ark.get_build_id()
            local hp = ark.registry.host_profile()
            if bid == "74c3213a586506c8178cce7b5e21e6abe2cc01df" and not (hp and hp.safe_mode) then
                assert(st.hooked_vn_command_classes == 17,
                    "expected 17 VNScript* hooks, got " .. tostring(st.hooked_vn_command_classes))
            end
            assert(ark.story.mount_vn_script_text("_selftest.vn", "say SelfTest\n", 5))
            assert(ark.story.register_vn_script_override("_selftest_target.vn", "_selftest.vn"))
            local mounted = ark.story.list_vn_assets("ark.sdk_self_test")
            assert(type(mounted) == "table" and #mounted >= 1, "mounted VN script not listed")
            assert(ark.story.register_route({ id = "st_route", title = "ST Route" }))
            assert(ark.story.register_act({ id = "st_act", route_id = "st_route", title = "ST Act" }))
            assert(ark.story.register_entry({
                id = "st_ep1", act_id = "st_act", title = "ST Ep1", script = "Hikari: SelfTest\n",
            }))
            assert(ark.story.register_character_tab({
                id = "st_tab", name = "Hikari", route_id = "st_route", entry_ids = { "st_ep1" }, order = 1,
            }))
            assert(ark.story.set_graph_layout("st_ep1", 0.35, 0.55, "main"))
            assert(ark.story.set_var("ark.sdk_self_test.v", "ok"))
            assert(ark.story.get_var("ark.sdk_self_test.v") == "ok")
            assert(ark.story.eval_condition("ark.sdk_self_test.v == ok"))
            return string.format("vn_cmds=%d/17 mounted=%d graph_layout=ok",
                st.hooked_vn_command_classes, #mounted)
        end,
    },
    {
        name = "custom_scene_factory_m4_1_probe",
        fn = function()
            local qid, err = ark.scenes.register_type("st_custom_scene", {
                objects = { "Panel" },
            })
            assert(qid, "scenes.register_type failed: " .. tostring(err))
            local types = ark.scenes.list_types()
            local found = false
            for _, t in ipairs(types) do
                if t.id == qid then found = true break end
            end
            assert(found, "registered scene type missing from list_types")
            assert(ark.scenes.unregister_type(qid), "scenes.unregister_type failed")
            return "scene_type=" .. tostring(qid)
        end,
    },
    {
        name = "modes_and_replay_m6_5_probe",
        fn = function()
            assert(ark.modes.is_ready(), "ark.modes not ready")
            assert(ark.replay.is_ready(), "ark.replay not ready")
            local mods = ark.modes.list_modifiers()
            assert(type(mods) == "table" and #mods >= 7, "expected >=7 builtin modifiers")
            local ok, err = ark.modes.register_course({
                id = "ark.sdk_self_test:probe_course",
                title = "SelfTest Course",
                stages = { { song_id = "sayonarahatsukoi", difficulty = 0 } },
            })
            assert(ok, "register_course failed: " .. tostring(err))
            assert(ark.modes.unregister_course("ark.sdk_self_test:probe_course"))
            local r_ok, r_err = ark.replay.start_recording("_selftest_song", 0, 1)
            assert(r_ok, "replay.start_recording failed: " .. tostring(r_err))
            local sum = assert(ark.replay.stop_recording(false), "replay.stop_recording returned nil")
            assert(sum.song_id == "_selftest_song")
            return string.format("modifiers=%d course+replay roundtrip ok", #mods)
        end,
    },
})

-- ============================================================================
-- PHASE 2: GL Ready & MainMenuScene live Cocos2d-x / UI / FX / GFX / LiveArt
-- ============================================================================
ark.events.on_gl_ready(function()
    run_phase("gl_ready", {
        {
            name = "visible_rect_valid",
            fn = function()
                local ox, oy, vw, vh = ark.ui.get_visible_rect()
                local sw, sh = ark.ui.get_visible_size()
                assert(vw > 100 and vh > 100, string.format("invalid visible_rect %.1fx%.1f", vw, vh))
                assert(sw > 100 and sh > 100, string.format("invalid visible_size %.1fx%.1f", sw, sh))
                return string.format("rect=(%.1f,%.1f %.1fx%.1f) aspect=%.3f", ox, oy, vw, vh, vw / vh)
            end,
        },
        {
            name = "catalog_loaded",
            fn = function()
                local packs = ark.catalog.list_packs()
                local songs = ark.catalog.list_songs()
                local live = ark.catalog.live_status()
                assert(type(packs) == "table" and type(songs) == "table")
                return string.format("packs=%d songs=%d live_hooks=%s",
                    #packs, #songs, tostring(live and live.hooks_installed))
            end,
        },
        {
            name = "gfx_and_live_art_status",
            fn = function()
                local gs = assert(ark.gfx.status())
                local ls = assert(ark.live_art.status())
                local backends = ark.live_art.list_backends()
                assert(type(gs) == "table" and type(ls) == "table" and type(backends) == "table")
                return string.format("gfx_ready=%s live_art_ready=%s backends=%d",
                    tostring(ark.gfx.is_ready()), tostring(ark.live_art.is_ready()), #backends)
            end,
        },
    })
end)

local function test_main_menu(root)
    run_phase("main_menu", {
        {
            name = "root_handle_and_ui_tree",
            fn = function()
                assert(ark.ui.is_valid(root), "MainMenuScene root handle invalid")
                local running = ark.ui.tree.running_scene()
                local children = ark.ui.tree.children(root)
                assert(type(children) == "table" and #children > 0, "MainMenuScene has 0 children in ui.tree")
                local info = ark.ui.tree.inspect(root)
                assert(type(info) == "table", "ui.tree.inspect(root) failed")
                return string.format("root=%d running=%d children=%d", root, running, #children)
            end,
        },
        {
            name = "node_create_mutate_stale_handle_and_cleanup",
            fn = function()
                local ox, oy, vw, vh = ark.ui.get_visible_rect()
                local cx, cy = ox + vw * 0.5, oy + vh * 0.5
                local container = ark.ui.tree.create_container(root, 900)
                assert(container ~= 0 and ark.ui.is_valid(container), "create_container failed")
                assert(ark.ui.set_pos(container, cx, cy))
                local px, py = ark.ui.get_pos(container)
                assert(math.abs(px - cx) < 0.5 and math.abs(py - cy) < 0.5, "get_pos mismatch")
                assert(ark.ui.set_scale(container, 1.25, 0.75))
                local sx, sy = ark.ui.get_scale(container)
                assert(math.abs(sx - 1.25) < 1e-3 and math.abs(sy - 0.75) < 1e-3, "get_scale mismatch")
                assert(ark.ui.set_z(container, 901))
                assert(ark.ui.get_z(container) == 901, "get_z mismatch")

                local lbl = ark.ui.create_label(container, "SDK SelfTest 测试", 0.5, 1)
                assert(lbl ~= 0 and ark.ui.is_valid(lbl), "create_label failed")
                assert(ark.ui.set_text(lbl, "SDK Updated"))
                assert(ark.ui.set_color(lbl, 240, 240, 255))
                assert(ark.ui.set_opacity(lbl, 200))

                local dn = ark.ui.create_draw_node(container, 2)
                assert(dn ~= 0 and ark.ui.is_valid(dn), "create_draw_node failed")
                assert(ark.ui.draw_solid_rect(dn, -20, -10, 40, 20, 60, 180, 255, 180))
                assert(ark.ui.draw_line(dn, -20, 0, 20, 0, 2.0, 255, 255, 255, 255))
                assert(ark.ui.draw_circle(dn, 0, 0, 8, 255, 220, 80, 200, 16))
                assert(ark.ui.draw_clear(dn))

                local bid = ark.ui.register_button(container, false, function() end)
                assert(bid ~= 0, "register_button failed")
                assert(ark.ui.unregister_button(bid), "unregister_button failed")

                -- Tween valid + NaN rejection
                local tw = ark.fx.fade(lbl, 100, 255, 0.2, "out_quad", 0.0)
                assert(tw ~= 0, "fx.fade failed")
                local bad_tw = ark.fx.move(lbl, 0 / 0, 100, 0.2)
                assert(bad_tw == 0, "fx.move accepted NaN coordinates!")
                ark.fx.cancel_node(lbl)

                -- Remove & verify stale handle rejection
                assert(ark.ui.remove(container), "ark.ui.remove failed")
                assert(not ark.ui.is_valid(container), "removed handle still reported valid")
                assert(not ark.ui.set_pos(container, 0, 0), "stale handle accepted set_pos!")
                return "container+label+drawnode+button+fx+stale_reject ok"
            end,
        },
        {
            name = "dialog_panel_non16x9_centering",
            fn = function()
                local ox, oy, vw, vh = ark.ui.get_visible_rect()
                local panel = ark.ui.create_dialog_panel(root, "SelfTest", 910)
                assert(panel ~= 0 and ark.ui.is_valid(panel), "create_dialog_panel failed")
                local px, py = ark.ui.get_pos(panel)
                local pw, ph = ark.ui.get_content_size(panel)
                local ax, ay = ark.ui.get_anchor(panel)
                pw, ph = (pw and pw > 1) and pw or 1280.0, (ph and ph > 1) and ph or 720.0
                ax, ay = ax or 0.0, ay or 0.0
                local cx = px + (0.5 - ax) * pw
                local cy = py + (0.5 - ay) * ph
                local expected_cx, expected_cy = ox + vw * 0.5, oy + vh * 0.5
                local dx, dy = math.abs(cx - expected_cx), math.abs(cy - expected_cy)
                ark.ui.remove(panel)
                assert(dx < 2.0 and dy < 2.0,
                    string.format("dialog panel off-center: center=(%.1f,%.1f) pos=(%.1f,%.1f) sz=(%.0f,%.0f) anc=(%.2f,%.2f) expected=(%.1f,%.1f)",
                        cx, cy, px, py, pw, ph, ax, ay, expected_cx, expected_cy))
                return string.format("center=(%.1f,%.1f) sz=(%.0f,%.0f) err=(%.2f,%.2f)", cx, cy, pw, ph, dx, dy)
            end,
        },
        {
            name = "csb_recent_loads_probe",
            fn = function()
                local loads = ark.ui.csb.recent_loads()
                assert(type(loads) == "table")
                return string.format("recent_csb_loads=%d", #loads)
            end,
        },
    })
end

-- ============================================================================
-- PHASE 3: SongSelectScene live probes
-- ============================================================================
local function test_song_select(root)
    run_phase("song_select", {
        {
            name = "song_select_active_and_queries",
            fn = function()
                assert(ark.ui.is_valid(root), "SongSelectScene root invalid")
                local active = ark.song_select.is_active()
                local sel = ark.song_select.get_selection()
                local packs = ark.song_select.get_visible_packs()
                local songs = ark.song_select.get_visible_songs()
                local native_vis = ark.song_select.is_native_ui_visible()
                assert(type(packs) == "table" and type(songs) == "table")
                return string.format("active=%s native_vis=%s packs=%d songs=%d sel=%s",
                    tostring(active), tostring(native_vis), #packs, #songs,
                    tostring(sel and sel.song_id or "nil"))
            end,
        },
        {
            name = "song_select_ui_tree_children",
            fn = function()
                local ch = ark.ui.tree.children(root)
                assert(type(ch) == "table" and #ch > 0, "SongSelectScene has 0 children")
                return string.format("children=%d", #ch)
            end,
        },
    })
end

-- ============================================================================
-- PHASE 4: GameScene live probes (after ~30 frames so audio & notes are live)
-- ============================================================================
local active_game_root = nil
local game_elapsed_sec = 0.0
local pending_auto_launch_sec = -1.0
local auto_launch_triggered = false
local practice_probe
local practice_setup_error
local practice_quit_requested = false
local practice_return_root
local practice_return_elapsed = 0.0

local function test_gameplay(root, state)
    run_phase("gameplay", {
        {
            name = "game_scene_handles_and_identity",
            fn = function()
                assert(ark.game.is_active(), "ark.game.is_active() is false inside GameScene")
                local sc = assert(ark.game.get_scene(root), "ark.game.get_scene(root) returned nil")
                assert(sc.root == root and ark.ui.is_valid(sc.hud), "invalid GameScene hud handle")
                assert(ark.ui.is_valid(sc.track), "invalid GameScene track handle")
                assert(sc.chart and type(sc.chart.song_id) == "string" and #sc.chart.song_id > 0,
                    "missing chart.song_id")
                return string.format("song=%s diff=%d hud=%d track=%d",
                    sc.chart.song_id, sc.chart.difficulty or -1, sc.hud, sc.track)
            end,
        },
        {
            name = "offline_sandbox_not_saved_protection",
            fn = function()
                assert(ark.get_sandbox_mode() == "offline", "sandbox not offline in GameScene")
                local ns = ark.game.get_not_saved_state()
                assert(type(ns) == "table", "get_not_saved_state returned non-table")
                assert(ns.online_submit_blocked == true, "online_submit_blocked expected true in offline sandbox")
                return string.format("not_saved=%s builders=%d submit_blocked=%s",
                    tostring(ns.not_saved), tonumber(ns.builders_hooked or 0), tostring(ns.online_submit_blocked))
            end,
        },
        {
            name = "timeline_projection_and_notes",
            fn = function()
                local tl = ark.game.timeline_ready()
                local tms = ark.game.get_time_ms()
                local hp = ark.game.get_hp()
                local tel = assert(ark.game.get_telemetry())
                local px, py, vis = ark.game.project_world_to_screen(0, 0, 0)
                local notes = ark.game.get_active_notes(200, 3000, false, true)
                assert(type(notes) == "table")
                assert(type(tel) == "table")
                -- Non-destructive clock rate, scroll preserve & relaunch state roundtrip
                assert(ark.game.set_clock_rate(1.0))
                assert(math.abs(ark.game.get_clock_rate() - 1.0) < 1e-3)
                assert(ark.game.set_preserve_scroll_speed(false))
                assert(ark.game.get_preserve_scroll_speed() == false)
                assert(type(ark.game.is_relaunching) == "function")
                assert(ark.game.is_relaunching() == false, "is_relaunching expected false during active play")
                return string.format("tl=%s t=%dms hp=%.1f proj=(%.1f,%.1f,%s) notes=%d",
                    tostring(tl), tms, hp, px or 0, py or 0, tostring(vis), #notes)
            end,
        },
        {
            name = "scene_handle_properties_and_readonly_guard",
            fn = function()
                local bound = assert(ark.scenes.of(root), "ark.scenes.of(root) nil")
                assert(bound.valid and bound.root == root and bound.HUD.valid)
                local orig = bound.HUD.artist
                if type(orig) == "string" and #orig > 0 then
                    bound.HUD.artist = orig .. " [T]"
                    assert(bound.HUD.artist == orig .. " [T]", "HUD.artist write failed")
                    bound.HUD.artist = orig
                    assert(bound.HUD.artist == orig, "HUD.artist restore failed")
                end
                local ro_ok = pcall(function() bound.Chart.artist = "forbidden" end)
                assert(not ro_ok, "read-only Chart.artist allowed mutation!")
                return "SceneHandle HUD roundtrip + Chart RO guard ok"
            end,
        },
        {
            name = "audio_length_in_gameplay",
            fn = function()
                local len = ark.audio.get_length_ms()
                assert(type(len) == "number", "get_length_ms not number")
                return string.format("bgm_len_ms=%d", len)
            end,
        },
        {
            name = "m4_1_note_pipeline_live_handles_and_render_transform",
            fn = function()
                local notes = ark.game.get_active_notes(500, 10000, true, true)
                assert(type(notes) == "table", "get_active_notes not table")
                local live_checked = 0
                for _, n in ipairs(notes) do
                    if n.handle and n.handle > 0 then
                        assert(ark.notes.is_live(n.handle), "active note handle reported not live")
                        live_checked = live_checked + 1
                        if live_checked >= 3 then break end
                    end
                end
                local tid = ark.notes.add_render_transform(0, function(ctx)
                    return { alpha = ctx.alpha }
                end)
                assert(type(tid) == "number" and tid > 0, "add_render_transform failed")
                assert(ark.notes.remove_render_transform(tid), "remove_render_transform failed")
                if ark.game.get_time_ms() >= 1000 then
                    assert(live_checked >= 1, "expected >=1 live note handle at t=" .. tostring(ark.game.get_time_ms()))
                end
                return string.format("notes=%d live_checked=%d render_xf_id=%d", #notes, live_checked, tid)
            end,
        },
        {
            name = "m4_2_track_lanes_3d_mesh_and_raycast",
            fn = function()
                local sc = assert(ark.game.get_scene(root))
                local lane = ark.game.register_track_lane(sc.track, "st_left", {
                    origin = { x = -1050.0, y = 0.0, z = 0.0 },
                    width = 400.0, tilt_deg = -25.0, min_z = -500.0, max_z = 500.0,
                })
                assert(type(lane) == "number" and lane > 0, "register_track_lane failed")
                local quad = assert(ark.game.get_track_lane_quad(lane), "get_track_lane_quad failed")
                assert(#quad == 4, "expected 4 lane quad corners")
                local tris = {
                    { x = -200, z = -500, r = 60, g = 180, b = 240, a = 180 },
                    { x =  200, z = -500, r = 60, g = 180, b = 240, a = 180 },
                    { x = -200, z =  500, r = 60, g = 180, b = 240, a = 64  },
                    { x =  200, z = -500, r = 60, g = 180, b = 240, a = 180 },
                    { x =  200, z =  500, r = 60, g = 180, b = 240, a = 64  },
                    { x = -200, z =  500, r = 60, g = 180, b = 240, a = 64  },
                }
                assert(ark.game.set_track_lane_mesh(lane, tris), "set_track_lane_mesh failed")
                local px, py, vis = ark.game.project_world_to_screen(-1050.0, 0.0, 0.0)
                local pick_ok = false
                if vis then
                    local hit = ark.game.pick_track_lane(px, py)
                    assert(hit and hit.lane == lane, "pick_track_lane missed projected lane center")
                    pick_ok = true
                end
                local m3d = ark.game.register_mesh_3d(sc.track, "st_mesh3d")
                assert(type(m3d) == "number" and m3d > 0, "register_mesh_3d failed")
                local v3d = {
                    { x = -1250, y = 0, z = -500, r = 80, g = 210, b = 255, a = 200 },
                    { x = -1200, y = 35, z = -500, r = 255, g = 255, b = 255, a = 220 },
                    { x = -1200, y = 35, z = 500, r = 80, g = 210, b = 255, a = 90 },
                }
                assert(ark.game.set_mesh_3d(m3d, v3d), "set_mesh_3d failed")
                local cam_mask = ark.game.get_track_camera_mask()
                assert(type(cam_mask) == "number" and cam_mask > 0, "invalid get_track_camera_mask: " .. tostring(cam_mask))
                local chart_rev = ark.game.get_chart_revision(root)
                assert(type(chart_rev) == "number" and chart_rev >= 0, "invalid get_chart_revision: " .. tostring(chart_rev))
                assert(ark.game.unregister_mesh_3d(m3d), "unregister_mesh_3d failed")
                assert(ark.game.unregister_track_lane(lane), "unregister_track_lane failed")
                return string.format("lane=%d quad=4 pick_ok=%s vis=%s mesh3d=%d cam_mask=%d rev=%d",
                    lane, tostring(pick_ok), tostring(vis), m3d, cam_mask, chart_rev)
            end,
        },
        {
            name = "phase1_native_practice_controls",
            fn = function()
                local caps = assert(ark.registry.host_profile()).capability_statuses
                for _, name in ipairs({
                    "gameplay_no_fail", "gameplay_score_suppression", "gameplay_burst_suppression",
                    "gameplay_hit_sfx_suppression", "gameplay_arc_mesh_rewind", "scheduled_chart_sfx",
                }) do
                    local status = assert(caps[name], "missing capability " .. name)
                    assert(status.active, name .. " inactive: " .. tostring(status.reason))
                end
                local original_no_fail = ark.game.is_no_fail()
                assert(ark.game.set_no_fail(true) and ark.game.is_no_fail(), "native No-Fail enable failed")
                assert(ark.game.set_judgement_suppressed(true), "native judgement gates enable failed")
                assert(ark.game.set_judgement_suppressed(false, { suppress_burst = true }),
                    "independent native burst gate failed")
                assert(ark.game.set_judgement_suppressed(false), "native judgement gates restore failed")
                assert(ark.game.set_no_fail(false) and ark.game.is_no_fail() == original_no_fail,
                    "native No-Fail restore failed")
                assert(ark.game.get_not_saved_state().not_saved, "native controls did not latch NOT SAVED")
                return "native bindings active; No-Fail and judgement gates round trip; NOT SAVED latched"
            end,
        },
        {
            name = "m2_2_seek_rewind_freeze_and_meta_switch",
            fn = function()
                assert(ark.game.set_time_frozen(true), "set_time_frozen(true) failed")
                assert(ark.game.is_time_frozen() == true, "is_time_frozen expected true")
                assert(ark.game.set_clock_rate(0.5), "set_clock_rate(0.5) failed")
                assert(ark.game.seek(12000, true, false), "forward seek(12000) failed")
                assert(ark.game.set_clock_rate(1.5), "set_clock_rate(1.5) failed")
                assert(ark.game.seek(2500, true, false), "backward rewind seek(2500) failed")
                assert(ark.game.set_clock_rate(1.0), "set_clock_rate(1.0) restore failed")
                assert(ark.game.set_time_frozen(false), "set_time_frozen(false) failed")
                assert(ark.game.is_time_frozen() == false, "is_time_frozen expected false")
                assert(ark.game.set_side(1, "", ""), "set_side(1) failed")
                assert(ark.game.set_metadata("SelfTest Song", "ArkModLoader", "PST", ""), "set_metadata failed")
                assert(ark.game.set_blank_sandbox(true), "set_blank_sandbox(true) failed")
                assert(ark.game.is_blank_sandbox() == true, "is_blank_sandbox expected true")
                assert(ark.game.set_blank_sandbox(false), "set_blank_sandbox(false) failed")
                local ns = assert(ark.game.get_not_saved_state())
                assert(ns.not_saved == true, "M2.2 mutations did not latch NOT SAVED!")
                return string.format("rate+fwd+rewind+freeze+side+meta+blank ok not_saved=%s", tostring(ns.not_saved))
            end,
        },
    })
end

local function start_practice_probe()
    local arc
    for _, note in ipairs(ark.game.get_active_notes(0, 45000, false, false)) do
        if note.kind == "arc" and note.end_time_ms - note.start_time_ms >= 600 and
           note.start_time_ms > ark.game.get_time_ms() + 700 and
           (not arc or note.start_time_ms < arc.start_time_ms) then
            arc = note
        end
    end
    assert(arc, "test chart has no suitable Arc ahead of playhead")
    assert(ark.game.set_no_fail(true) and ark.game.set_hp(0), "could not start zero-HP No-Fail probe")
    assert(ark.game.set_judgement_suppressed(true), "could not suppress Arc judgement")
    assert(ark.input_pipeline.set_autoplay(true), "could not start autoplay for Arc probe")
    local rewind_ms = arc.start_time_ms - 600
    assert(ark.game.seek(rewind_ms, true, false), "seek before Arc failed")
    local score = assert(ark.game.get_state().score, "missing native score")
    return { checkpoint_ms = arc.start_time_ms + 400, rewind_ms = rewind_ms, score = score }
end

local function finish_practice_probe()
    run_phase("practice_native", {
        {
            name = "zero_hp_arc_rewind_without_score",
            fn = function()
                assert(practice_probe, practice_setup_error)
                assert(ark.game.is_active() and ark.game.is_no_fail() and ark.game.get_hp() == 0,
                    "zero-HP No-Fail run did not remain active")
                local reached_ms = ark.game.get_time_ms()
                assert(reached_ms >= practice_probe.checkpoint_ms, "practice timeline did not advance into Arc")
                assert(ark.game.get_state().score == practice_probe.score, "suppressed Arc changed native score")
                assert(ark.game.seek(practice_probe.rewind_ms, true, false), "live Arc rewind failed")
                assert(ark.input_pipeline.set_autoplay(false), "could not restore autoplay")
                assert(ark.game.set_judgement_suppressed(false), "could not restore native judgement")
                return string.format("zero HP, score=%d, rewound %dms -> %dms", practice_probe.score,
                    reached_ms, practice_probe.rewind_ms)
            end,
        },
        {
            name = "native_quit_requested",
            fn = function()
                practice_quit_requested = true
                assert(ark.game.quit_to_song_select(), "native quiet quit request failed")
                return "native quit accepted"
            end,
        },
    })
end

ark.events.on_scene_enter(function(name, root)
    if name == "MainMenuScene" then
        test_main_menu(root)
    elseif name == "StorySceneV2" then
        run_phase("story_browser", {
            {
                name = "m6_3_story_graph_overlay_and_tabs_live",
                fn = function()
                    assert(ark.ui.is_valid(root), "StorySceneV2 root invalid")
                    assert(ark.story.select_character_tab("st_tab"), "select_character_tab failed")
                    local ok, err = ark.story.render_graph_overlay()
                    assert(ok, "render_graph_overlay failed: " .. tostring(err))
                    ark.story.clear_graph_overlay()
                    return "StorySceneV2 graph overlay + character tab live ok"
                end,
            },
        })
    elseif name == "ChapterSelectScene" or name == "MapSelectScene" or name == "MapScene" then
        run_phase("world_map", {
            {
                name = "m3_2_world_map_overlay_and_step_anim_live",
                fn = function()
                    assert(ark.ui.is_valid(root), name .. " root invalid")
                    local ok, err = ark.world.render_map_overlay({ map_id = "st_map", hide_native_map = false })
                    assert(ok, "render_map_overlay failed: " .. tostring(err))
                    assert(ark.world.play_step_animation(0, 1, 0.25, true), "play_step_animation failed")
                    local ps = assert(ark.world.get_presentation_state())
                    assert(ps.active == true and ps.visible_tiles >= 2, "world presentation state invalid")
                    assert(ark.world.clear_map_overlay(), "clear_map_overlay failed")
                    return string.format("scene=%s tiles=%d anim=ok", name, ps.visible_tiles)
                end,
            },
        })
    elseif name == "SongSelectScene" then
        test_song_select(root)
        if practice_quit_requested then
            practice_return_root = root
        end
        if not auto_launch_triggered and (AUTO_LAUNCH_GAMEPLAY or ark.storage.get_bool("auto_launch_gameplay", false)) then
            pending_auto_launch_sec = 2.0
        end
    elseif name == "GameScene" then
        active_game_root = root
        game_elapsed_sec = 0.0
        pending_auto_launch_sec = -1.0
    end
end)

ark.events.on_scene_exit(function(name, root)
    if name == "GameScene" and active_game_root == root then
        active_game_root = nil
        game_elapsed_sec = 0.0
    end
end)

ark.events.on_frame(function(dt, state)
    local step = (type(dt) == "number" and dt > 0 and dt < 0.25) and dt or 0.016
    if practice_return_root and not report.phases["practice_return"] then
        practice_return_elapsed = practice_return_elapsed + step
        local returned = ark.ui.is_valid(practice_return_root) and ark.song_select.is_active() and not ark.game.is_active()
        if returned or practice_return_elapsed >= 4.0 then
            run_phase("practice_return", {{
                name = "returned_to_song_select",
                fn = function()
                    assert(returned, "quiet quit did not settle in the native song selection")
                    return "SongSelectScene active after native quit"
                end,
            }})
        end
    end
    if pending_auto_launch_sec > 0.0 then
        pending_auto_launch_sec = pending_auto_launch_sec - step
        if pending_auto_launch_sec <= 0.0 and not auto_launch_triggered then
            auto_launch_triggered = true
            local ok, err = ark.play.launch("sayonarahatsukoi", 0)
            ark.log(string.format("ARK_SDK_TEST|INFO|song_select|auto_launch|ok=%s err=%s",
                tostring(ok), tostring(err or "")))
        end
    end
    if not active_game_root then return end
    game_elapsed_sec = game_elapsed_sec + step
    if report.phases["gameplay"] then
        if auto_launch_triggered and not report.phases["practice_native"] and
           (practice_setup_error or (practice_probe and ark.game.get_time_ms() >= practice_probe.checkpoint_ms)
            or game_elapsed_sec >= 28.0) then
            finish_practice_probe()
        end
        return
    end
    local sc = ark.game.get_scene(active_game_root)
    local layers_ready = sc and sc.hud ~= 0 and ark.ui.is_valid(sc.hud) and
                         sc.track ~= 0 and ark.ui.is_valid(sc.track) and
                         ark.game.get_time_ms() >= 1500
    if (layers_ready and game_elapsed_sec >= 0.5) or game_elapsed_sec >= 18.0 then
        test_gameplay(active_game_root, state)
        if auto_launch_triggered then
            local ok, result = pcall(start_practice_probe)
            if ok then practice_probe = result else practice_setup_error = result end
        end
    end
end)
